import json
import os

DATABASE_URL = os.getenv("DATABASE_URL", "sqlite:///./lokalizator.db")


API_KEY = os.getenv("API_KEY")


# Węzeł jest "online", jeśli przysłał status albo pakiet w ciągu tylu sekund.
ONLINE_TIMEOUT_S = 30 * 60

MAX_SYNC_AGE_MS = 10 * 60 * 1000


MIN_NODES = 3

MAX_GAP_US = 1_500_000

EVENT_TIMEOUT_S = 120

# Co ile sekund działa pętla w tle (zamykanie starych zdarzeń + wysyłka do ThingsBoard).
CLEANUP_INTERVAL_S = 10

SPEED_OF_SOUND = 343.0

SEARCH_MARGIN_M = 200.0

GRID_STEP_M = 5.0

MIN_CORRELATION = 0.3

TDOA_MARGIN_S = 0.05

TDOA_SIGMA_S = 0.01

HUBER_SCALE_M = 10.0

AMBIGUITY_DIST_M = 50.0


# Token urządzenia z ThingsBoard
TB_HOST = os.getenv("TB_HOST", "https://eu.thingsboard.cloud")
TB_TOKEN = os.getenv("TB_TOKEN")


try:
    TB_NODE_TOKENS: dict[str, str] = json.loads(os.getenv("TB_NODE_TOKENS") or "{}")
except json.JSONDecodeError as e:
    raise ValueError(f"TB_NODE_TOKENS musi być poprawnym JSON-em, np. {{\"node0\": \"abc\"}}: {e}")
