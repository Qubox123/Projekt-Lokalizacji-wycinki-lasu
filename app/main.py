import asyncio
import logging
import secrets
from contextlib import asynccontextmanager
from typing import Annotated

from fastapi import Depends, FastAPI, Header, HTTPException, Path, Query
from fastapi.responses import JSONResponse
from sqlalchemy import delete, select
from sqlalchemy.exc import IntegrityError
from sqlalchemy.orm import Session

from . import config, thingsboard
from .database import Base, SessionLocal, engine, get_db
from .group import assign_to_event, close_stale_events, update_status
from .models import Event, Node, NodeStatus, Packet, utcnow
from .schemas import (EventOut, NodeIn, NodeOut, NodeStatusIn, NodeStatusOut,
                      PacketIn, PacketSummary)
from .thingsboard import send_node_status, send_pending

logging.basicConfig(level=logging.INFO)
logger = logging.getLogger("lokalizator")

Base.metadata.create_all(bind=engine)


def _background_once() -> None:
    """Jeden obieg pętli w tle: zamknij stare zdarzenia, wyślij wyniki i status do ThingsBoard."""
    with SessionLocal() as db:
        close_stale_events(db)
        db.commit()
        send_pending(db)
        db.commit()
        send_node_status(db)
        db.commit()


async def _background_loop() -> None:
    while True:
        await asyncio.sleep(config.CLEANUP_INTERVAL_S)
        try:
            await asyncio.to_thread(_background_once)
        except Exception:
            logger.exception("Błąd w pętli w tle")


@asynccontextmanager
async def lifespan(_app: FastAPI):
    if not config.API_KEY:
        logger.warning("Brak API_KEY: zapis danych jest otwarty dla każdego (tylko do testów lokalnych!)")
    if not config.TB_TOKEN:
        logger.warning("Brak TB_TOKEN: wyniki i status węzłów nie będą wysyłane do ThingsBoard")
    task = asyncio.create_task(_background_loop())
    yield
    task.cancel()
    thingsboard.close()   # zamknij połączenie MQTT

app = FastAPI(title="Lokalizator wycinki: backend", lifespan=lifespan)

DB = Annotated[Session, Depends(get_db)]


def require_api_key(x_api_key: Annotated[str | None, Header()] = None) -> None:
    """Sprawdza nagłówek X-API-Key. Używane przy każdym zapisie danych."""
    if not config.API_KEY:
        return
    if not x_api_key or not secrets.compare_digest(x_api_key, config.API_KEY):
        raise HTTPException(status_code=401, detail="Brak albo zły klucz API (nagłówek X-API-Key)")


WRITE = [Depends(require_api_key)]


@app.get("/health")
def health():
    return {"status": "ok"}


# Węzły

@app.put("/nodes/{node_id}", response_model=NodeOut, dependencies=WRITE)
def insert_update_node(node_id: Annotated[str, Path(min_length=1, max_length=32)], data: NodeIn, db: DB):
    """Dodaje węzeł albo zmienia jego dane. Nowy węzeł musi mieć lat i lon (albo latitude i longitude)."""
    fields = data.model_dump(exclude_unset=True, exclude_none=True)
    node = db.get(Node, node_id)
    if node is None:
        if "lat" not in fields or "lon" not in fields:
            raise HTTPException(status_code=422, detail="Nowy węzeł wymaga pól lat i lon")
        node = Node(node_id=node_id)
        db.add(node)
    for field, value in fields.items():
        setattr(node, field, value)
    node.tb_dirty = True
    db.commit()
    db.refresh(node)
    return node


@app.get("/nodes", response_model=list[NodeOut])
def list_nodes(db: DB):
    return db.scalars(select(Node).order_by(Node.node_id)).all()


@app.post("/nodes/{node_id}/status", status_code=201, response_model=NodeStatusOut, dependencies=WRITE)
def receive_status(node_id: str, data: NodeStatusIn, db: DB):
    """Status od węzła: bateria, synchronizacja, radio. Węzeł staje się 'online'."""
    node = db.get(Node, node_id)
    if node is None:
        raise HTTPException(status_code=404, detail=f"Nieznany węzeł '{node_id}'")
    row = NodeStatus(node_id=node_id, **data.model_dump())
    db.add(row)
    node.last_seen_at = utcnow()
    if data.battery_mv is not None:
        node.battery_mv = data.battery_mv
    node.tb_dirty = True
    db.commit()
    db.refresh(row)
    return row


@app.get("/nodes/{node_id}/status", response_model=list[NodeStatusOut])
def list_status(node_id: str, db: DB, limit: Annotated[int, Query(ge=1, le=500)] = 20):
    return db.scalars(
        select(NodeStatus).where(NodeStatus.node_id == node_id)
        .order_by(NodeStatus.id.desc()).limit(limit)
    ).all()


@app.delete("/nodes/{node_id}", dependencies=WRITE)
def delete_node(node_id: str, db: DB):
    """Usuwa węzeł razem z jego statusami i pakietami."""
    node = db.get(Node, node_id)
    if node is None:
        raise HTTPException(status_code=404, detail=f"Nieznany węzeł '{node_id}'")
    db.execute(delete(NodeStatus).where(NodeStatus.node_id == node_id))
    db.execute(delete(Packet).where(Packet.node_id == node_id))
    db.delete(node)
    db.commit()
    return {"status": "deleted", "node_id": node_id}


# Pakiety

@app.post("/packets", status_code=201, dependencies=WRITE)
def receive_packet(packet: PacketIn, db: DB):
    node = db.get(Node, packet.node_id)
    if node is None:
        raise HTTPException(
            status_code=404,
            detail=f"Nieznany węzeł '{packet.node_id}'. Najpierw zarejestruj go przez PUT /nodes/{{node_id}}.",
        )

    row = Packet(**packet.model_dump())
    db.add(row)
    try:
        db.flush()
    except IntegrityError:
        db.rollback()
        return JSONResponse(status_code=200, content={"status": "duplicate"})

    node.last_seen_at = utcnow()
    node.tb_dirty = True

    if packet.sync_age_ms is not None and packet.sync_age_ms > config.MAX_SYNC_AGE_MS:
        db.commit()
        logger.warning("Pakiet %s od %s: synchronizacja sprzed %s ms, pomijam w lokalizacji",
                       row.id, packet.node_id, packet.sync_age_ms)
        return {"status": "stale_sync", "packet_id": row.id, "samples": row.n_samples}

    event = assign_to_event(db, row)
    update_status(db, event)

    db.commit()
    return {
        "status": "ok",
        "packet_id": row.id,
        "samples": row.n_samples,
        "event_id": event.id,
        "event_status": event.status,
    }


@app.get("/packets", response_model=list[PacketSummary])
def list_packets(db: DB, limit: Annotated[int, Query(ge=1, le=500)] = 20):
    return db.scalars(select(Packet).order_by(Packet.id.desc()).limit(limit)).all()


# Zdarzenia

@app.get("/events", response_model=list[EventOut])
def list_events(db: DB, status: str | None = None, limit: Annotated[int, Query(ge=1, le=500)] = 20):
    query = select(Event).order_by(Event.id.desc()).limit(limit)
    if status:
        query = query.where(Event.status == status)
    return db.scalars(query).all()


@app.get("/events/{event_id}", response_model=EventOut)
def get_event(event_id: int, db: DB):
    event = db.get(Event, event_id)
    if event is None:
        raise HTTPException(status_code=404, detail="Nie ma takiego zdarzenia")
    return event