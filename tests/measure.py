"""Test harness: inputs, rendering through the C++ tools, and reference measurements.

The DSP is C++ only (cpp/include/osl). This module drives the built binaries and measures their output
with independent references: a 16x long-Kaiser true-peak meter (scipy) and libebur128 (pyebur128) for
loudness. Nothing here implements the limiter.
"""
import json
import os
import subprocess
import tempfile

import numpy as np
import soundfile as sf
from scipy import signal

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FS = 48000
CORPUS = os.path.join(ROOT, "fixtures", "corpus")
BUILD = os.path.join(ROOT, "cpp", "build")
RENDER = os.path.join(BUILD, "osl_render")
PROCESS = os.path.join(BUILD, "osl_process")
METER = os.path.join(BUILD, "osl_meter")


def db(x):
    return 20 * np.log10(np.maximum(np.abs(x), 1e-30))


# ---- inputs -------------------------------------------------------------------------------------

def load_fixtures(directory=CORPUS):
    """The frozen corpus (fixtures/corpus): name -> (x [n, 2], meta)."""
    man = json.load(open(os.path.join(directory, "manifest.json")))
    items = {}
    for name, m in man["items"].items():
        x, fs = sf.read(os.path.join(directory, m["file"]), always_2d=True)
        assert fs == FS, f"{name}: fixture rate {fs} != {FS}"
        meta = {"kind": m["kind"]}
        if "onsets" in m:
            meta["onsets"] = np.array(m["onsets"], dtype=int)
        if "probes" in m:
            meta["probes"] = {k: tuple(v) for k, v in m["probes"].items()}
        items[name] = (x[:, :2], meta)
    return items


def corpus_items(dur=None):
    """Corpus items, optionally cut to their first `dur` seconds."""
    items = load_fixtures()
    if dur is not None:
        items = {k: (x[:int(dur * FS)], m) for k, (x, m) in items.items()}
    return items


def normalise(items, ceiling_db=-0.6, over_db=2.0):
    """10 ms fades at both ends, then sample peak at ceiling + over."""
    target = 10 ** ((ceiling_db + over_db) / 20)
    out = {}
    for k, (x, m) in items.items():
        f = int(0.01 * FS)
        ramp = np.sin(np.linspace(0, np.pi / 2, f)) ** 2
        x = x.copy()
        x[:f] *= ramp[:, None]
        x[-f:] *= ramp[::-1, None]
        pk = np.abs(x).max()
        out[k] = (x * (target / pk if pk > 0 else 1.0), m)
    return out


# ---- rendering ----------------------------------------------------------------------------------

def render(x, sets=(), fs=FS, gr=False):
    """Process `x` ([n] or [n, 2]) with the C++ engine (osl_process, float output, latency-compensated).
    `sets` are key=value overrides as in `--set`. Returns y [n, 2], plus with gr=True the traces
    (gr [n, 2] stage-1 reduction in dB, tp [n] TP-stage reduction in dB, both >= 0)."""
    x = np.asarray(x, dtype=np.float64)
    if x.ndim == 1:
        x = x[:, None]
    with tempfile.TemporaryDirectory() as d:
        i, o, g = (os.path.join(d, f) for f in ("in.wav", "out.wav", "gr.wav"))
        sf.write(i, x.astype(np.float32), fs, subtype="FLOAT")
        cmd = [PROCESS, i, o, "--bits", "32"]
        for s in sets:
            cmd += ["--set", s]
        if gr:
            cmd += ["--gr", g]
        subprocess.run(cmd, check=True, capture_output=True)
        y, _ = sf.read(o, always_2d=True)
        if not gr:
            return y
        t, _ = sf.read(g, always_2d=True)
        return y, -t[:, :2], -t[:, 2]


# ---- measurements -------------------------------------------------------------------------------

def true_peak_ref_db(x, os_=16):
    """High-precision continuous-time TP reference (16x, long Kaiser FIR). Stricter than any
    4x BS.1770 meter, which can under-read near-Nyquist content by up to ~0.6 dB."""
    h = signal.firwin(16 * 64 + 1, 1 / os_, window=("kaiser", 12)) * os_
    d = (len(h) - 1) // 2
    m = 0.0
    for ch in range(x.shape[1] if x.ndim == 2 else 1):
        v = x[:, ch] if x.ndim == 2 else x
        u = signal.upfirdn(h, v, os_)[d:d + os_ * len(v)]
        m = max(m, float(np.max(np.abs(u))))
    return float(db(m))


def osl_meter(x, fs=FS):
    """The plugin's C++ meters: (integrated LUFS, momentary, short-term, 4x true peak dBTP)."""
    with tempfile.TemporaryDirectory() as d:
        p = os.path.join(d, "x.wav")
        sf.write(p, np.asarray(x, dtype=np.float32), fs, subtype="FLOAT")
        m, s, i, tp = (float(v) for v in subprocess.check_output([METER, p]).split())
    return i, m, s, tp


def lufs_i(x, fs=FS):
    """Integrated loudness from libebur128 (pyebur128)."""
    import pyebur128 as E
    x = np.asarray(x, dtype=np.float64)
    if x.ndim == 1:
        x = x[:, None]
    m = E.R128State(x.shape[1], fs, E.MeasurementMode.MODE_I)
    m.add_frames(np.ascontiguousarray(x).ravel(), len(x))
    return E.get_loudness_global(m)


# ---- stored-render fingerprints -------------------------------------------------------------------
# A render is stored as its energy and K projections per channel onto deterministic +-1 sequences.
# For a difference d between a new render and the stored one, E[(r . d)^2] = ||d||^2 over random signs,
# so the mean squared projection difference estimates the null without storing the audio. The signs
# come from an integer hash (splitmix64), not numpy's RNG, so they never change between versions.

K_PROJ = 16


def _signs(n, k):
    i = np.arange(n, dtype=np.uint64)
    with np.errstate(over="ignore"):
        z = (i + np.uint64(1)) * np.uint64(0x9E3779B97F4A7C15) + np.uint64(k + 1) * np.uint64(0xD1B54A32D192ED03)
        z ^= z >> np.uint64(30)
        z *= np.uint64(0xBF58476D1CE4E5B9)
        z ^= z >> np.uint64(27)
        z *= np.uint64(0x94D049BB133111EB)
        z ^= z >> np.uint64(31)
    return 1.0 - 2.0 * (z >> np.uint64(63)).astype(np.float64)


def fingerprint(y):
    y = np.asarray(y, dtype=np.float64)
    if y.ndim == 1:
        y = y[:, None]
    s = np.stack([_signs(len(y), k) for k in range(K_PROJ)])          # [K, n]
    return {"n": int(len(y)), "energy": [float(v) for v in (y ** 2).sum(axis=0)],
            "proj": (s @ y).T.tolist()}                                  # [channels][K]


def null_db(y, fp):
    """Estimated null (dB, difference energy over stored energy) of render `y` against fingerprint `fp`."""
    got = fingerprint(y)
    if got["n"] != fp["n"] or len(got["proj"]) != len(fp["proj"]):
        return float("inf")
    d2 = sum(np.mean((np.array(a) - np.array(b)) ** 2) for a, b in zip(got["proj"], fp["proj"]))
    return float(10 * np.log10(d2 / max(sum(fp["energy"]), 1e-300) + 1e-300))
