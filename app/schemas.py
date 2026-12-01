from datetime import datetime
from typing import Annotated

from pydantic import AliasChoices, BaseModel, ConfigDict, Field

Sample = Annotated[int, Field(ge=0, le=255)]

UnixMicros = Annotated[int, Field(gt=1_577_836_800_000_000, lt=4_000_000_000_000_000)]

NodeId = Annotated[str, Field(min_length=1, max_length=32)]

Latitude = Annotated[float, Field(ge=-90, le=90)]
Longitude = Annotated[float, Field(ge=-180, le=180)]


# Dane przychodzące
class PacketIn(BaseModel):
    node_id: NodeId
    window_start_us: UnixMicros
    sample_rate_hz: Annotated[float, Field(gt=0, le=1000)]
    envelope: Annotated[list[Sample], Field(min_length=1, max_length=2000)]
    rssi: float | None = None
    snr: float | None = None
    # opcjonalne
    sync_age_ms: Annotated[int, Field(ge=0)] | None = None
    hops: Annotated[int, Field(ge=0, le=10)] | None = None
    lora_event_id: Annotated[int, Field(ge=0)] | None = None
    demo: bool = False


class NodeIn(BaseModel):
    """Dane węzła. Przyjmuje nazwy z backendu (lat, lon) i z ThingsBoard (latitude, longitude).
    Przy aktualizacji można wysłać tylko zmienione pola, np. samo {"active": false}."""
    lat: Latitude | None = Field(None, validation_alias=AliasChoices("lat", "latitude"))
    lon: Longitude | None = Field(None, validation_alias=AliasChoices("lon", "longitude"))
    active: bool | None = None


class NodeStatusIn(BaseModel):
    """Status od węzła. Pola są opcjonalne"""
    battery_mv: Annotated[int, Field(ge=0, le=20000)] | None = None
    uptime_s: Annotated[int, Field(ge=0)] | None = None
    sync_age_ms: Annotated[int, Field(ge=0)] | None = None
    offset_us: int | None = None
    drift_ppm: float | None = None
    rtt_us: int | None = None
    retries: Annotated[int, Field(ge=0)] | None = None
    rssi: float | None = None
    snr: float | None = None


# Dane przychodzące

class NodeOut(BaseModel):
    model_config = ConfigDict(from_attributes=True)
    node_id: str
    lat: float
    lon: float
    active: bool
    online: bool
    last_seen_at: datetime | None
    battery_mv: int | None


class NodeStatusOut(NodeStatusIn):
    model_config = ConfigDict(from_attributes=True)
    id: int
    node_id: str
    received_at: datetime


class PacketSummary(BaseModel):
    model_config = ConfigDict(from_attributes=True)
    id: int
    node_id: str
    window_start_us: int
    window_end_us: int
    sample_rate_hz: float
    n_samples: int
    sync_age_ms: int | None
    demo: bool
    event_id: int | None
    received_at: datetime


class EventOut(BaseModel):
    model_config = ConfigDict(from_attributes=True)
    id: int
    start_us: int
    end_us: int
    status: str
    created_at: datetime
    lat: float | None
    lon: float | None
    accuracy_m: float | None
    demo: bool
    tb_sent: bool
    packets: list[PacketSummary]
