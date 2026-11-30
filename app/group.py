"""Grupowanie pakietów w zdarzenia"""
import logging
from datetime import datetime, timedelta, timezone

from sqlalchemy import select
from sqlalchemy.orm import Session

from . import config
from .localization import localize_event
from .models import Event, EventStatus, Node, Packet

logger = logging.getLogger("lokalizator")


def assign_to_event(db: Session, packet: Packet) -> Event:
    """Dopisuje pakiet do pasującego otwartego zdarzenia albo zakłada nowe."""
    start = packet.window_start_us
    end = packet.window_end_us

    candidates = db.scalars(
        select(Event)
        .where(Event.status == EventStatus.OPEN)
        .where(Event.start_us <= end + config.MAX_GAP_US)
        .where(Event.end_us >= start - config.MAX_GAP_US)
        .order_by(Event.start_us)
    ).all()

    event = None
    for candidate in candidates:
        if packet.node_id not in candidate.node_ids:
            event = candidate
            break

    if event is None:
        event = Event(start_us=start, end_us=end, status=EventStatus.OPEN)
        db.add(event)
    else:
        event.start_us = min(event.start_us, start)
        event.end_us = max(event.end_us, end)

    if packet.demo:
        event.demo = True
    packet.event = event
    return event


def update_status(db: Session, event: Event) -> None:
    """Zdarzenie dostaje status ready, gdy ma pakiety od węzłów
    aktywnych i online (odezwały się niedawno)."""
    if event.status != EventStatus.OPEN:
        return
    cutoff = datetime.now(timezone.utc) - timedelta(seconds=config.ONLINE_TIMEOUT_S)
    awaited = set(db.scalars(
        select(Node.node_id).where(Node.active).where(Node.last_seen_at >= cutoff)
    ).all())
    have = event.node_ids
    if len(have) >= config.MIN_NODES and awaited <= have:
        _mark_ready(db, event)


def close_stale_events(db: Session) -> int:
    """Zamyka zdarzenia, które czekają dłużej niż EVENT_TIMEOUT_S. Zwraca, ile zamknięto."""
    cutoff = datetime.now(timezone.utc) - timedelta(seconds=config.EVENT_TIMEOUT_S)
    stale = db.scalars(
        select(Event)
        .where(Event.status == EventStatus.OPEN)
        .where(Event.created_at < cutoff)
    ).all()
    for event in stale:
        if len(event.node_ids) >= config.MIN_NODES:
            _mark_ready(db, event)
        else:
            event.status = EventStatus.INCOMPLETE
    return len(stale)


def _mark_ready(db: Session, event: Event) -> None:
    """Zdarzenie jest kompletne -> od razu liczymy pozycję."""
    event.status = EventStatus.READY
    try:
        localize_event(db, event)   # ustawia lat, lon, accuracy_m i status LOCALIZED / FAILED
    except Exception:
        # Błąd w algorytmie nie może zablokować zapisu pakietu.
        logger.exception("Błąd algorytmu lokalizacji dla zdarzenia %s", event.id)
        event.status = EventStatus.FAILED
