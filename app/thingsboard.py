
import logging

import requests
from sqlalchemy import select
from sqlalchemy.orm import Session

from . import config
from .models import Event, EventStatus, Node, NodeStatus, as_utc, utcnow

logger = logging.getLogger("lokalizator")


def _post(token: str, payload: dict) -> bool | None:
    """Wysyła telemetrię. True = przyjęte, False = odrzucone, None = brak połączenia."""
    url = f"{config.TB_HOST}/api/v1/{token}/telemetry"
    try:
        r = requests.post(url, json=payload, timeout=10)
    except requests.RequestException as e:
        logger.warning("ThingsBoard nieosiągalny (%s), spróbuję później", e)
        return None
    if r.status_code != 200:
        logger.warning("ThingsBoard odrzucił dane: %s %s", r.status_code, r.text)
        return False
    return True


# ---------- wyniki lokalizacji ----------

def build_payload(event: Event) -> dict:
    """JSON dla ThingsBoard. 'ts' to czas zdarzenia w milisekundach"""
    return {
        "ts": event.start_us // 1000,
        "values": {
            "latitude": round(event.lat, 6),
            "longitude": round(event.lon, 6),
            "radius": event.accuracy_m,       # promień niepewności [m]
            "event_id": event.id,
            "nodes": len(event.packets),      # ile węzłów usłyszało cięcie
        },
    }


def send_pending(db: Session) -> int:
    """Wysyła zlokalizowane zdarzenia, których jeszcze nie wysłano. Zwraca, ile wysłano."""
    if not config.TB_TOKEN:
        return 0

    events = db.scalars(
        select(Event)
        .where(Event.status == EventStatus.LOCALIZED)
        .where(Event.tb_sent.is_(False))
        .where(Event.demo.is_(False))
        .order_by(Event.id)
    ).all()

    sent = 0
    for event in events:
        ok = _post(config.TB_TOKEN, build_payload(event))
        if not ok:
            break
        event.tb_sent = True
        sent += 1
    return sent


# Status wezlow

def build_node_payload(node: Node, latest: NodeStatus | None, online: bool) -> dict:
    values = {
        "online": online,
        "active": node.active,
        "battery_mv": node.battery_mv,
        "last_seen_ms": int(as_utc(node.last_seen_at).timestamp() * 1000) if node.last_seen_at else None,
    }
    if latest is not None:
        for key in ("uptime_s", "sync_age_ms", "offset_us", "drift_ppm", "rtt_us", "retries", "rssi", "snr"):
            values[key] = getattr(latest, key)
    return {"ts": int(utcnow().timestamp() * 1000),
            "values": {k: v for k, v in values.items() if v is not None}}


def send_node_status(db: Session) -> int:
    """Wysyła status węzłów, które mają nowy raport albo zmieniły stan online. Zwraca, ile wysłano."""
    if not config.TB_NODE_TOKENS:
        return 0
    now = utcnow()
    sent = 0
    for node in db.scalars(select(Node).where(Node.node_id.in_(list(config.TB_NODE_TOKENS)))):
        online = node.is_online(now)
        if not node.tb_new and node.tb_online == online:
            continue
        latest = db.scalars(
            select(NodeStatus).where(NodeStatus.node_id == node.node_id)
            .order_by(NodeStatus.id.desc()).limit(1)
        ).first()
        ok = _post(config.TB_NODE_TOKENS[node.node_id], build_node_payload(node, latest, online))
        if ok is None:
            break
        if ok:
            node.tb_new = False
            node.tb_online = online
            sent += 1
    return sent
