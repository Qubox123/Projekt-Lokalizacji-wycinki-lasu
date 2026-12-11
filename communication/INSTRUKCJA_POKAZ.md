# Pokaz: brama LoRa przez USB do laptopa z backendem

Instrukcja dla osoby lub agenta na laptopie, do którego przez USB podłączona jest brama.
Repozytorium: https://github.com/Qubox123/Projekt-Lokalizacji-wycinki-lasu,
**gałąź `feature/gateway-wifi`** (zawiera firmware wgrany na płytki, most i backend z `main`).
Opis bramy z Wi-Fi: [README_GATEWAY_WIFI.md](README_GATEWAY_WIFI.md).

```bash
git clone -b feature/gateway-wifi https://github.com/Qubox123/Projekt-Lokalizacji-wycinki-lasu
cd Projekt-Lokalizacji-wycinki-lasu
# albo w istniejącym klonie: git fetch origin && git switch feature/gateway-wifi
```

Wszystkie polecenia poniżej uruchamiaj z katalogu głównego repozytorium.
Zadanie: odbierać zdarzenia z bramy LoRa przez USB i sprawdzić, że trafiają do backendu.
**Nie wgrywaj firmware na płytki.** Wszystko poniżej tylko czyta port i wysyła komendy
konfiguracyjne.

## Sprzęt (stan na 2026-12-11)

| Płytka (koniec MAC) | Rola | Gdzie |
|---|---|---|
| `90:D8:1C` | **brama** (node0), bez mikrofonu, firmware `c6_gateway_wifi` | USB do tego laptopa |
| `B2:58:08` | węzeł 1 (przekaźnik), mikrofon | zasilanie dowolne |
| `B1:B9:98` | węzeł 2 (przekaźnik), mikrofon | zasilanie dowolne |
| `B1:1E:9C` | węzeł 3 (koniec łańcucha), mikrofon | zasilanie dowolne |

Łańcuch radiowy: węzeł 3 → 2 → 1 → brama. Brama ustawiona jest w **trybie USB**
(`UPLINK_STATUS mode=usb`): ma wyłączone Wi-Fi i sama nic nie wysyła. Zdarzenia wypisuje
na USB jako linie `ENVELOPE_JSON`, a do backendu przekazuje je most `gateway_bridge.py`.

Węzły wysyłają zdarzenie tylko po wykryciu piły przez model (alarm 2 z 3 okien, p ≥ 0,6),
najwyżej raz na 90 s na węzeł. W ciszy nie ma żadnych pakietów, to normalne. Do testu
puścić nagranie piły z głośnika ok. 1 m od węzła z mikrofonem.

## 1. Most

Używaj `communication/gateway_bridge.py` z tej gałęzi. Wersja z `main` odrzuca `node3`
("Unexpected node_id") i nie zna opcji `--gateway-cmd`. Wymaga tylko `pyserial`:

```bash
pip install -r communication/requirements-bridge.txt
```

## 2. Port bramy

- Linux: `/dev/serial/by-id/usb-Espressif_USB_JTAG_serial_debug_unit_10:BD:A3:90:D8:1C-if00`
  (użytkownik w grupie `dialout`).
- Windows: port COM z Menedżera urządzeń ("USB JTAG/serial debug unit"); jeśli płytek jest
  kilka, sprawdź MAC: `python -m esptool --port COMx chip-id` (to resetuje płytkę, patrz
  punkt 6).

Port może mieć otwarty **tylko jeden program** (most albo monitor, nie oba naraz).

## 3. Sprawdzenie bramy (przed uruchomieniem mostu)

```bash
python3 communication/gateway_bridge.py --port <PORT> --gateway-cmd STATUS
```

Oczekiwane: `UPLINK_STATUS mode=usb wifi=down ...`. Pole `queued=N` to zdarzenia zebrane,
gdy brama była w trybie Wi-Fi; w trybie USB nie zostaną wysłane, można je zignorować.
Jeśli nie ma żadnej odpowiedzi: zły port albo inny program trzyma port.

## 4. Backend

Uruchom backend (kod w `app/` jest taki sam jak na `main`). Jeśli na laptopie działa już
backend z innej wersji, użyj go i pomiń instalację; ważne jest tylko zarejestrowanie węzłów.

```bash
pip install -r requirements.txt paho-mqtt
export API_KEY=<klucz>        # opcjonalnie; bez niego zapis jest otwarty
uvicorn app.main:app --host 0.0.0.0 --port 8000
```

Zarejestruj węzły z mikrofonami (bez tego `POST /packets` zwraca 404). Pozycje wpisz
prawdziwe; do testu na stole mogą być dowolne różne punkty:

```bash
for n in 1 2 3; do
  curl -s -X PUT http://127.0.0.1:8000/nodes/node$n -H 'Content-Type: application/json' \
    -H "X-API-Key: $API_KEY" -d '{"lat": 50.05, "lon": 19.85, "active": true}'
done
curl -s http://127.0.0.1:8000/health
curl -s http://127.0.0.1:8000/nodes
```

`node0` (brama) nie jest potrzebny, bo brama nie ma mikrofonu. Jeśli w bazie są węzły
testowe `sim1`–`sim3` albo stary `node0` jako aktywne i online, zdarzenie czeka na nie do
120 s: wyłącz je przez `PUT /nodes/<id>` z `{"active": false}`.

## 5. Uruchomienie mostu

Najpierw na sucho (pokazuje, co by wysłał):

```bash
python3 communication/gateway_bridge.py --port <PORT> --api http://127.0.0.1:8000 --dry-run
```

Potem naprawdę:

```bash
export IOT_API_KEY=<ten sam klucz co API_KEY backendu>   # jeśli backend ma klucz
python3 communication/gateway_bridge.py --port <PORT> --api http://127.0.0.1:8000
```

Przy starcie most wysyła bramie `MODE usb` (w logu `GW: UPLINK_MODE usb`). Nie dodawaj
`--allow-demo`: firmware nie wysyła sztucznych danych.

Co powinno być w logu mostu:

| Linia | Znaczenie |
|---|---|
| `GW: UPLINK_MODE usb` | brama potwierdziła tryb USB |
| `GW: AUDIO_COMPLETE origin=N via=1 hops=H ...` | brama odebrała zdarzenie z węzła N (H = N−1 przeskoków przez przekaźniki) |
| `POST OK node=nodeN event=... status=201` | pakiet zapisany w backendzie |
| `POST /packets HTTP 404 ... Nieznany węzeł` | węzeł niezarejestrowany, patrz punkt 4 |
| `POST /packets HTTP 401` | zły albo brak `IOT_API_KEY` |
| `POST /packets failed ... Connection refused` | backend nie działa albo zły `--api` |

Linie `SYNC_CHAIN` z węzłów nie są widoczne na bramie. Brama pokazuje tylko swoje logi
i zdarzenia.

## 6. Jak sprawdzić, że wszystko działa

1. `GET /health` → `{"status":"ok"}`.
2. Puść piłę z głośnika przy jednym węźle (najprościej węzeł 1). Po kilku sekundach
   w moście: `AUDIO_COMPLETE origin=1` i `POST OK node=node1 ... status=201`.
3. `curl -s 'http://127.0.0.1:8000/packets?limit=5'`: pakiet z `node_id`, `n_samples: 200`
   i `event_id`.
4. `curl -s 'http://127.0.0.1:8000/events?limit=5'`: z jednego węzła zdarzenie ma status
   `open`, a po 120 s `incomplete`; to poprawne. Status `localized` (z `lat`/`lon`) pojawi
   się dopiero, gdy ten sam dźwięk usłyszą 3 węzły w odstępie ≤ 1,5 s, czyli przy
   głośniku słyszalnym dla wszystkich trzech (na stole: głośno, na środku).
5. Węzły 2 i 3 sprawdź tak samo; `hops` w pakiecie powinno wynosić odpowiednio 1 i 2.

## 7. Gdy coś nie działa

- **Brak `AUDIO_COMPLETE` mimo piły:** węzeł nie wykrył (za cicho/za daleko) albo nie ma
  synchronizacji zegara. Po resecie płytek pierwsza synchronizacja trwa ok. 10–30 s od
  startu, a węzeł bez synchronizacji nie wysyła zdarzeń. Jeśli brama była restartowana
  (np. przez esptool albo odłączenie USB), zrestartuj węzły w kolejności 1 → 2 → 3
  (odłączenie zasilania na 2 s), inaczej mają stary zegar.
- **Podgląd surowych logów bramy** (zamiast mostu, nie jednocześnie):
  `python3 -m serial.tools.miniterm <PORT> 115200` (wyjście Ctrl+]). Otwarcie portu tym
  narzędziem lub mostem nie resetuje płytki; esptool i `pio device monitor` resetują.
- **Diagnostyka węzła:** podłącz węzeł przez USB i otwórz miniterm. Co 0,5 s
  `ML_WIN p=...` (wynik modelu), co 60 s `SYNC_CHAIN stratum=N ...` (synchronizacja OK),
  po wykryciu `ML_EVENT` i `AUDIO_ACK_RX`. `AUDIO_FAILED` = zdarzenie nie doszło po
  3 próbach (zasięg/kolizje).
- **Powrót bramy na Wi-Fi** (tylko gdy most ma przestać działać):
  `python3 communication/gateway_bridge.py --port <PORT> --gateway-cmd "SET url https://<backend>" --gateway-cmd "SET key <klucz>" --gateway-cmd "MODE wifi" --gateway-cmd STATUS`.
  Hotspot: `samsungs9+ad43`. Przy działającym moście brama i tak wraca do USB.

## Czego nie robić

- Nie wgrywać firmware ani nie uruchamiać esptool bez potrzeby (reset bramy rozsynchronizuje
  węzły, patrz punkt 7).
- Nie zapisywać kluczy API w repozytorium ani w poleceniach w historii, jeśli to możliwe.
- Nie uruchamiać dwóch programów na porcie bramy jednocześnie.
