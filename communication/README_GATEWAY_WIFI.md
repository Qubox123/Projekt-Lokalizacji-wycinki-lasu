# Brama przez Wi-Fi (bez komputera przy bramie)

Instrukcja pokazu z bramą przez USB: [INSTRUKCJA_POKAZ.md](INSTRUKCJA_POKAZ.md).

Układ: płytka **bez mikrofonu** jest bramą (`c6_gateway_wifi`), trzy płytki z mikrofonem są
węzłami w łańcuchu **węzeł 3 → węzeł 2 → węzeł 1 → brama** (`c6_node1_ml`, `c6_node2_ml`,
`c6_node3_ml`, `LAST_NODE_ID=3`). Wszystkie płytki muszą mieć firmware z tej gałęzi
(protokół przyjmuje teraz id 0–3).

Brama łączy się z hotspotem, bierze czas z NTP i sama wysyła każde zdarzenie
`POST /packets` (ten sam JSON co `gateway_bridge.py`, nagłówek `X-API-Key`). Linia
`ENVELOPE_JSON` na USB jest wypisywana jak dawniej.

## Konfiguracja

Domyślne wartości są w `firmware/include/secrets.h` (gitignore, wzór: `secrets.example.h`).
Brama trzyma ustawienia w NVS; można je zmienić przez USB bez wgrywania:

```bash
B=/dev/serial/by-id/<port bramy>
python3 communication/gateway_bridge.py --port $B \
  --gateway-cmd "SET url https://<adres backendu>" --gateway-cmd "SET key <klucz>" \
  --gateway-cmd STATUS
```

Komendy: `MODE wifi|usb`, `SET url|key|ssid|pass <wartość>`, `STATUS`.
`UPLINK_STATUS` pokazuje: tryb, Wi-Fi, IP, RSSI, NTP, URL, czy klucz ustawiony, kolejkę.
W logu bramy: `UPLINK_POST nodeN id=… http=201` (wysłane), `UPLINK_WAIT` (brak Wi-Fi/NTP/URL,
zdarzenia czekają w kolejce do 8), `UPLINK_DROPPED` (3× błąd 4xx, np. zły klucz albo
niezarejestrowany węzeł).

W backendzie zarejestrować `node1`, `node2`, **`node3`** z pozycjami (`PUT /nodes/{id}`).
Brama nie ma mikrofonu i nie wysyła pakietów, więc `node0` nie jest potrzebny.

## Awaryjnie przez USB

Podłączyć bramę do komputera i uruchomić most jak dawniej:

```bash
python3 communication/gateway_bridge.py --port $B --api https://<adres backendu>
```

Most przy starcie wysyła `MODE usb`: brama wyłącza Wi-Fi i przestaje wysyłać sama, więc
nic nie idzie podwójnie. Tryb zostaje zapamiętany. Powrót do Wi-Fi:
`--gateway-cmd "MODE wifi"`.

## Ograniczenia

- HTTPS weryfikowany wbudowanym pakietem certyfikatów ESP-IDF; ścieżka HTTP/HTTPS nie była
  jeszcze sprawdzona z prawdziwym hotspotem i backendem.
- Czas uniksowy = czas bramy + przesunięcie z NTP (jedno dla wszystkich węzłów, jak w moście).
- Po restarcie bramy zrestartować węzły w kolejności 1 → 2 → 3 (stare próbki zegara).
- Port USB: bufor 2 kB i limit 1 ms na zapis, więc niewczytywany port nie blokuje już radia
  (wcześniej każdy log czekał do ~2 s i synchronizacja padała).
