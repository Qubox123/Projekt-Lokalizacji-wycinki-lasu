# Stratum / chain LoRa sync v3

## Testbed
* /dev/ttyACM0 – NODE_ID=0: root gateway (stratum 0).
* /dev/ttyACM1 – NODE_ID=1: relay sensor (stratum 1, sync from root, serves leaf).
* /dev/ttyACM3 – NODE_ID=2: leaf sensor (stratum 2, sync from relay).
* **DO NOT flash `/dev/ttyACM2`**: shared with ML team.

Static 0<->1<->2 topology. Each adjacent pair uses `SYNC_REQ`/`SYNC_REPLY`/`SYNC_FOLLOWUP`, and DIO1 TX_DONE/RX_DONE timestamps. NODE2 sends TEST_EVENT to NODE1 with timestamp expressed in NODE1's clock. NODE1 uses its upstream clock discipline to convert event to NODE0's time and queues a FORWARDED_EVENT to NODE0. Version 3 intentionally rejects version 2 frames; flash all 3 devices in succession.

## Install on kryzys-server
From the firmware directory (`communication/firmware`):

```bash
cp src/main.cpp /tmp/lora_main_before_chain.cpp
cp include/protocol.h /tmp/lora_protocol_before_chain.h
unzip -o /tmp/lora_stratum_v3.zip src/main.cpp include/protocol.h include/chain_time.h scripts/add_c6_node2_env.sh tests_native/test_chain_time.cpp -d .
bash scripts/add_c6_node2_env.sh
~/.venvs/platformio/bin/pio run -e c6_gateway -e c6_node1 -e c6_node2
```

Native test (optional):

```bash
g++ -std=c++17 -Wall -Wextra -Werror -Iinclude tests_native/test_chain_time.cpp -o /tmp/test_chain_time
/tmp/test_chain_time
```

## Device verification and flashing
Check `/dev/ttyACM3` is XIAO ESP32-C6, and coordinate use of that board with its owner. Existing `/dev/serial/by-id` links should be preferred to dynamic `/dev/ttyACM*` after resets.

```
~/.venvs/platformio/bin/python -m esptool --port /dev/ttyACM3 chip-id
ls -l /dev/serial/by-id/
```

Flash from `communication/firmware` only after compile success, and only with consent:

```
~/.venvs/platformio/bin/pio run -e c6_gateway -t upload --upload-port /dev/ttyACM0
~/.venvs/platformio/bin/pio run -e c6_node1   -t upload --upload-port /dev/ttyACM1
~/.venvs/platformio/bin/pio run -e c6_node2   -t upload --upload-port /dev/ttyACM3
```

Monitor ports in 3 SSH terminals using `~/.venvs/platformio/bin/pio device monitor -p /dev/ttyACM<N> -b 115200`.

Expected gateway: `EVENT_DIRECT src=1 ...`, `EVENT_2HOP src=2 via=1 ...`.
Expected relay: `SYNC_CHAIN stratum=1 parent=0 ...`, `RELAY queued node=2 ...`, `FORWARD TX_DONE`.
Expected leaf: `SYNC_CHAIN stratum=2 parent=1 ...`.

## What this does NOT prove
* This is a fixed 2-hop chain, **not** NTP itself, LoRaWAN, automatic mesh routing or multihop RF-range measurements.
* TX_DONE/RX_DONE timestamps are still affected by IRQ/software/radio biases: **real clock accuracy is unmeasured**. A common wired trigger and microphone-sample timestamps are needed for TDOA.
* `TEST_EVENT` is synthetic; real microphone/TDOA pipeline not yet connected.
* A root gateway + two sensor nodes yields just two acoustic sensors, **insufficient to uniquely localize a 2D source using unconstrained TDOA**. Need at least 3 non-collinear microphone sensors (plus gateway if not one of them).
* A node's stratum indicates topology depth and generally adds uncertainty, but the accumulated timing error must be measured.
* Radio transmission consumes airtime on both uplink and relay. Check band-specific regional RF duty-cycle constraints before deployment; this is a small lab demo with 60-second sync and test-event periods, no ACK/queue persistence.
