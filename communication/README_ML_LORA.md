# Detektor piły (ML) + LoRa v4 — jeden firmware na XIAO ESP32-C6

**Gałąź:** `feature/ml-lora` (od `feature/iot-audio-integration`, `a5ab946`).
**Stan:** kod przetestowany na komputerze; wszystkie środowiska (`c6_gateway/node1/node2` oraz
`c6_*_ml`) budują się na platformie zespołu LoRa: `espressif32 @ 8.0.0`, Arduino core 3.3.12
(ESP-IDF 5.5.5). **Nie był jeszcze uruchomiony na płytce.**

Bez flagi `ML_DETECTOR` firmware działa dokładnie jak dotąd, łącznie z wyzwalaniem progiem
głośności (`NOT_ML`). Ścieżka ML jest włączana osobnymi środowiskami `c6_*_ml`.

## Jak to działa

```
mikrofon GPIO0 ─┐  ADC1 DMA 64 kHz (na zmianę) ─ bateria GPIO5 (średnia, ADC_DIAG)
                ▼
 zadanie ml_capture (prio 5)
   32 kHz ─▶ filtr półpasmowy 41 wsp. (= resample_poly z treningu) ─▶ 16 kHz PCM16
              ├─▶ EnvelopeRing: obwiednia 100 Hz, ostatnie 4 s
              └─▶ bloki 0,5 s ─▶ kolejka
 zadanie ml_infer (prio 1, jak loop)
   okno 1 s co 0,5 s ─▶ log-mel 49×40 + odejmowanie tła ─▶ TFLite Micro (v2) ─▶ p
   ─▶ alarm 2 z 3 (próg 0,6) + przerwa 90 s ─▶ prośba o obwiednię 2 s
 ml_capture wycina z pierścienia 2 s okien, które dały alarm
   ─▶ MlEvent (200 × uint8 @ 100 Hz, czas pierwszej próbki, p_max)
 loop() (bez zmian w radiu): submitEnvelope(...) ─▶ LoRa ─▶ gateway ─▶ ENVELOPE_JSON
```

- **32 kHz + filtr zamiast 16 kHz z ADC:** model był trenowany na audio przepróbkowanym przez
  `scipy.signal.resample_poly`. Próbkowanie prosto z 16 kHz (bez filtra antyaliasingowego)
  albo filtr 7 kHz zmieniają pasmo 7–8 kHz. Na tym mikrofonie p w ciszy rosło wtedy z ~0,1 do
  0,3–0,8, co wyszło przy analizie `chainsaw_adc_firmware` r3.
- **Obwiednia:** ma tę samą skalę co `EnvelopeFromAdc` (RMS w LSB ADC ×4). Obejmuje 2 s, na
  które przypadają trzy głosujące okna (koniec najnowszego okna − 2 s … koniec). Dzięki temu
  wysyłany jest moment pojawienia się piły, a `first_sample_local_us` to czas **pierwszej
  próbki akwizycji**. Jeśli alarm przyjdzie tuż po starcie strumienia, początek przesuwa się
  na początek strumienia.
- **Znaczniki czasu:** liczone jak w `AudioCaptureC6`, czyli szacowane z odczytu DMA,
  **nieskalibrowane**. Uwzględniają też opóźnienie filtra (20 próbek przy 32 kHz).
- **Radio się nie zmienia:** `loop()` kończy się `delay(1)`, więc inferencja z tym samym
  priorytetem (1) nie blokuje obsługi SX1262 dłużej niż 1 tick. Zdarzenie czekające na
  synchronizację zegara jest ponawiane przez 30 s (`submitEnvelope` odmawia, gdy węzeł nie
  jest zsynchronizowany).
- **Przerwy w danych i zegar ADC:** ADC na C6 chodzi ok. 0,17% szybciej niż nominalne 32 kHz
  (pomiar na 3 płytkach). Oryginalne sprawdzanie skoku czasu > 20 ms uznawało to za przerwę i
  resetowało detektor co 12 s. Teraz odchyłka jest śledzona płynnie w znacznikach czasu
  (`adc_clock_ppm` w `ADC_DIAG`). Filtr, profil tła i głosy alarmu resetuje tylko prawdziwa
  utrata danych: przepełnienie DMA (`on_pool_ovf`), błąd odczytu albo skok > 200 ms.

## Pliki

| Plik | Co |
|---|---|
| `firmware/include/ml/adc_fir.h`, `adc_decimator.h` | filtr półpasmowy 32→16 kHz (z r3) |
| `firmware/include/ml/audio_dsp.h` | cechy log-mel 49×40, tło, kwantyzacja, `AlarmDecision` (z r3, w samych nagłówkach) |
| `firmware/include/ml/feature_config.h`, `chainsaw_model_data.h` | eksport modelu `chainsaw_detector/out_unified_v2` |
| `firmware/include/ml/envelope_ring.h` | pierścień obwiedni 100 Hz / 4 s, wycinanie okna po czasie |
| `firmware/include/ml/event_policy.h` | 2 z 3, przerwa między zdarzeniami, okno obwiedni |
| `firmware/include/ml/chainsaw_model.h`, `src/chainsaw_model_tflm.cpp` | TFLite Micro (budowane tylko z `ML_DETECTOR=1`) |
| `firmware/include/ml/ml_audio_c6.h` | ADC 64 kHz, zadania przechwytywania i inferencji (ESP32-C6) |
| `firmware/src/main.cpp` | `#if ML_DETECTOR`: zdarzenia ML → `submitEnvelope()`, `ADC_DIAG` z p |
| `firmware/platformio.ini` | `c6_gateway_ml`, `c6_node1_ml`, `c6_node2_ml` |
| `firmware/tests_native/test_ml_pipeline.cpp` | testy decymatora, cech, pierścienia i polityki zdarzeń |
| `firmware/tests_native/ml_host/` | test całej ścieżki w zamkniętej pętli na nagraniach z płytki |
| `firmware/tests_native/ml_stubs/` | zaślepki FreeRTOS/ADC do sprawdzania składni ścieżki ML |

Flagi: `ML_THRESHOLD_PERCENT` (domyślnie 60), `ML_EVENT_COOLDOWN_S` (90),
`ML_LOG_WINDOWS` (1 = linia `ML_WIN p=… alarm=… dsp_ms … net_ms … lag_ms` co 0,5 s).

## Testy (na komputerze)

```bash
cd communication/firmware
bash scripts/test_host_v4.sh          # dotychczasowe testy + ML + składnia main.cpp z ML_DETECTOR=1
```
Na macOS (clang) zastany test składni `main.cpp` dla `NODE_ID=0` zgłasza nieużywane stałe.
Na Linuksie (GCC) przechodzi. Lokalnie można dodać `-Wno-unused-const-variable`.

Test całej ścieżki: kod firmware'u (C++) liczy cechy, alarm i obwiednię, a model int8 działa
w Pythonie (TFLite) i odsyła p, tak jak na płytce (p steruje aktualizacją tła). Wynik jest
porównywany z potokiem treningowym w Pythonie:
```bash
<venv chainsaw_detector>/bin/python tests_native/ml_host/check_ml_pipeline.py nagrania/*.raw
```
Wyniki na nagraniach z mikrofonu tej płytki (rejestrator ADC 32 kHz, próg 0,6):

| nagranie | p med. firmware / Python | alarmy firmware / Python | max \|Δp\| | zdarzenia LoRa |
|---|---|---|---|---|
| cisza 120 s | 0,11 / 0,11 | 0% / 0% | 0,03 | 0 |
| komputer obok 120 s | 0,20 / 0,20 | 0% / 0% | 0,05 | 0 |
| piła z głośnika 1 m | 0,89 / 0,89 | 81% / 81% | 0,03 | 2 (start + po 90 s), obwiednia na pile |
| piła 2 m (ledwo słyszalna) | 0,38 / 0,38 | 15% / 16% | 0,06 | 1 |
| piła 3 m (niesłyszalna) | 0,21 / 0,21 | 0% / 0% | 0,05 | 0 |

## Do zrobienia

1. **Platforma:** przypięta w `platformio.ini` (`espressif32 @ 8.0.0`, tak jak u zespołu LoRa).
   TFLite Micro jest wbudowane w Arduino core 3.3.12 (`esp-tflite-micro` 1.4.0, r3 używał
   1.3.2: te same operatory, do potwierdzenia na płytce).
2. **Pomiar na płytce:** RAM statyczny po buildzie to 40% (132 kB), do tego na heapie arena
   TFLM 112 kB i kolejki ~33 kB, więc zapas jest mały. `ML_READY … free_heap=` pokaże, ile
   zostało. Trzeba też sprawdzić czas `dsp_ms + net_ms` < 500 ms (`ML_WIN`) przy pracującej
   LoRze. W r3 było to 250 + 180 ms bez radia. Jeśli się nie zmieści, trzeba przejść na FFT
   stałoprzecinkowe. W wersji ML audio startuje przed radiem, więc sam detektor można
   sprawdzić także na płytce bez SX1262 (logi `ML_WIN`; zdarzenia nie zostaną wysłane).
3. **Test łańcucha 3 węzłów:** `SYNC_CHAIN`, piła przy węźle 2, `ML_EVENT` →
   `AUDIO_COMPLETE origin=2` → `ENVELOPE_JSON` → `gateway_bridge.py` w trybie `DRY-RUN`.
4. **p w metadanych (propozycja, do uzgodnienia z Wojtkiem):** `AudioMetaFrame` ma wolny bajt
   `reserved`. Można w nim przesłać `p_max × 255` bez zmiany rozmiaru ramki i wersji
   protokołu. Potrzebne byłyby jeszcze: pole w `EnvelopeEvent` i assemblerze, `"p"` w
   `ENVELOPE_JSON`, przekazanie w `gateway_bridge.py` i opcjonalne pole w `PacketIn` backendu.
   Na razie niezaimplementowane.
5. **`chainsaw_detector/` na tej gałęzi jest starszy niż na `model`:** `config.py` ma
   `LOG_EPS = 1e-6`, a v2 trenowano z `1e-10`. Firmware bierze wartości z
   `feature_config.h`, więc działa poprawnie, ale Python na tej gałęzi liczy inaczej. Warto
   scalić `model`.
6. **Próg:** w README integracji było 0,8. Po poprawce filtra 0,6 nie daje fałszywych alarmów
   w ciszy ani od komputera, a 0,8 obcina część detekcji. Próg ustawia
   `ML_THRESHOLD_PERCENT` i trzeba go zweryfikować w terenie.
