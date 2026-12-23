"""Test harness: inputs, rendering through the C++ tools, and reference measurements.

The DSP is C++ only (cpp/include/osl). This module drives the built binaries and measures their output
with independent references: a 16x long-Kaiser true-peak meter (scipy) and libebur128 (pyebur128) for
loudness. Nothing here implements the limiter.
"""
import json
import os
import re
import subprocess
import tempfile
from concurrent.futures import ThreadPoolExecutor
from fractions import Fraction

import numpy as np
import pyebur128
import soundfile as sf
from scipy import signal

from binaries import ROOT, engine_tool
from signals import FS, faded, sine_squared_ramp

CORPUS = os.path.join(ROOT, "fixtures", "corpus")

CEILING_DB = -0.6      # the engine's default

# The settings the plugin starts with (PluginProcessor::buildConfig). Settings added after them win.
PLUGIN_DEFAULT = ["detector.type=bass_aware", "linker.type=correlation", "linker.min=0.5", "linker.max=1.0",
                  "window.type=lf_tracked", "release.type=one_pole", "smoother.type=cascade", "smoother.order=3"]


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
    for name, (x, meta) in items.items():
        x = faded(x, sine_squared_ramp(0.01))
        peak = np.abs(x).max()
        out[name] = (x * (target / peak if peak > 0 else 1.0), meta)
    return out


def resampled(x, fs):
    """A 48 kHz signal at another rate."""
    ratio = Fraction(fs, FS)
    return x if ratio == 1 else signal.resample_poly(x, ratio.numerator, ratio.denominator, axis=0)


# ---- files and programs ---------------------------------------------------------------------------

def write_wav(path, x, fs=FS):
    """32-bit float."""
    sf.write(str(path), np.asarray(x, dtype=np.float32), fs, subtype="FLOAT")


def read_audio(path):
    return sf.read(str(path), always_2d=True)[0]


def run(*command):
    """Runs a program from the repo root; raises if it fails."""
    return subprocess.run([str(c) for c in command], cwd=ROOT, check=True, capture_output=True, text=True)


def in_parallel(function, jobs):
    """[function(job) for job in jobs], in threads: the work is in other processes and in numpy.
    The workers of pytest-xdist share the CPUs."""
    workers = int(os.environ.get("PYTEST_XDIST_WORKER_COUNT", 1))
    with ThreadPoolExecutor(max(1, (os.cpu_count() or 2) // workers)) as pool:
        return list(pool.map(function, jobs))


# ---- rendering ----------------------------------------------------------------------------------

def _render(x, sets, fs, block):
    with tempfile.TemporaryDirectory() as folder:
        source, output = os.path.join(folder, "in.wav"), os.path.join(folder, "out.wav")
        write_wav(source, x, fs)
        log = run(engine_tool("osl_render"), source, output, "--block", block, *sets).stderr
        return read_audio(output), log


def render(x, sets=(), fs=FS, block=512):
    """`x` ([n] or [n, 2]) through the C++ engine, lined up with the input: [n, 2].
    `sets` are key=value settings on top of the engine's defaults."""
    return _render(x, sets, fs, block)[0]


def realtime_factor(x, sets=(), fs=FS):
    return float(re.search(r"realtime x(\d+)", _render(x, sets, fs, 512)[1]).group(1))


def render_with_traces(x, sets=(), fs=FS):
    """(output [n, 2], stage-1 gain reduction [n, 2], TP-stage gain reduction [n]); reductions in dB, >= 0."""
    with tempfile.TemporaryDirectory() as folder:
        source, output, traces = (os.path.join(folder, f) for f in ("in.wav", "out.wav", "gr.wav"))
        write_wav(source, x, fs)
        settings = [argument for setting in sets for argument in ("--set", setting)]
        run(engine_tool("osl_process"), source, output, "--bits", 32, "--gr", traces, *settings)
        reduction = -read_audio(traces)
        return read_audio(output), reduction[:, :2], reduction[:, 2]


# ---- measurements -------------------------------------------------------------------------------

def true_peak_ref_db(x):
    """High-precision continuous-time TP reference (16x, long Kaiser FIR) of [n] or [n, 2]. Stricter than any
    4x BS.1770 meter, which can under-read near-Nyquist content by up to ~0.6 dB."""
    channels = x.T if x.ndim == 2 else [x]
    return float(db(max(_peak_16x(channel) for channel in channels)))


def _peak_16x(x, factor=16, reach=32, chunk=8192):
    """Largest |sample| of `x` upsampled by `factor`, with an FIR that spans `reach` samples to each side.

    The same sums as scipy.signal.upfirdn, as matrix products because this meter is most of the suite's work:
    row n of `windows` is the input around sample n, and column p of `taps` gives the point p/factor after it."""
    fir = signal.firwin(2 * reach * factor + 1, 1 / factor, window=("kaiser", 12)) * factor
    taps = np.append(fir, np.zeros(factor - 1)).reshape(-1, factor)[::-1]
    windows = np.lib.stride_tricks.sliding_window_view(np.pad(x, reach), 2 * reach + 1)
    return max(np.abs(windows[start:start + chunk] @ taps).max() for start in range(0, len(x), chunk))


class MeterReading:
    """What the plugin's C++ meters show at the end of a file, and with trace=True every 10 ms."""

    def __init__(self, x, fs=FS, trace=False):
        with tempfile.TemporaryDirectory() as folder:
            path = os.path.join(folder, "x.wav")
            write_wav(path, x, fs)
            lines = run(engine_tool("osl_meter"), path, *(["--trace"] if trace else [])).stdout.splitlines()
        self.momentary, self.short_term, self.integrated, self.true_peak = map(float, lines[-1].split())
        if trace:
            steps = np.array([[float(v) for v in line.split()] for line in lines[:-1]])
            self.time, self.momentary_trace, self.short_term_trace = steps.T


def true_peak_4x_db(x, fs=FS):
    """The plugin's 4x true-peak meter (the same interpolator as the TP stage)."""
    return MeterReading(x, fs).true_peak


def libebur128_loudness(x, fs=FS):
    """(integrated, momentary, short-term) LUFS of [n, 2] from libebur128, an independent implementation."""
    mode = pyebur128.MeasurementMode
    state = pyebur128.R128State(2, fs, mode.MODE_I | mode.MODE_M | mode.MODE_S)
    state.add_frames(np.ascontiguousarray(x, dtype=np.float64).ravel(), len(x))
    return (pyebur128.get_loudness_global(state), pyebur128.get_loudness_momentary(state),
            pyebur128.get_loudness_shortterm(state))


def lufs_i(x, fs=FS):
    return libebur128_loudness(x, fs)[0]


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
