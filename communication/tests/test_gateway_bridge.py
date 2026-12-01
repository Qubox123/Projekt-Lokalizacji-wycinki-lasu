import json
from unittest.mock import patch

from communication.gateway_bridge import GatewayBridge, PREFIX


def line(node="node2", event_id=33, boot="f0123456", demo=False,
         root_start=5000000, root_now=7000000):
    record = {
        "boot_id": boot, "node_id": node, "event_id": event_id,
        "root_start_us": root_start, "root_now_us": root_now,
        "sample_rate_hz": 100, "sync_age_ms": 30, "hops": 1,
        "demo": demo, "envelope": [(i * 7) % 256 for i in range(200)],
    }
    return PREFIX + json.dumps(record)


class FakeHTTP:
    status = 201
    def __enter__(self):
        return self
    def __exit__(self, *args):
        return False
    def read(self, *_):
        return b'{"status":"ok"}'


def test_unix_mapping_same_for_both_hops_and_dedup():
    bridge = GatewayBridge("http://localhost:8000")
    epoch = 1_796_000_000_000_000
    requests = []
    def fake_urlopen(req, timeout):
        requests.append(json.loads(req.data))
        return FakeHTTP()
    with patch("communication.gateway_bridge.urlopen", fake_urlopen):
        a = bridge.process_line(line(node="node1", event_id=1), epoch)
        b = bridge.process_line(line(node="node2", event_id=2, root_start=5023000,
                                     root_now=7100000), epoch + 100000)
        assert bridge.process_line(line(node="node2", event_id=2), epoch + 100000) is None
    assert len(requests) == 2
    assert a["node_id"] == "node1"
    assert b["window_start_us"] - a["window_start_us"] == 23000
    assert all(len(r["envelope"]) == 200 for r in requests)
    assert b["sample_rate_hz"] == 100.0


def test_reject_demo_until_explicitly_allowed():
    bridge = GatewayBridge("http://localhost", dry_run=True)
    assert bridge.process_line(line(demo=True), 1_796_000_000_000_000) is None
    bridge.allow_demo = True
    assert bridge.process_line(line(demo=True), 1_796_000_000_000_000) is not None


def test_reject_bad_payloads_and_reset_epoch_on_reboot():
    bridge = GatewayBridge("http://localhost", dry_run=True)
    base = 1_796_000_000_000_000
    assert bridge.process_line(PREFIX + '{', base) is None
    assert bridge.process_line(line(node="intruder"), base) is None
    assert bridge.process_line(line(root_start=8000000), base) is None
    result = bridge.process_line(line(), base)
    assert result is not None
    assert bridge.process_line(line(boot="aabbccdd"), base + 1_000_000) is not None
    assert bridge.boot_id == "aabbccdd"


def test_bridge_passes_tdoa_metadata_and_api_key():
    sent = []
    bridge = GatewayBridge("https://example.invalid", api_key="fixture-secret")
    def fake_urlopen(req, timeout):
        sent.append(req)
        return FakeHTTP()
    with patch("communication.gateway_bridge.urlopen", fake_urlopen):
        payload = bridge.process_line(line(node="node2", event_id=86),
                                      1_796_000_000_000_000)
    assert payload["sync_age_ms"] == 30
    assert payload["hops"] == 1
    assert payload["lora_event_id"] == 86
    assert payload["demo"] is False
    assert sent[0].get_header("X-api-key") == "fixture-secret"
    assert json.loads(sent[0].data) == payload
