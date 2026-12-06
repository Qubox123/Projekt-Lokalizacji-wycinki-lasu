"""Wysyłka do ThingsBoard przez MQTT:
  - wyniki lokalizacji: mapa wycinki, bez zmian dla dashboardu,
  - status węzłów : telemetria urządzeń node0, node1
"""
import json
import logging
import threading

import paho.mqtt.client as mqtt
from sqlalchemy import select
from sqlalchemy.orm import Session

from . import config
from .models import Event, EventStatus, Node, NodeStatus, Packet, as_utc, utcnow

logger = logging.getLogger("lokalizator")

TOPIC_OWN_TELEMETRY = "v1/devices/me/telemetry"
TOPIC_GW_CONNECT = "v1/gateway/connect"
TOPIC_GW_TELEMETRY = "v1/gateway/telemetry"


# mqtt

class _Connection:
    """Połączenie z thingsboard"""

    def __init__(self):
        self.client: mqtt.Client | None = None
        self.connected = threading.Event()
        self.lock = threading.Lock()

    def _on_connect(self, client, userdata, flags, reason_code, properties):
        if reason_code.is_failure:
            logger.warning("ThingsBoard odrzucił połączenie MQTT: %s (zły TB_TOKEN?)", reason_code)
        else:
            logger.info("Połączono z ThingsBoard (MQTT)")
            self.connected.set()

    def _on_disconnect(self, client, userdata, flags, reason_code, properties):
        self.connected.clear()

    def _start(self) -> None:
        c = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id="lokalizator-backend")
        c.username_pw_set(config.TB_TOKEN)
        if config.TB_MQTT_TLS:
            c.tls_set()
        c.on_connect = self._on_connect
        c.on_disconnect = self._on_disconnect
        c.connect_async(config.TB_MQTT_HOST, config.TB_MQTT_PORT, keepalive=60)
        c.loop_start()
        self.client = c

    def publish(self, topic: str, payload: dict) -> bool | None:
        """True = ThingsBoard potwierdził odbiór, None = brak połączenia"""
        with self.lock:
            if self.client is None:
                self._start()
            if not self.connected.wait(timeout=10):
                logger.warning("Brak połączenia MQTT z %s:%s, spróbuję później",
                               config.TB_MQTT_HOST, config.TB_MQTT_PORT)
                return None
            info = self.client.publish(topic, json.dumps(payload), qos=1)
            try:
                info.wait_for_publish(timeout=10)
            except (RuntimeError, ValueError):
                return None
            return True if info.is_published() else None

    def close(self) -> None:
        with self.lock:
            if self.client is not None:
                self.client.loop_stop()
                self.client.disconnect()
                self.client = None
                self.connected.clear()


_connection = _Connection()

def _publish(topic: str, payload: dict) -> bool | None:
    return _connection.publish(topic, payload)


def close() -> None:
    """Zamyka połączenie (przy wyłączaniu serwera)."""
    _connection.close()


# wynik lokalizacji

def build_payload(event: Event) -> dict:
    """Telemetria Lokalizatora. 'ts' to czas zdarzenia w milisekundach"""
    return {
        "ts": event.start_us // 1000,
        "values": {
            "latitude": round(event.lat, 6),
            "longitude": round(event.lon, 6),
            "radius": event.accuracy_m,
            "event_id": event.id,
            "nodes": len(event.packets),
        },
    }


def send_pending(db: Session) -> int:
    """Wysyła zlokalizowane zdarzenia, których jeszcze nie wysłano. Zwraca, ile wysłano.
    """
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
        if not _publish(TOPIC_OWN_TELEMETRY, build_payload(event)):
            break
        event.tb_sent = True
        sent += 1
        logger.info("Wysłano do ThingsBoard zdarzenie %s (%.6f, %.6f)", event.id, event.lat, event.lon)
    return sent


# status węzłów

def build_node_values(node: Node, latest: NodeStatus | None, online: bool,
                      last_packet: Packet | None = None) -> dict:
    """Wartości telemetrii węzła. Pola, których nie znamy (None), pomijamy."""
    values = {
        "online": online,
        "active": node.active,
        "battery_mv": node.battery_mv,
        "last_seen_ms": int(as_utc(node.last_seen_at).timestamp() * 1000) if node.last_seen_at else None,
    }
    if latest is not None:
        for key in ("uptime_s", "sync_age_ms", "offset_us", "drift_ppm", "rtt_us", "retries", "rssi", "snr"):
            values[key] = getattr(latest, key)
    if last_packet is not None:
        values["last_detection_ms"] = last_packet.window_start_us // 1000
        values["detection_level"] = max(last_packet.envelope)
    return {k: v for k, v in values.items() if v is not None}


def send_node_status(db: Session) -> int:
    """Wysyła status węzłów, które mają nowy raport albo zmieniły stan online. Zwraca, ile wysłano."""
    if not config.TB_TOKEN:
        return 0
    now = utcnow()
    sent = 0
    for node in db.scalars(select(Node).order_by(Node.node_id)):
        if node.node_id.startswith(config.TB_SKIP_NODE_PREFIX):
            continue
        online = node.is_online(now)
        if not node.tb_dirty and node.tb_online == online:
            continue
        latest = db.scalars(
            select(NodeStatus).where(NodeStatus.node_id == node.node_id)
            .order_by(NodeStatus.id.desc()).limit(1)
        ).first()
        last_packet = db.scalars(
            select(Packet).where(Packet.node_id == node.node_id)
            .order_by(Packet.window_start_us.desc()).limit(1)
        ).first()


        # 2) wysyłamy telemetrię: {"node1": [{"ts": ..., "values": {...}}]}
        payload = {node.node_id: [{"ts": int(now.timestamp() * 1000),
                                   "values": build_node_values(node, latest, online, last_packet)}]}
        if not _publish(TOPIC_GW_CONNECT, {"device": node.node_id, "type": config.TB_NODE_PROFILE}) \
                or not _publish(TOPIC_GW_TELEMETRY, payload):
            break   # brak połączenia
        node.tb_dirty = False
        node.tb_online = online
        sent += 1
        logger.info("Wysłano do ThingsBoard status %s (online=%s)", node.node_id, online)
    return sent