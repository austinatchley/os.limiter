"""Test corpus: synthetic isolated sources, synthetic mixes, probe tones, and real audio files.

Every item is peak-normalised so that its sample peak sits `over_db` above the ceiling
(default +2 dB -> ~1.5-2 dB of limiting, the target use case). Real files are treated the same
way, which mimics an engineer driving the limiter to a fixed peak GR.
"""
import glob
import os

import numpy as np
import soundfile as sf
from scipy import signal

FS = 48000


def _rng(seed):
    return np.random.default_rng(seed)


def _t(sec, fs=FS):
    return np.arange(int(sec * fs)) / fs


def _kick(fs, n_len=0.35):
    tt = _t(n_len, fs)
    f = 48 + 110 * np.exp(-tt / 0.035)
    ph = 2 * np.pi * np.cumsum(f) / fs
    click = np.exp(-tt / 0.0015) * 0.5
    return (np.sin(ph) * np.exp(-tt / 0.16) + click * np.sin(2 * np.pi * 3000 * tt))


def _place(dur, fs, hits, src, gain=1.0, pan=0.0):
    out = np.zeros((int(dur * fs), 2))
    gl, gr = np.cos((pan + 1) * np.pi / 4) * np.sqrt(2), np.sin((pan + 1) * np.pi / 4) * np.sqrt(2)
    for h in hits:
        i = int(h * fs)
        s = src() if callable(src) else src
        n = min(len(s), len(out) - i)
        if n <= 0:
            continue
        s = s[:n]
        if s.ndim == 1:
            out[i:i + n, 0] += gain * gl * s
            out[i:i + n, 1] += gain * gr * s
        else:
            out[i:i + n] += gain * s
    return out


def _snare(fs, rng):
    tt = _t(0.2, fs)
    n = rng.standard_normal((len(tt), 2)) * np.exp(-tt / 0.05)[:, None]
    n = signal.sosfilt(signal.butter(2, [800, 9000], "band", fs=fs, output="sos"), n, axis=0)
    body = (np.sin(2 * np.pi * 190 * tt) * np.exp(-tt / 0.04))[:, None]
    return 1.6 * n + 0.6 * body


def _hat(fs, rng):
    tt = _t(0.06, fs)
    n = rng.standard_normal((len(tt), 2)) * np.exp(-tt / 0.012)[:, None]
    return signal.sosfilt(signal.butter(4, 7000, "high", fs=fs, output="sos"), n, axis=0)


def _bass(dur, fs, notes=(41.2, 41.2, 55.0, 49.0), bpm=124):
    t = _t(dur, fs)
    beat = 60 / bpm
    f = np.array([notes[int(x // (2 * beat)) % len(notes)] for x in t])
    ph = 2 * np.pi * np.cumsum(f) / fs
    saw = 2 * ((ph / (2 * np.pi)) % 1) - 1
    saw = signal.sosfilt(signal.butter(4, 300, "low", fs=fs, output="sos"), saw)
    sub = np.sin(ph)
    # gate per eighth-note, sidechain-free
    env = 0.6 + 0.4 * np.cos(2 * np.pi * t / (beat / 2)) ** 2
    return (0.7 * sub + 0.5 * saw) * env


def _vocal(dur, fs, rng):
    t = _t(dur, fs)
    f0 = 220 * (1 + 0.012 * np.sin(2 * np.pi * 5.5 * t)) * np.where((t % 2) < 1, 1.0, 1.122)
    ph = 2 * np.pi * np.cumsum(f0) / fs
    src = sum(np.sin(k * ph) / k for k in range(1, 30))
    out = np.zeros_like(src)
    for fc, bw, g in [(700, 110, 1.0), (1220, 120, 0.5), (2600, 160, 0.25)]:
        b, a = signal.iirpeak(fc, fc / bw, fs=fs)
        out += g * signal.lfilter(b, a, src)
    phr = np.clip(np.sin(np.pi * (t % 1.0)) * 1.4, 0, 1) ** 0.5
    s = signal.sosfilt(signal.butter(2, 6000, "high", fs=fs, output="sos"),
                       rng.standard_normal(len(t))) * 0.04 * ((t % 1.0) < 0.05)
    return out * phr + s


def _pad_wide(dur, fs, rng):
    t = _t(dur, fs)
    out = np.zeros((len(t), 2))
    for ch, det in ((0, -0.13), (1, 0.17)):
        for f in (110, 164.8, 220, 277.2):
            ff = f * (1 + det / 100 * (1 + ch))
            ph = 2 * np.pi * ff * t + rng.uniform(0, 2 * np.pi)
            out[:, ch] += (2 * ((ph / (2 * np.pi)) % 1) - 1)
    out = signal.sosfilt(signal.butter(2, 2500, "low", fs=fs, output="sos"), out, axis=0)
    return out * (0.5 + 0.5 * np.sin(2 * np.pi * 0.25 * t))[:, None] ** 2


def _piano(dur, fs, rng):
    out = np.zeros(int(dur * fs))
    for k, st in enumerate(np.arange(0, dur - 1, 0.375)):
        f = 220 * 2 ** (rng.integers(-12, 13) / 12)
        tt = _t(1.2, fs)
        note = sum(np.sin(2 * np.pi * f * h * tt * (1 + 0.0004 * h * h)) / h ** 1.3
                   for h in range(1, 12)) * np.exp(-tt / 0.35) * (1 - np.exp(-tt / 0.002))
        i = int(st * fs)
        n = min(len(note), len(out) - i)
        out[i:i + n] += note[:n] * (0.6 + 0.4 * rng.random())
    return out


def synth_items(dur=8.0, fs=FS, seed=7):
    """Return {name: (x (n,2), meta)}."""
    rng = _rng(seed)
    beat = 60 / 124
    grid = np.arange(0, dur, beat)
    items = {}
    kick = _place(dur, fs, grid, _kick(fs))
    snare = _place(dur, fs, grid[1::2], lambda: _snare(fs, rng))
    hats = _place(dur, fs, np.arange(beat / 2, dur, beat / 2) + 0.003, lambda: _hat(fs, rng))
    bass = _bass(dur, fs)
    vocal = _vocal(dur, fs, rng)
    pad = _pad_wide(dur, fs, rng)
    piano = _piano(dur, fs, rng)
    st = lambda m, pan=0.0: m[:, None] * np.array([[np.cos((pan + 1) * np.pi / 4), np.sin((pan + 1) * np.pi / 4)]]) * np.sqrt(2)  # noqa

    # isolated sources
    items["src_kick"] = (kick, {"kind": "isolated", "onsets": (grid * fs).astype(int)})
    items["src_bass"] = (st(bass), {"kind": "isolated"})
    items["src_snare"] = (snare, {"kind": "isolated", "onsets": (grid[1::2] * fs).astype(int)})
    items["src_hats"] = (hats, {"kind": "isolated"})
    items["src_vocal"] = (st(vocal), {"kind": "isolated"})
    items["src_pad_wide"] = (pad, {"kind": "isolated"})
    items["src_piano"] = (st(piano, 0.2), {"kind": "isolated"})
    # mixes
    edm = 1.0 * kick + 0.55 * st(bass) + 0.35 * snare + 0.12 * hats + 0.25 * st(vocal) + 0.15 * pad
    items["mix_edm"] = (edm, {"kind": "mix", "onsets": (grid * fs).astype(int)})
    ac = 0.5 * st(piano, -0.3) + 0.5 * st(vocal, 0.05) + 0.25 * snare + 0.2 * st(bass) + 0.1 * pad
    items["mix_acoustic"] = (ac, {"kind": "mix"})
    # probes
    t = _t(dur, fs)
    sub = np.sin(2 * np.pi * 41 * t) + 0.03 * np.sin(2 * np.pi * 1000 * t)
    items["probe_sub41"] = (st(sub), {"kind": "probe", "onsets": np.array([], int),
                                       "probes": {"sub_h3": (123, 41), "sub_imd": (918, 1000)}})
    smpte = 0.8 * np.sin(2 * np.pi * 60 * t) + 0.2 * np.sin(2 * np.pi * 7000 * t)
    items["probe_smpte"] = (st(smpte), {"kind": "probe", "onsets": np.array([], int),
                                         "probes": {"smpte_imd": (7120, 7000)}})
    return items


def load_fixtures(directory):
    """Corpus exported by `python -m oslimiter.fixtures corpus` (same names and metadata as synth_items)."""
    import json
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


def load_files(patterns, kind="real"):
    items = {}
    for pat in patterns:
        for path in sorted(glob.glob(os.path.expanduser(pat), recursive=True)):
            if not path.lower().endswith((".wav", ".flac", ".aif", ".aiff")):
                continue
            x, fs = sf.read(path, always_2d=True)
            if x.shape[1] == 1:
                x = np.repeat(x, 2, axis=1)
            if fs != FS:
                from math import gcd
                g = gcd(int(fs), FS)
                x = signal.resample_poly(x, FS // g, int(fs) // g, axis=0)
            name = f"{kind}_" + os.path.splitext(os.path.basename(path))[0][:40].replace(" ", "_")
            items[name] = (x[:, :2], {"kind": kind, "path": path})
    return items


def normalise(items, ceiling_db=-0.6, over_db=2.0):
    target = 10 ** ((ceiling_db + over_db) / 20)
    out = {}
    for k, (x, m) in items.items():
        f = int(0.01 * FS)                       # 10 ms fades: no step at file edges
        ramp = np.sin(np.linspace(0, np.pi / 2, f)) ** 2
        x = x.copy()
        x[:f] *= ramp[:, None]
        x[-f:] *= ramp[::-1, None]
        pk = np.abs(x).max()
        out[k] = (x * (target / pk if pk > 0 else 1.0), m)
    return out
