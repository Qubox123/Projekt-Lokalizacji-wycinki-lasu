"""Closed-loop host test of the firmware ML audio path on raw ADC recordings.

    python check_ml_pipeline.py nagranie.raw [inne.raw ...]

Recordings come from chainsaw_detector/firmware/recorder (raw 12-bit ADC, 32 kHz,
GPIO0 of the XIAO ESP32-C6). For each file:
  * the C++ firmware code (ml_pipeline_host) runs Decimator -> features -> alarm ->
    envelope ring, while this script runs the int8 model (TFLite) and returns p;
  * the same audio goes through the Python training pipeline (resample_poly +
    features.py + NoiseTracker) as a reference.
It prints p/alarm statistics for both, the largest difference in p, and every LoRa
event with its envelope (first-sample time, where the energy is).

Needs: the chainsaw_detector venv (numpy, scipy, tensorflow) and a C++17 compiler.
"""

import struct
import subprocess
import sys
import tempfile
from math import gcd
from pathlib import Path

import numpy as np
from scipy.signal import resample_poly

HERE = Path(__file__).resolve().parent
FW = HERE.parents[1]                       # communication/firmware
REPO = FW.parents[1]
DET = REPO / "chainsaw_detector"
sys.path[:0] = [str(DET), str(DET / "firmware" / "tools")]
import config as C                         # noqa: E402
import features as F                       # noqa: E402
from raw_to_wav import parse               # noqa: E402

import tensorflow as tf                    # noqa: E402

MODEL = DET / "out_unified_v2" / "chainsaw_int8.tflite"
THRESHOLD = 0.6

# The firmware takes its constants from include/ml/feature_config.h (exported with the
# model). chainsaw_detector/config.py on this branch may be older (LOG_EPS 1e-6 instead
# of the 1e-10 used to train v2), so the reference uses the header values.
_CFG = (FW / "include" / "ml" / "feature_config.h").read_text()


def _cfg(name):
    import re
    return float(re.search(rf"#define {name}\s+([-0-9.e+]+)f?", _CFG).group(1))


C.LOG_EPS = _cfg("CS_LOG_EPS")
C.SUBTRACT_ALPHA = _cfg("CS_SUBTRACT_ALPHA")
C.SUBTRACT_FLOOR = _cfg("CS_SUBTRACT_FLOOR")
C.NOISE_EMA = _cfg("CS_NOISE_EMA")
C.NOISE_UPDATE_BELOW = _cfg("CS_NOISE_UPDATE_BELOW")


class Model:
    def __init__(self):
        self.it = tf.lite.Interpreter(model_path=str(MODEL))
        self.it.allocate_tensors()
        self.inp = self.it.get_input_details()[0]
        self.out = self.it.get_output_details()[0]
        self.in_scale, self.in_zp = self.inp["quantization"]
        self.out_scale, self.out_zp = self.out["quantization"]

    def int8(self, q):
        self.it.set_tensor(self.inp["index"], q.reshape(1, C.N_FRAMES, C.N_MELS, 1))
        self.it.invoke()
        y = self.it.get_tensor(self.out["index"])[0, 0]
        return (float(y) - self.out_zp) * self.out_scale

    def float_feats(self, x):
        q = np.clip(np.round(x / self.in_scale + self.in_zp), -128, 127).astype(np.int8)
        return self.int8(q)


def build_host():
    exe = Path(tempfile.gettempdir()) / "ml_pipeline_host"
    subprocess.run(["c++", "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror",
                    f"-I{FW / 'include'}", str(HERE / "ml_pipeline_host.cpp"), "-o", str(exe)],
                   check=True)
    return exe


def raw_samples(path):
    pk = parse(Path(path).read_bytes())
    seqs = np.array([p[0] for p in pk])
    gaps = (np.diff(seqs) % 65536) - 1
    br = np.where(gaps != 0)[0]
    early = br[br < len(pk) // 10]
    start = early[-1] + 1 if len(early) else 0
    return np.concatenate([p[3] for p in pk[start:]]).astype(np.uint16)


def run_firmware(exe, raw, model):
    with tempfile.NamedTemporaryFile(suffix=".u16", delete=False) as f:
        raw.tofile(f)
        name = f.name
    proc = subprocess.Popen([str(exe), name], stdin=subprocess.PIPE,
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    n = C.N_FRAMES * C.N_MELS
    ps = []
    while True:
        buf = proc.stdout.read(n)
        if len(buf) < n:
            break
        p = model.int8(np.frombuffer(buf, np.int8))
        ps.append(p)
        proc.stdin.write(struct.pack("<f", p))
        proc.stdin.flush()
    proc.stdin.close()
    log = proc.stderr.read().decode()
    proc.wait()
    Path(name).unlink()
    if proc.returncode:
        raise RuntimeError(f"ml_pipeline_host exit {proc.returncode}")
    return np.array(ps), log


def run_reference(raw, model):
    """Python training pipeline: (raw-mean)/2048 -> resample_poly -> features.py."""
    x = (raw.astype(np.float32) - raw.mean()) / 2048.0
    g = gcd(16000, 32000)
    x = resample_poly(x, 16000 // g, 32000 // g).astype(np.float32)
    # the on-device FIR is causal: 41 taps = 20 samples @ 32 kHz = 10 @ 16 kHz of delay
    x = np.concatenate([np.zeros(10, np.float32), x])
    x = F.highpass(x)
    tracker, ps = F.NoiseTracker(ema=C.NOISE_EMA), []
    for s in range(0, len(x) - C.WINDOW_SAMPLES + 1, C.WINDOW_SAMPLES // 2):
        mel = F.mel_power(x[s:s + C.WINDOW_SAMPLES])
        if tracker.profile is None:
            tracker.update(mel, 0.0)
        p = model.float_feats(F.log_mel(mel, tracker.profile))
        tracker.update(mel, p)
        ps.append(p)
    return np.array(ps)


def alarm_rate(ps):
    hits = ps >= THRESHOLD
    return np.mean([hits[max(0, i - 2):i + 1].sum() >= 2 for i in range(len(ps))])


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    exe = build_host()
    model = Model()
    ok = True
    for path in sys.argv[1:]:
        raw = raw_samples(path)
        fw, log = run_firmware(exe, raw, model)
        ref = run_reference(raw, model)
        n = min(len(fw), len(ref))
        # the reference starts the high-pass on a DC-free signal; skip the first windows
        d = np.abs(fw[2:n] - ref[2:n]).max() if n > 2 else float("nan")
        print(f"{Path(path).name}: {len(raw) / 32000:.0f} s, {len(fw)} okien")
        print(f"  firmware  p med {np.median(fw):.2f} max {fw.max():.2f} alarm {alarm_rate(fw):4.0%}")
        print(f"  python    p med {np.median(ref):.2f} max {ref.max():.2f} alarm {alarm_rate(ref):4.0%}")
        print(f"  max |dp| (od 3. okna) {d:.3f}")
        events = [l for l in log.splitlines() if l.startswith("EVENT")]
        envs = [l for l in log.splitlines() if l.startswith("ENVELOPE")]
        for ev, env in zip(events, envs):
            head, vals = env.split(" values=")
            v = np.array([int(t) for t in vals.split(",")])
            first_us = int(head.split("first_us=")[1])
            print(f"  {ev}")
            print(f"    envelope first_us={first_us} (= {first_us / 1e6:.2f} s), "
                  f"200 próbek, mediana {np.median(v):.0f}, max {v.max()} w {first_us / 1e6 + v.argmax() / 100:.2f} s")
        if len(events) != len(envs):
            print(f"  BŁĄD: {len(events)} zdarzeń, {len(envs)} obwiedni")
            ok = False
        # int8 rounding of features and float32 vs float64 leave small per-window
        # differences; what matters is that the detector decisions agree
        if not (d < 0.1 and abs(alarm_rate(fw) - alarm_rate(ref)) <= 0.02):
            print("  BŁĄD: firmware odbiega od referencji Pythona")
            ok = False
    print("PASS" if ok else "FAIL")
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
