import os

DATABASE_URL = os.getenv("DATABASE_URL", "sqlite:///./lokalizator.db")


API_KEY = os.getenv("API_KEY")

# węzły

# Węzeł jest "online", jeśli przysłał status albo pakiet w ciągu tylu sekund.
ONLINE_TIMEOUT_S = 30 * 60


MAX_SYNC_AGE_MS = 10 * 60 * 1000

# grupowanie

# Ile węzłów musi usłyszeć zdarzenie, żeby dało się policzyć pozycję
MIN_NODES = 3

# Tolerancja przy łączeniu okien w jedno zdarzenie [µs].
MAX_GAP_US = 1_500_000

# Ile sekund czekamy na pakiety od brakujących węzłów, zanim zamkniemy zdarzenie.
EVENT_TIMEOUT_S = 120

# Co ile sekund działa pętla w tle (zamykanie starych zdarzeń + wysyłka do ThingsBoard).
CLEANUP_INTERVAL_S = 10

# lokalizacja

# Prędkość dźwięku [m/s].
SPEED_OF_SOUND = 343.0

# Ile metrów poza węzły szukamy źródła.
SEARCH_MARGIN_M = 200.0

# Krok siatki przy szukaniu punktu startowego [m].
GRID_STEP_M = 5.0

# Minimalna korelacja obwiedni (0..1), żeby uznać różnicę czasu za wiarygodną.
MIN_CORRELATION = 0.3

# Zapas [s] na dopuszczalną różnicę czasu między parą węzłów
TDOA_MARGIN_S = 0.05

# Zakładana niepewność wyznaczenia różnicy czasu [s]. Z niej liczymy promień błędu.
TDOA_SIGMA_S = 0.01

HUBER_SCALE_M = 10.0

# Dwa rozwiązania dalej od siebie niż tyle metrów to dwa różne kandydaty.
AMBIGUITY_DIST_M = 50.0

# thingsboard

TB_TOKEN = os.getenv("TB_TOKEN")

# Serwer MQTT ThingsBoard Cloud EU. 8883 = połączenie szyfrowane (TLS), 1883 = bez szyfrowania.
TB_MQTT_HOST = os.getenv("TB_MQTT_HOST", "mqtt.eu.thingsboard.cloud")
TB_MQTT_PORT = int(os.getenv("TB_MQTT_PORT", "8883"))
TB_MQTT_TLS = os.getenv("TB_MQTT_TLS", "1" if TB_MQTT_PORT == 8883 else "0") == "1"

# Profil urządzeń-węzłów w ThingsBoard
TB_NODE_PROFILE = os.getenv("TB_NODE_PROFILE", "node")

TB_SKIP_NODE_PREFIX = "sim"