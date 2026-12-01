# IoT: integracja etap 1 — obwiednia ADC i bridge API

Zmiany przeznaczone dla **feature/lora-v4-envelope** lub nowej gałęzi od niej.
Nie flashuj urządzeń tylko z powodu tego etapu: nie ma jeszcze sterownika ADC ani połączenia z modelem ML.

## Zawartość

- `firmware/include/envelope_from_adc.h`: testowalny blok DSP. Konwertuje **ciągły, nieprzerwany** strumień 12-bitowych próbek ADC o 16 kHz na 200 punktów obwiedni 100 Hz (2 sekundy). Wartości są 8-bitowe. Wzmocnienie i metoda estymacji wymagają późniejszej kalibracji mikrofonów. Nie zastępuje klasyfikatora Mateusza.
- `firmware/tests_native/test_envelope_from_adc.cpp`: test syntetycznego fragmentu sygnału i czasu początku okna.
- `gateway_bridge.py`: przekazuje do `/packets` również `lora_event_id`, `sync_age_ms`, `hops` i `demo`. Obsługuje nagłówek `X-API-Key` ze zmiennej środowiskowej `IOT_API_KEY` (nie wpisywać sekretu w kod).
- `tests/test_gateway_bridge.py`: test nowych pól i nagłówka autoryzacji.

## Co należy zrobić w następnym etapie

1. Odbierać analogowe próbki z **GPIO0** rzeczywistym trybem ADC continuous/DMA ESP32-C6; zachować indeksy próbek i sygnalizować przepełnienie DMA (na przerwę resetować budowanie okna). Sam `EnvelopeFromAdc` **nie pobiera danych z ADC**.
2. W tasku audio, nie w ISR, podawać `pushSample(raw, actual_sample_us, completed)` z czasem rzeczywistej akwizycji. Nie podawać czasu odczytu bufora jako `actual_sample_us`. Sposób przypisania czasu do buforów DMA i korekcja opóźnień wymagają walidacji na sprzęcie.
3. Gdy `pushSample` zwróci true i detektor zgłosi wykrycie, wywołać `submitEnvelope(completed.values, 200, 100, completed.first_sample_local_us)`. Docelowo dobierać dwusekundowe okno wokół detekcji (z pretriggerem), a nie wysyłać wszystkich ciągłych okien.
4. Zmierzyć napięcie baterii przez dzielnik 47k/47k na **GPIO5**. Wartość `battery_mv ≈ 2 × ADC_mV` wymaga kalibracji; statusy przesyłać osobnym pakietem i przez `/nodes/{node_id}/status`.
5. Do integracji klasyfikatora Mateusza wybrać jeden firmware dla ESP32-C6 i skoordynować z jego pracami; nie mieszać starej konfiguracji I2S GPIO1/2 z rzeczywistym analogowym mikrofonem GPIO0.

## Testy bez sprzętu

Z katalogu głównego repo:

```bash
bash communication/firmware/scripts/test_host_v4.sh
python3 -m pytest -q communication/tests/test_gateway_bridge.py communication/tests/test_bridge_backend_e2e.py
```

W celu pracy z chmurowym backendem należy skorzystać z **nowego/obróconego** klucza API w zmiennej środowiskowej. Nie przechowywać klucza w plikach repozytorium lub poleceniach zachowywanych w historii powłoki.
