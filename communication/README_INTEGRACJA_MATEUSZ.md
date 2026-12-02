# IoT – LoRa v4.2: komunikacja i integracja z detektorem piły

**Repo:** https://github.com/Qubox123/Projekt-Lokalizacji-wycinki-lasu  
**Gałąź:** [`feature/iot-audio-integration`](https://github.com/Qubox123/Projekt-Lokalizacji-wycinki-lasu/tree/feature/iot-audio-integration)  
**Ostatni potwierdzony push:** `83886e2` – działająca sprzętowo wersja diagnostyczna **v4.2** (nie gotowy firmware ML).

## Co już działa

- **Sprzęt:** Seeed XIAO **ESP32-C6** + Wio-SX1262, LoRa 868 MHz. PlatformIO używa Arduino Core dla ESP32 (to framework, nie płytka Arduino). Historyczny kod Pycom LoPy jest osobny.
- **Audio:** analogowy mikrofon SparkFun BOB-12758: `AUD → GPIO0` (ADC continuous/DMA, nominalnie 16 kHz). Obwiednia: **200 wartości uint8 przy 100 Hz** (okno 2 s). Bateria: dzielnik 47 kΩ + 47 kΩ na GPIO5, aktualnie tylko surowy odczyt ADC.
- **LoRa:** synchronizacja czasu `SYNC_REQ/REPLY/FOLLOWUP`, korekta offsetu i dryftu, trasa statyczna **Node 2 → Node 1 (relay) → Node 0 (gateway)**, fragmentacja `AUDIO_META/CHUNK`, CRC32, ACK i retransmisje.
- **Gateway:** `ENVELOPE_JSON` na USB → `communication/gateway_bridge.py` → gotowy do `POST /packets` w FastAPI Wojtka Deca.
- **Wykonane testy:** build dla trzech ról ESP32-C6; na prawdziwych urządzeniach `SYNC_CHAIN`, `AUDIO_ACK_RX`, `AUDIO_COMPLETE origin=1` oraz **`AUDIO_COMPLETE origin=2 via=1 hops=1`**. Mostek Python odczytał rzeczywiste obwiednie `node0/1/2` w trybie `DRY-RUN` (nie wysłano jeszcze do Azure).

## Co jest do zrobienia z Mateuszem

1. **Podłączyć model v2 TFLite Micro** (`chainsaw_detector/out_unified_v2`) i preprocessing `chainsaw_detector/firmware/src/features.cpp` do istniejącego strumienia próbek z **GPIO0**. Obecny firmware detektora Mateusza zakłada **ESP32-S3 + I2S/PDM**; finalny układ Krzyśka to **ESP32-C6 + mikrofon analogowy ADC**, więc wejście audio wymaga adaptacji.
2. Zachować parametry detektora: okno **1 s**, krok **0,5 s**, próg **0,8**, alarm **2 z 3** (Mateusz powinien potwierdzić docelowy model/parametry). Modele v2 i eksperymentalny v3 są już dołączone do gałęzi integracyjnej.
3. Po alarmie przekazać odpowiednie dwusekundowe okno obwiedni do `submitEnvelope(samples, 200, 100, first_sample_local_us)`; czas musi dotyczyć **pierwszej próbki akwizycji**, nie końca inferencji. Ciężkie obliczenia nie mogą blokować ADC ani obsługi SX1262.
4. Zbudować i sprawdzić jeden wspólny firmware **ADC → detektor ML → obwiednia → LoRa → gateway**. Następnie osobno zwalidować opóźnienia ADC/zegarów i lokalizację TDOA z trzema mikrofonami.

**Aktualny stan:** v4.2 uruchamia transmisję po **progu głośności (`NOT_ML`)**, nie po detekcji piły. Odrębny patch **v4.3** z integracją ML został przygotowany, lecz **nie mamy potwierdzenia jego pushu, kompilacji dla C6 ani testu na urządzeniu**. `UNCALIBRATED` w logach oznacza niezmierzone opóźnienia sprzętowe, nie brak synchronizacji.

## Główne pliki i budowanie

| Co | Gdzie |
|---|---|
| LoRa, zegary, relay, `submitEnvelope()` | `communication/firmware/src/main.cpp` |
| GPIO0/GPIO5, ADC/DMA | `communication/firmware/include/audio_capture_c6.h` |
| Obwiednia 16 kHz → 100 Hz | `communication/firmware/include/envelope_from_adc.h` |
| Konfiguracja trzech ról | `communication/firmware/platformio.ini` |
| UART → FastAPI | `communication/gateway_bridge.py` |
| Detektor i modele Mateusza | `chainsaw_detector/firmware/`, `chainsaw_detector/out_unified_v2/` |

```bash
cd communication/firmware
pio run -e c6_gateway -e c6_node1 -e c6_node2
```

**Prośba:** potwierdź, czy bazujemy na modelu v2 i połączymy Twoje TFLite/preprocessing z istniejącym ADC GPIO0. Zachowajmy działający protokół LoRa; zależy nam na jednym wspólnym firmware przed testami terenowymi.
