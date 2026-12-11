#!/usr/bin/env python3
"""Gateway serial -> FastAPI /packets. One common gateway-uptime -> Unix clock mapping.

Run on the computer attached via USB to NODE_ID=0. Do not operate simultaneously
with `pio device monitor` on the same USB serial port.
"""
from __future__ import annotations

import argparse
from collections import deque
import json
import logging
import os
import time
from dataclasses import dataclass, field
from urllib.error import HTTPError, URLError
from urllib.request import Request, urlopen

LOGGER = logging.getLogger("lora-bridge")
PREFIX = "ENVELOPE_JSON "
MIN_UNIX_US = 1_577_836_800_000_001
MAX_UNIX_US = 4_000_000_000_000_000


@dataclass
class GatewayBridge:
    api_base: str
    allow_demo: bool = False
    dry_run: bool = False
    api_key: str | None = None
    boot_id: str | None = None
    epoch_minus_root_us: int | None = None
    sent: set[tuple[str, str, int]] = field(default_factory=set)
    sent_order: deque[tuple[str, str, int]] = field(default_factory=deque)

    def process_line(self, line: str, receive_unix_us: int | None = None) -> dict | None:
        if not line.startswith(PREFIX):
            if line.startswith(("GW_BOOT", "SYNC_CHAIN", "AUDIO_", "Radio ready", "UPLINK")):
                LOGGER.info("GW: %s", line.rstrip())
            return None
        try:
            message = json.loads(line[len(PREFIX):])
            if not isinstance(message, dict):
                raise ValueError("Not an object")
            required = ("boot_id", "node_id", "event_id", "root_start_us",
                        "root_now_us", "sample_rate_hz", "envelope", "demo")
            if any(name not in message for name in required):
                raise ValueError("Missing required fields")
            boot = str(message["boot_id"])
            node = str(message["node_id"])
            event_id = int(message["event_id"])
            root_start_us = int(message["root_start_us"])
            root_now_us = int(message["root_now_us"])
            rate_hz = int(message["sample_rate_hz"])
            samples = message["envelope"]
            demo = message["demo"]
            if node not in ("node0", "node1", "node2", "node3"):
                raise ValueError("Unexpected node_id")
            if not isinstance(demo, bool):
                raise ValueError("demo must be bool")
            if not isinstance(samples, list) or not 1 <= len(samples) <= 200 or any(
                type(x) is not int or not 0 <= x <= 255 for x in samples
            ):
                raise ValueError("Invalid envelope bytes")
            if not (1 <= rate_hz <= 1000) or root_start_us < 0 or root_now_us < root_start_us:
                raise ValueError("Invalid timestamp or sample rate")
            if event_id < 0 or event_id >= 2**32:
                raise ValueError("Invalid event_id")
            if len(boot) != 8 or any(c not in "0123456789abcdefABCDEF" for c in boot):
                raise ValueError("Invalid gateway boot id")
        except (ValueError, TypeError, KeyError, json.JSONDecodeError) as exc:
            LOGGER.warning("Dropped malformed envelope: %s", exc)
            return None

        if demo and not self.allow_demo:
            LOGGER.info("Demo event %s ignored (use --allow-demo for bench test)", event_id)
            return None

        if self.boot_id != boot:
            LOGGER.info("New gateway boot %s: set common Unix epoch mapping", boot)
            self.boot_id = boot
            self.epoch_minus_root_us = None
            self.sent.clear()
            self.sent_order.clear()
        if self.epoch_minus_root_us is None:
            # The gateway's root_now_us was sampled just before printing the line.
            # Receipt latency adds a common epoch bias, not a per-sensor timing offset.
            if receive_unix_us is None:
                receive_unix_us = time.time_ns() // 1000
            self.epoch_minus_root_us = receive_unix_us - root_now_us
        timestamp = self.epoch_minus_root_us + root_start_us
        if not MIN_UNIX_US < timestamp < MAX_UNIX_US:
            LOGGER.warning("Unix time %d outside backend valid range", timestamp)
            return None
        key = (boot, node, event_id)
        if key in self.sent:
            LOGGER.info("Duplicate already submitted %s", key)
            return None
        payload = {
            "node_id": node,
            "window_start_us": timestamp,
            "sample_rate_hz": float(rate_hz),
            "envelope": samples,
            "lora_event_id": event_id,
            "demo": demo,
        }
        for field in ("sync_age_ms", "hops"):
            if field in message:
                value = message[field]
                if type(value) is not int or value < 0 or (field == "hops" and value > 10):
                    LOGGER.warning("Dropped malformed %s: %r", field, value)
                    return None
                payload[field] = value
        if self.dry_run:
            LOGGER.info("DRY-RUN %s id=%d samples=%d", node, event_id, len(samples))
            return payload
        body = json.dumps(payload, separators=(",", ":")).encode("utf-8")
        headers = {"Content-Type": "application/json"}
        if self.api_key:
            headers["X-API-Key"] = self.api_key
        req = Request(self.api_base.rstrip("/") + "/packets", data=body,
                      headers=headers, method="POST")
        try:
            with urlopen(req, timeout=8) as response:
                response.read()
                code = response.status
        except HTTPError as exc:
            detail = exc.read(1024).decode("utf-8", "replace")
            LOGGER.error("POST /packets HTTP %s for %s: %s", exc.code, node, detail)
            return None
        except (URLError, TimeoutError, OSError) as exc:
            LOGGER.error("POST /packets failed for %s: %s", node, exc)
            return None
        if code not in (200, 201):
            LOGGER.error("POST /packets unexpected status=%d", code)
            return None
        self.sent.add(key)
        self.sent_order.append(key)
        if len(self.sent_order) > 2048:
            self.sent.discard(self.sent_order.popleft())
        LOGGER.info("POST OK node=%s event=%d samples=%d unix_start_us=%d status=%d",
                    node, event_id, len(samples), timestamp, code)
        return payload


def main() -> int:
    p = argparse.ArgumentParser(description="LoRa v4 gateway USB serial to FastAPI bridge")
    source = p.add_mutually_exclusive_group(required=True)
    source.add_argument("--port", help="Stable /dev/serial/by-id/... for gateway")
    source.add_argument("--input-log", help="Replay recorded gateway UART log without hardware")
    p.add_argument("--baud", type=int, default=115200)
    p.add_argument("--api", default="http://127.0.0.1:8000")
    p.add_argument("--allow-demo", action="store_true", help="Post generated test envelopes")
    p.add_argument("--dry-run", action="store_true", help="Validate and print without POST")
    p.add_argument("--gateway-cmd", action="append", default=[], metavar="CMD",
                   help='Send a command to a Wi-Fi gateway and exit, e.g. "MODE wifi", '
                        '"SET url https://host", "SET key ...", "STATUS" (repeatable)')
    args = p.parse_args()
    logging.basicConfig(level=logging.INFO, format="%(asctime)s %(levelname)s %(message)s")
    bridge = GatewayBridge(api_base=args.api, allow_demo=args.allow_demo,
                           dry_run=args.dry_run, api_key=os.getenv("IOT_API_KEY"))
    if args.input_log:
        with open(args.input_log, "r", encoding="utf-8", errors="replace") as handle:
            for line in handle:
                bridge.process_line(line.strip())
        return 0
    try:
        import serial
    except ImportError:
        p.error("Install pyserial first: python3 -m pip install pyserial")
    LOGGER.info("Opening gateway %s @ %d baud", args.port, args.baud)
    try:
        with serial.Serial(args.port, args.baud, timeout=1) as conn:
            if args.gateway_cmd:
                for cmd in args.gateway_cmd:
                    conn.write(cmd.encode() + b"\n")
                deadline = time.monotonic() + 3
                while time.monotonic() < deadline:
                    line = conn.readline().decode("utf-8", "replace").strip()
                    if line.startswith("UPLINK"):
                        print(line)
                return 0
            # A Wi-Fi gateway (c6_gateway_wifi) stops posting itself, so nothing is sent twice.
            # Older firmware ignores the line.
            conn.write(b"MODE usb\n")
            while True:
                try:
                    raw = conn.readline()
                    if raw:
                        bridge.process_line(raw.decode("utf-8", "replace").strip())
                except (UnicodeError, ValueError) as exc:
                    LOGGER.warning("Serial decode error: %s", exc)
    except KeyboardInterrupt:
        LOGGER.info("Stopped")
    except serial.SerialException as exc:
        LOGGER.error("Serial port error: %s", exc)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
