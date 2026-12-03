from datetime import datetime, timedelta, timezone

from sqlalchemy import JSON, BigInteger, DateTime, ForeignKey, String, UniqueConstraint
from sqlalchemy.orm import Mapped, mapped_column, relationship

from . import config
from .database import Base


def utcnow() -> datetime:
    return datetime.now(timezone.utc)


def as_utc(dt: datetime) -> datetime:
    """SQLite oddaje daty bez strefy czasowej; zapisujemy zawsze UTC, więc ją dopisujemy."""
    return dt if dt.tzinfo else dt.replace(tzinfo=timezone.utc)


class EventStatus:
    """Możliwe stany zdarzenia"""
    OPEN = "open"
    READY = "ready"
    INCOMPLETE = "incomplete"
    LOCALIZED = "localized"
    FAILED = "failed"


class Node(Base):
    """Węzeł pomiarowy w lesie. Dodawany przez leśnika w ThingsBoard albo przez /docs."""
    __tablename__ = "nodes"

    node_id: Mapped[str] = mapped_column(String(32), primary_key=True)
    lat: Mapped[float]
    lon: Mapped[float]
    active: Mapped[bool] = mapped_column(default=True)   # ustawiane ręcznie

    last_seen_at: Mapped[datetime | None] = mapped_column(DateTime(timezone=True), index=True)
    battery_mv: Mapped[int | None]

    # Do wysyłki statusu do ThingsBoard
    tb_dirty: Mapped[bool] = mapped_column(default=True)   # jest nowy status do wysłania
    tb_online: Mapped[bool | None]                          # jaki stan "online" ostatnio wysłano

    statuses: Mapped[list["NodeStatus"]] = relationship(back_populates="node")

    def is_online(self, now: datetime | None = None) -> bool:
        """Online znaczy, że przesłał coś w ciągu ONLINE_TIMEOUT_S."""
        if self.last_seen_at is None:
            return False
        return (now or utcnow()) - as_utc(self.last_seen_at) <= timedelta(seconds=config.ONLINE_TIMEOUT_S)

    @property
    def online(self) -> bool:
        return self.is_online()


class NodeStatus(Base):
    """Jeden raport statusu od węzła (bateria, synchronizacja, radio). Historia do wykresów."""
    __tablename__ = "node_status"

    id: Mapped[int] = mapped_column(primary_key=True)
    node_id: Mapped[str] = mapped_column(ForeignKey("nodes.node_id"), index=True)
    received_at: Mapped[datetime] = mapped_column(DateTime(timezone=True), default=utcnow, index=True)
    battery_mv: Mapped[int | None]
    uptime_s: Mapped[int | None] = mapped_column(BigInteger)
    sync_age_ms: Mapped[int | None] = mapped_column(BigInteger)
    offset_us: Mapped[int | None] = mapped_column(BigInteger)
    drift_ppm: Mapped[float | None]
    rtt_us: Mapped[int | None] = mapped_column(BigInteger)
    retries: Mapped[int | None]
    rssi: Mapped[float | None]
    snr: Mapped[float | None]

    node: Mapped[Node] = relationship(back_populates="statuses")


class Event(Base):
    __tablename__ = "events"

    id: Mapped[int] = mapped_column(primary_key=True)
    start_us: Mapped[int] = mapped_column(BigInteger, index=True)
    end_us: Mapped[int] = mapped_column(BigInteger, index=True)
    status: Mapped[str] = mapped_column(String(16), default=EventStatus.OPEN, index=True)
    created_at: Mapped[datetime] = mapped_column(DateTime(timezone=True), default=utcnow)

    # Wynik lokalizacji
    lat: Mapped[float | None]
    lon: Mapped[float | None]
    accuracy_m: Mapped[float | None]

    demo: Mapped[bool] = mapped_column(default=False)

    # Czy wynik został już wysłany do ThingsBoard
    tb_sent: Mapped[bool] = mapped_column(default=False, index=True)

    packets: Mapped[list["Packet"]] = relationship(back_populates="event")

    @property
    def node_ids(self) -> set[str]:
        """Zbiór węzłów, które już przysłały pakiet do tego zdarzenia."""
        return {p.node_id for p in self.packets}


class Packet(Base):
    __tablename__ = "packets"
    __table_args__ = (UniqueConstraint("node_id", "window_start_us", name="uq_node_window"),)

    id: Mapped[int] = mapped_column(primary_key=True)
    node_id: Mapped[str] = mapped_column(ForeignKey("nodes.node_id"), index=True)
    window_start_us: Mapped[int] = mapped_column(BigInteger, index=True)
    sample_rate_hz: Mapped[float]
    envelope: Mapped[list[int]] = mapped_column(JSON)
    rssi: Mapped[float | None]
    snr: Mapped[float | None]

    # Dodatkowe dane od bramy (opcjonalne)
    sync_age_ms: Mapped[int | None] = mapped_column(BigInteger)
    hops: Mapped[int | None]
    lora_event_id: Mapped[int | None] = mapped_column(BigInteger)
    demo: Mapped[bool] = mapped_column(default=False)             # sztuczna obwiednia testowa

    received_at: Mapped[datetime] = mapped_column(DateTime(timezone=True), default=utcnow)

    event_id: Mapped[int | None] = mapped_column(ForeignKey("events.id"), index=True)
    event: Mapped[Event | None] = relationship(back_populates="packets")

    @property
    def n_samples(self) -> int:
        return len(self.envelope)

    @property
    def window_end_us(self) -> int:
        return self.window_start_us + round(self.n_samples / self.sample_rate_hz * 1_000_000)
