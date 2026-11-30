"""Zapis pakietów i grupowanie. Uruchom: pytest"""
from datetime import datetime, timedelta, timezone

import numpy as np

from app.database import SessionLocal
from app.group import close_stale_events
from app.localization import LocalFrame
from app.models import Event
from app.simulation import synth_packets
from tests.conftest import NODES, T0


def packet(node="N1", start_us=T0, n=200, rate=100.0):
    """Pakiet z płaską obwiednią"""
    return {"node_id": node, "window_start_us": start_us, "sample_rate_hz": rate, "envelope": [10] * n}


def make_old(event_id):
    """Udaje, że zdarzenie powstało 10 minut temu, i uruchamia zamykanie starych zdarzeń."""
    with SessionLocal() as db:
        db.get(Event, event_id).created_at = datetime.now(timezone.utc) - timedelta(minutes=10)
        db.commit()
        n = close_stale_events(db)
        db.commit()
    return n



def test_packet_is_saved(client):
    r = client.post("/packets", json=packet())
    assert r.status_code == 201 and r.json()["samples"] == 200
    saved = client.get("/packets").json()
    assert len(saved) == 1 and saved[0]["window_end_us"] == T0 + 2_000_000


def test_duplicate_is_ignored(client):
    client.post("/packets", json=packet())
    r = client.post("/packets", json=packet())
    assert r.status_code == 200 and r.json()["status"] == "duplicate"
    assert len(client.get("/packets").json()) == 1


def test_unknown_node_rejected(client):
    assert client.post("/packets", json=packet(node="XX")).status_code == 404


def test_seconds_instead_of_microseconds_rejected(client):
    assert client.post("/packets", json=packet(start_us=1_763_380_800)).status_code == 422


def test_bad_sample_rejected(client):
    bad = packet()
    bad["envelope"] = [300]
    assert client.post("/packets", json=bad).status_code == 422



def test_three_nodes_make_one_complete_event(client):
    r1 = client.post("/packets", json=packet("N1", T0)).json()
    r2 = client.post("/packets", json=packet("N2", T0 + 300_000)).json()
    r3 = client.post("/packets", json=packet("N3", T0 + 700_000)).json()
    assert r1["event_id"] == r2["event_id"] == r3["event_id"]
    assert r1["event_status"] == "open" and r2["event_status"] == "open"
    assert r3["event_status"] == "failed"   # komplet -> algorytm ruszył (płaskie dane = brak wyniku)
    assert len(client.get(f"/events/{r3['event_id']}").json()["packets"]) == 3


def test_out_of_order_arrival_still_groups(client):
    ids = {client.post("/packets", json=packet(n, T0 + dt)).json()["event_id"]
           for n, dt in [("N3", 700_000), ("N1", 0), ("N2", 300_000)]}
    assert len(ids) == 1


def test_far_apart_packets_make_separate_events(client):
    a = client.post("/packets", json=packet("N1", T0)).json()["event_id"]
    b = client.post("/packets", json=packet("N2", T0 + 60_000_000)).json()["event_id"]
    assert a != b


def test_same_node_twice_starts_new_event(client):
    a = client.post("/packets", json=packet("N1", T0)).json()["event_id"]
    b = client.post("/packets", json=packet("N1", T0 + 2_000_000)).json()["event_id"]
    assert a != b


def test_timeout_with_too_few_nodes_marks_incomplete(client):
    eid = client.post("/packets", json=packet("N1", T0)).json()["event_id"]
    assert make_old(eid) == 1
    assert client.get(f"/events/{eid}").json()["status"] == "incomplete"


def test_timeout_with_enough_nodes_runs_localization(client):
    client.put("/nodes/N4", json={"lat": 50.0550, "lon": 19.8590})
    client.post("/nodes/N4/status", json={"battery_mv": 3900})
    for n, dt in [("N1", 0), ("N2", 300_000), ("N3", 700_000)]:
        eid = client.post("/packets", json=packet(n, T0 + dt)).json()["event_id"]
    assert client.get(f"/events/{eid}").json()["status"] == "open"
    make_old(eid)
    assert client.get(f"/events/{eid}").json()["status"] in ("localized", "failed")



def test_simulated_cut_is_localized(client):
    frame = LocalFrame(50.0543, 19.8590)
    source = frame.to_latlon(20.0, -40.0)
    for p in synth_packets(NODES, source, T0, np.random.default_rng(7)):
        r = client.post("/packets", json=p).json()
    event = client.get(f"/events/{r['event_id']}").json()
    assert event["status"] == "localized"
    x, y = frame.to_xy(event["lat"], event["lon"])
    assert np.hypot(x - 20.0, y + 40.0) < 10
    assert event["accuracy_m"] > 0
