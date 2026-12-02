"""Offline FastAPI integration test, no LoRa hardware or HTTP server needed."""
from __future__ import annotations
import importlib
import json
import os
from contextlib import contextmanager
from unittest.mock import patch

import numpy as np
from fastapi.testclient import TestClient

from communication.gateway_bridge import GatewayBridge, PREFIX


def test_three_envelopes_reach_tdoa(tmp_path, monkeypatch):
    monkeypatch.setenv("DATABASE_URL", "sqlite:///" + str(tmp_path / "e2e.db"))
    # This module initializes DB upon import; make it isolated from user data.
    import app.main as backend
    import app.simulation as simulation
    nodes = {"node0": (50.0600, 19.9300), "node1": (50.0605, 19.9300),
             "node2": (50.0601, 19.9307)}
    source = (50.06025, 19.9303)
    unix_emit = 1_796_000_000_000_000
    fake_root_offset = 1_795_999_990_000_000
    packets = simulation.synth_packets(nodes, source, unix_emit,
                                        np.random.default_rng(12))
    class FakeHTTP:
        status = 201
        def __init__(self, response): self.response = response
        def __enter__(self): return self
        def __exit__(self, *args): return False
        def read(self, *args): return self.response.content
    with TestClient(backend.app) as client:
        for n, (lat, lon) in nodes.items():
            r = client.put(f"/nodes/{n}", json={"lat": lat, "lon": lon})
            assert r.status_code == 200, r.text
        def fake_urlopen(req, timeout):
            payload = json.loads(req.data)
            r = client.post("/packets", json=payload)
            assert r.status_code == 201, r.text
            return FakeHTTP(r)
        bridge = GatewayBridge("http://unused")
        with patch("communication.gateway_bridge.urlopen", fake_urlopen):
            for i, packet in enumerate(packets):
                t0 = packet["window_start_us"] - fake_root_offset
                message = {
                    "boot_id": "cafebeef", "node_id": packet["node_id"],
                    "event_id": i + 1, "root_start_us": t0,
                    "root_now_us": 20_000_000, "sample_rate_hz": 100,
                    "envelope": packet["envelope"], "demo": False,
                }
                # One stable mapping for all 3 sensor data.
                bridge.process_line(PREFIX + json.dumps(message),
                                    fake_root_offset + 20_000_000)
        listed = client.get("/packets").json()
        assert len(listed) == 3
        assert {p["node_id"] for p in listed} == set(nodes)
        events = client.get("/events").json()
        assert len(events) == 1
        assert events[0]["status"] == "localized", events
