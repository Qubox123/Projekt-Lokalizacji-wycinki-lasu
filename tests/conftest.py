"""Wspólne ustawienia testów"""
import os

os.environ["DATABASE_URL"] = "sqlite:///./test.db"
os.environ.pop("TB_TOKEN", None)
os.environ.pop("TB_NODE_TOKENS", None)
os.environ.pop("API_KEY", None)

import pytest
from fastapi.testclient import TestClient

from app.database import Base, engine
from app.main import app

NODES = {"N1": (50.0535, 19.8560), "N2": (50.0560, 19.8590), "N3": (50.0535, 19.8620)}
T0 = 1_763_380_800_000_000

@pytest.fixture
def client():
    Base.metadata.drop_all(bind=engine)
    Base.metadata.create_all(bind=engine)
    c = TestClient(app)
    for node_id, (lat, lon) in NODES.items():
        c.put(f"/nodes/{node_id}", json={"lat": lat, "lon": lon})
    return c
