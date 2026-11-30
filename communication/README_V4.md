# LoRa v4 — transport obwiedni do FastAPI/TDOA

**Status 2026-11-30:** implementacja protokołu i adaptera, testy C++ i Python na host; kompilacja docelowa PlatformIO i test terenowy **jeszcze nieprzeprowadzone**. Nie zastępuje firmwaru mikrofonu/ML Mateusza.

## Architektura

```
[ESP32-C6 node0 (gateway + opcjonalny mikrofon)]
  ^  LoRa (ACK, envelope, synchronizacja)
  |
[ESP32-C6 node1 (mikrofon + relay, stratum 1)]
  ^  LoRa (ACK, envelope, synchronizacja)
  |
[ESP32-C6 node2 (mikrofon, stratum 2)]

node0 -- USB/UART: ENVELOPE_JSON --> gateway_bridge.py --> HTTP POST /packets
                                        |
                          FastAPI / app.group / app.localization
```

**Uwaga:** aby wykonać 2D TDOA potrzebujemy **trzech sensorów akustycznych**, więc node0 musi mieć mikrofon albo należy dołożyć kolejny węzeł. Pozycje wszystkich mikrofonów trzeba zarejestrować w backendzie.

## Format danych (zgodny z `app/schemas.py`)

- Audio wejściowe modelu: potencjalnie 16 kHz (osobna warstwa Mateusza).
- Obwiednia po agregacji: **100 Hz, do 200 próbek uint8**, zwyczajowo 200 próbek = 2 s.
- `first_sample_local_us`: czas **pierwszej** próbki okna w zegarze lokalnym ESP, nie czas decyzji klasyfikatora i nie czas wysyłki.
- `ClockDiscipline` przelicza `node2 -> node1 -> node0`, a mostek przelicza monotoniczny czas node0 na Unix µs jednym offsetem na sesję uruchomienia gatewaya.
- Pakiet HTTP (istniejąca schema):

```json
{
  "node_id": "node2",
  "window_start_us": 1796000000000000,
  "sample_rate_hz": 100.0,
  "envelope": [6, 8, 14, 24, 30, 27, 20]
}
```

Przykład skrócony do 7 próbek; transmisja typowa = 200. `window_start_us` jest Unix µs (adapter tworzy wartość na podstawie uptime), nie względnym czasem ESP. Backend sam używa znaczników czasu w korelacji.

## Ramki LoRa (protokół v4)

Każdy moduł ma te same parametry 868 MHz, BW125 kHz, SF7, CR4/5.

| Typ | Rozmiar | Dane |
|---|---:|---|
| SYNC_REQ/REPLY/FOLLOWUP | 32 B | synchronizacja v3 zachowana |
| AUDIO_META | 36 B | origin, event_id, czas pierwszej próbki względem parent, rate, count, hops, sync age, flags, CRC32 |
| AUDIO_CHUNK | 80 B | event_id, numer porcji, 64 bajty danych (4 porcje przy 200 próbkach) |
| AUDIO_ACK | 16 B | potwierdzenie całego odebranego zdarzenia |

Kolejność: META → CHUNK 0..3 → ACK. Brak fragmentu lub niezgodny CRC32 skutkuje brakiem ACK i ponowieniem **całego zdarzenia** do 3 prób. Relay przyjmuje i potwierdza do node2 dopiero po złożeniu i zakolejkowaniu całego zdarzenia, potem przekazuje je do node0 i oczekuje ACK node0. Duplikaty ID są odrzucane i ponownie potwierdzane po pełnej retransmisji. Kolejka na node1/node2 mieści do 4 zdarzeń; utracone po wyczerpaniu prób są logowane. Nie ma jeszcze trwałej kolejki Flash ani potwierdzenia dostarczenia HTTP end-to-end.

**SYNC i zdarzenia współdzielą jeden SX1262 (half-duplex).** Tylko jedna transmisja na węzeł. Relay ma statyczną trasę 2→1→0, bez autodetekcji tras/mesh.

## Testy przed użyciem sprzętu

Na Linux, w katalogu `communication/firmware`:

```bash
for f in tests_native/test_*.cpp; do
  g++ -std=c++17 -Wall -Wextra -Werror -Iinclude "$f" -o "/tmp/$(basename "$f" .cpp)" && "/tmp/$(basename "$f" .cpp)"
done
```

Z katalogu repozytorium:

```bash
python3 -m pytest -q communication/tests/test_gateway_bridge.py communication/tests/test_bridge_backend_e2e.py
python3 communication/gateway_bridge.py --input-log communication/tests/fixtures/gateway_envelope.log --dry-run --allow-demo
```

Test backendu korzysta z tymczasowego SQLite, nie dotyka produkcyjnej bazy.
W środowisku czystym zależności backendu zainstaluj przez:
`python3 -m pip install -r communication/requirements-backend-local.txt`.
Mostek UART wymaga dodatkowo `communication/requirements-bridge.txt`.

Na `kryzys-server` uruchom kompilację z czystego klona gałęzi (nie nadpisuj współdzielonego katalogu):

```bash
cd ~/Projects/Projekt-Lokalizacji-wycinki-lasu-lora-v4/communication/firmware
~/.venvs/platformio/bin/pio run -e c6_gateway -e c6_node1 -e c6_node2
```

## Test z modułami (tylko po uzgodnieniu z Krzyśkiem)

Należy flashować **wszystkie trzy** węzły v4; v3 nie współdziała z v4 (`PROTO_VERSION=4`). Identyfikacja wg `/dev/serial/by-id` (nazwy nie zmieniają się przy przenumerowaniu ACM):

- gateway: `..._10:BD:A3:B1:1E:9C-if00`
- relay: `..._10:BD:A3:B1:B9:98-if00`
- leaf: `..._10:BD:A3:90:D8:1C-if00`
- **nie dotykać** płytki kolegów `..._10:BD:A3:B2:58:08-if00`

Domyślnie `DEMO_ENVELOPE=0`: nie ma sztucznych transmisji i firmware oczekuje wywołań `submitEnvelope(...)` z toru mikrofonów. Do jednorazowego testu transportu na stole zmień `-DDEMO_ENVELOPE=0` na `-DDEMO_ENVELOPE=1` w trzech środowiskach C6, przebuduj i wgraj; wysyłana będzie **sztuczna** obwiednia co 120s (pierwsza po 90s+offset). Nie należy interpretować wygenerowanych danych jako pomiarów akustycznych ani jako walidacji TDOA.

Na komputerze podłączonym USB do gatewaya:

```bash
python3 -m pip install -r communication/requirements-bridge.txt
python3 communication/gateway_bridge.py \
  --port /dev/serial/by-id/usb-Espressif_USB_JTAG_serial_debug_unit_10:BD:A3:B1:1E:9C-if00 \
  --api http://127.0.0.1:8000 --dry-run --allow-demo
```

Po sprawdzeniu JSON usuń `--dry-run`, ale **zostaw `--allow-demo` tylko w teście laboratoryjnym**, a do testu terenowego użyj rzeczywistych obwiedni i nie ustawiaj tej opcji. Nie uruchamiaj równolegle `pio device monitor` na porcie gatewaya; port szeregowy obsługuje tylko jeden proces.

Przed uruchomieniem backendu zarejestruj `node0/node1/node2` przez `PUT /nodes/{node_id}` z rzeczywistymi współrzędnymi mikrofonów. Sprawdź `GET /health` oraz `GET /nodes`. Dla demo połączenie HTTP może zwracać 404, jeśli rejestracji nie wykonano.

## Interfejs dla detekcji Mateusza

Po wykryciu piły i po agregacji obwiedni wywołać w zadaniu aplikacyjnym (nie w ISR) funkcję:

```cpp
#include "audio_integration.h"
// first_sample_local_us musi pochodzić z momentu zbierania pierwszej próbki audio
bool accepted = submitEnvelope(envelope_uint8, 200, 100, first_sample_local_us);
```

`accepted=false` oznacza brak świeżej synchronizacji, pełną kolejkę albo błędne dane — aplikacja powinna zarejestrować odrzucenie. Nie należy używać znacznika czasu końca inferencji ML. Mikrofony analogowe wymagają osobnej implementacji próbkowania ADC (jeśli to ostateczny hardware), a model eksportu/DS-CNN wymaga potwierdzenia przez Mateusza. Firmware nie zawiera modelu ani sterownika mikrofonu.

## Krytyczne kwestie terenowe i dokumentacja 07.12

1. **Dokładność synchronizacji jest niezmierzona.** TX_DONE/RX_DONE i `ClockDiscipline` to poprawa metody zbierania danych, nie gwarancja np. 1 µs. Bez zewnętrznego wspólnego impulsu nie wolno deklarować dokładności TDOA.
2. **Zasięg w lesie jest niezmierzony.** Obserwować skuteczność odbioru, RTT, retransmisje, RSSI/SNR, liczbę utraconych zdarzeń i opóźnienie end-to-end.
3. **Ograniczenia pasma 868 MHz.** Wbudowano konserwatywny licznik maks. 36 s oszacowanego czasu TX na ~61 min (1%, 25% zapasu na szacunek airtime); nadmiar transmisji jest odraczany (log `DUTY_LIMIT`). Potwierdzić wymagania konkretnego podpasma i warunki użytkowania przed testem terenowym. Nie traktować jako pełnego certyfikowanego systemu LBT/regulacyjnego.
4. **Test ARQ**: odłączyć leaf na okres jednej transmisji, sprawdzić `AUDIO_RETRY`, potem przywrócić i zobaczyć `AUDIO_ACK_RX`. Po 3 nieudanych próbach zobaczyć `AUDIO_FAILED`.
5. **Gateway+2 węzły = 3 ESP, niekoniecznie 3 mikrofony.** W tym firmware gateway może zgłaszać obwiednie z lokalnego mikrofonu, ale sterownik akustyczny jeszcze nie jest podłączony.
6. **Przechowywanie danych:** gateway uznaje ramkę za dostarczoną po CRC i przekazaniu do USB (ACK hop-by-hop), a nie po HTTP 201; przy zatrzymanym bridge log może zostać utracony. Docelowo potrzebny bufor na dysku / store-and-forward przy niedostępnym backendzie.
7. **Przed spotkaniem 07.12:** dołączyć logi kompilacji trzech ról, wyniki testów natywnych i backendu, zdjęcia instalacji, zmierzony błąd zegarów (jeśli dostępny), tabelę retransmisji i dane lokalizacji z 3 fizycznych mikrofonów (jeśli były mierzone).
