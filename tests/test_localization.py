"""Testy samego algorytmu (bez bazy i serwera)."""
import numpy as np

from app.localization import LocalFrame, measure_tdoa, solve_position
from app.simulation import synth_packets
from tests.conftest import NODES, T0


def test_frame_round_trip():
    f = LocalFrame(50.05, 19.86)
    lat, lon = f.to_latlon(*f.to_xy(50.0512, 19.8634))
    assert abs(lat - 50.0512) < 1e-9 and abs(lon - 19.8634) < 1e-9


def test_tdoa_sign_and_window_offset():
    a = np.zeros(100); a[30:40] = 1
    b = np.zeros(100); b[45:55] = 1
    dt, corr = measure_tdoa(a, 0.0, b, 0.2, fs=100, max_dt_s=2.0)
    assert abs(dt - 0.35) < 0.005 and corr > 0.9


def test_flat_envelope_gives_no_tdoa():
    assert measure_tdoa([10] * 100, 0.0, [10] * 100, 0.0, fs=100, max_dt_s=1.0) is None


def _run(source_xy, rng, noise=4.0):
    frame = LocalFrame(np.mean([v[0] for v in NODES.values()]), np.mean([v[1] for v in NODES.values()]))
    xy = np.array([frame.to_xy(*v) for v in NODES.values()])
    pk = synth_packets(NODES, frame.to_latlon(*source_xy), T0, rng, noise=noise)
    t_ref = min(p["window_start_us"] for p in pk)
    pairs = []
    for i in range(3):
        for j in range(i + 1, 3):
            max_dt = np.hypot(*(xy[j] - xy[i])) / 343 + 0.05
            m = measure_tdoa(pk[i]["envelope"], (pk[i]["window_start_us"] - t_ref) / 1e6,
                             pk[j]["envelope"], (pk[j]["window_start_us"] - t_ref) / 1e6, 100, max_dt)
            pairs.append((i, j, m[0]))
    bounds = (xy[:, 0].min() - 200, xy[:, 1].min() - 200, xy[:, 0].max() + 200, xy[:, 1].max() + 200)
    return xy, solve_position(xy, pairs, 343.0, bounds)


def test_monte_carlo_inside_triangle():
    """50 losowych cięć wewnątrz trójkąta węzłów: mediana błędu poniżej 5 m."""
    rng = np.random.default_rng(1)
    frame = LocalFrame(np.mean([v[0] for v in NODES.values()]), np.mean([v[1] for v in NODES.values()]))
    xy = np.array([frame.to_xy(*v) for v in NODES.values()])
    errors = []
    for _ in range(50):
        src = rng.dirichlet([1, 1, 1]) @ xy
        _, sol = _run(src, rng)
        errors.append(np.hypot(sol.x - src[0], sol.y - src[1]))
    assert np.median(errors) < 5
