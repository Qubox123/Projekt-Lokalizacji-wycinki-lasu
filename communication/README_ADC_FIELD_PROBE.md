# LoRa v4.2 - ADC field probe (before full TFLite integration)

**Purpose:** validate real analogue microphone signal GPIO0 -> 16k ADC DMA -> 200 x 100 Hz amplitude envelope -> LoRa v4 -> gateway USB -> FastAPI `/packets`.

- Target physical hardware XIAO ESP32-C6 + Wio-SX1262; `framework = arduino` means ESP32 Arduino core, NOT Arduino boards or Pycom LoPy.
- The ADC1 driver uses two interleaved channels (GPIO0 microphone, GPIO5 battery divider) at total 32k conversions/s. GPIO5 is currently reported as raw ADC in `ADC_DIAG`, not calibrated battery mV and not sent over LoRa.
- Firmware records approximate acoustic timestamps from DMA buffer read timing. These are **not calibrated** and must not be used to claim accurate TDOA positioning. For precision, implement ADC DMA completion timestamps with a measured fixed delay.
- Emits a 2-second window if any envelope bin exceeds `AUDIO_THRESHOLD` (default 70) with a 90-second cooldown per device. It is a **sound-triggered field probe**, NOT the Mateusz TFLite chainsaw classifier. Threshold requires tuning for microphone noise / analogue gain.
- Without sound, there may be no packets: check logs `ADC_READY`, `ADC_DIAG`, `SYNC_CHAIN`, `ADC_AUDIO_PROBE`, `AUDIO_COMPLETE`, `AUDIO_ACK_RX`.
- Device with `NODE_ID=0` is gateway; its own GPIO0 is also sampled for a third acoustic capture. Two-hop chain delivery is still subject to the airtime budget.
- If `/packets` backend requires a valid API token, set `IOT_API_KEY` **in the bridge process environment**, not in Git.
- To build without this experimental ADC capture: change `-DAUDIO_CAPTURE_C6=1` to `=0` in the relevant PlatformIO environment.
- Bench-test the combined firmware with no hardware modifications and only on devices authorized for flashing. Preserve the previous v4 branch for rollback.
- The old Python Pycom LoPy/SX1272 firmware is separate from the XIAO ESP32-C6/RadioLib implementation.
