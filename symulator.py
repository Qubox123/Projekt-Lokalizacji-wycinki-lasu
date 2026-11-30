"""Udaje bramę: rejestruje 3 węzły testowe (sim1-sim3), losuje miejsce cięcia, wysyła pakiety
na serwer i pokazuje, jak daleko od prawdziwego miejsca wyszedł wynik.

Uruchomienie (serwer musi działać w drugim oknie: uvicorn app.main:app):
    python symulator.py            # jedno cięcie, serwer lokalny
    python symulator.py 5          # pięć cięć, co 3 s

Na serwer w internecie (PowerShell):
    $env:SERVER="https://twoj-adres"; $env:API_KEY="klucz"; python symulator.py 3

Węzły sim1-sim3 to węzły TESTOWE. Po teście na prawdziwym serwerze wyłącz je
(PUT /nodes/sim1 z {"active": false}), żeby grupowanie na nie nie czekało.
"""
import os
import sys
import time

import numpy as np
import requests

from app.localization import LocalFrame
from app.simulation import synth_packets

SERVER = os.getenv("SERVER", "http://127.0.0.1:8000").rstrip("/")
HEADERS = {"X-API-Key": os.environ["API_KEY"]} if os.getenv("API_KEY") else {}
NODES = {"sim1": (50.0535, 19.8560), "sim2": (50.0560, 19.8590), "sim3": (50.0535, 19.8620)}  # Las Wolski


def main(count: int) -> None:
    rng = np.random.default_rng()
    for node_id, (lat, lon) in NODES.items():
        requests.put(f"{SERVER}/nodes/{node_id}", json={"lat": lat, "lon": lon, "active": True},
                     headers=HEADERS, timeout=10).raise_for_status()
        # status testowy: węzeł staje się "online", w ThingsBoard pojawi się bateria
        requests.post(f"{SERVER}/nodes/{node_id}/status", json={"battery_mv": int(rng.integers(3600, 4200))},
                      headers=HEADERS, timeout=10).raise_for_status()

    frame = LocalFrame(np.mean([v[0] for v in NODES.values()]), np.mean([v[1] for v in NODES.values()]))
    xy = np.array([frame.to_xy(*v) for v in NODES.values()])

    for k in range(count):
        true_xy = rng.dirichlet([1, 1, 1]) @ xy   # losowe miejsce w trójkącie węzłów
        t_emit_us = int(time.time() * 1e6)
        for p in synth_packets(NODES, frame.to_latlon(*true_xy), t_emit_us, rng):
            r = requests.post(f"{SERVER}/packets", json=p, headers=HEADERS, timeout=10)
            r.raise_for_status()
        event = requests.get(f"{SERVER}/events/{r.json()['event_id']}", timeout=10).json()

        if event["status"] == "localized":
            x, y = frame.to_xy(event["lat"], event["lon"])
            err = np.hypot(x - true_xy[0], y - true_xy[1])
            print(f"Cięcie {k + 1}: zdarzenie {event['id']}, ({event['lat']:.6f}, {event['lon']:.6f}), "
                  f"promień {event['accuracy_m']} m, błąd naprawdę: {err:.1f} m")
        else:
            print(f"Cięcie {k + 1}: zdarzenie {event['id']} ma status {event['status']}")
        if k < count - 1:
            time.sleep(3)


if __name__ == "__main__":
    main(int(sys.argv[1]) if len(sys.argv) > 1 else 1)
