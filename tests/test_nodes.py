"""Węzły: dodawanie z ThingsBoard, status, online, klucz API, dodatkowe pola pakietu."""
from datetime import timedelta

from app import config
from app.database import SessionLocal
from app.models import Node, utcnow
from tests.conftest import T0
from tests.test_api import packet


# dodawanie wezla i zmiana

def test_node_from_thingsboard_names_and_partial_update(client):
    r = client.put("/nodes/node0", json={"latitude": 50.05, "longitude": 19.86})
    assert r.status_code == 200 and r.json()["lat"] == 50.05 and r.json()["active"] is True
    r = client.put("/nodes/node0", json={"active": False})   # sama zmiana aktywności
    assert r.json()["active"] is False and r.json()["lat"] == 50.05   # pozycja została


def test_new_node_without_position_rejected(client):
    assert client.put("/nodes/node9", json={"active": True}).status_code == 422


# status wezla

def test_status_makes_node_online_and_saves_battery(client):
    n1 = next(n for n in client.get("/nodes").json() if n["node_id"] == "N1")
    assert n1["online"] is False
    r = client.post("/nodes/N1/status", json={"battery_mv": 3870, "sync_age_ms": 1200, "rssi": -98})
    assert r.status_code == 201
    n1 = next(n for n in client.get("/nodes").json() if n["node_id"] == "N1")
    assert n1["online"] is True and n1["battery_mv"] == 3870
    history = client.get("/nodes/N1/status").json()
    assert len(history) == 1 and history[0]["rssi"] == -98


def test_status_unknown_node_rejected(client):
    assert client.post("/nodes/XX/status", json={"battery_mv": 3900}).status_code == 404


def test_packet_also_makes_node_online(client):
    client.post("/packets", json=packet("N2"))
    n2 = next(n for n in client.get("/nodes").json() if n["node_id"] == "N2")
    assert n2["online"] is True


def test_offline_node_is_not_awaited(client):
    client.put("/nodes/N4", json={"lat": 50.0550, "lon": 19.8590})   # aktywny, ale nigdy się nie odezwał
    for n, dt in [("N1", 0), ("N2", 300_000), ("N3", 700_000)]:
        r = client.post("/packets", json=packet(n, T0 + dt)).json()
    assert r["event_status"] != "open"


def test_node_goes_offline_after_timeout(client):
    client.post("/nodes/N1/status", json={"battery_mv": 3900})
    with SessionLocal() as db:
        node = db.get(Node, "N1")
        assert node.is_online()
        assert not node.is_online(utcnow() + timedelta(seconds=config.ONLINE_TIMEOUT_S + 1))



def test_api_key_required_for_writes(client, monkeypatch):
    monkeypatch.setattr(config, "API_KEY", "tajny-klucz")
    assert client.post("/packets", json=packet()).status_code == 401
    assert client.post("/packets", json=packet(), headers={"X-API-Key": "zly"}).status_code == 401
    assert client.post("/packets", json=packet(), headers={"X-API-Key": "tajny-klucz"}).status_code == 201
    assert client.put("/nodes/N1", json={"active": False}).status_code == 401
    assert client.post("/nodes/N1/status", json={}).status_code == 401
    assert client.get("/nodes").status_code == 200



def test_extra_bridge_fields_saved_and_demo_marks_event(client):
    p = packet() | {"sync_age_ms": 1500, "hops": 2, "lora_event_id": 3735928559, "demo": True}
    r = client.post("/packets", json=p).json()
    event = client.get(f"/events/{r['event_id']}").json()
    assert event["demo"] is True and event["packets"][0]["sync_age_ms"] == 1500


def test_packet_with_old_sync_is_saved_but_not_grouped(client):
    p = packet() | {"sync_age_ms": config.MAX_SYNC_AGE_MS + 1}
    r = client.post("/packets", json=p)
    assert r.status_code == 201 and r.json()["status"] == "stale_sync"
    assert client.get("/packets").json()[0]["event_id"] is None
