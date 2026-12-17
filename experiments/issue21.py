"""Experiments for issue #21: ideas taken from other open-source limiters (strategy only, no code).

Importing this module registers the experimental components with the Python reference, so they can
be benchmarked; none of them is in the C++ engine unless it earned its place (see
docs/EXPERIMENTS.md for the numbers).

  python experiments/issue21.py release --character 0,0.5,1   # asc-style adaptive release vs crest
  python experiments/issue21.py lf --character 0,0.5,1        # x42-style two-path LF envelope
  python experiments/issue21.py custom --var 'label={"release": {"type": "one_pole", "release_ms": 70}}'
  python experiments/rates_grid.py     # C++ engine per sample rate: 16x TP, sample peak (backstop), CPU
  python experiments/tp_rates.py       # TP detector oversampling chosen by sample rate (Python)

Every run is at equal output loudness (bench --iso semantics: drive is the extra input gain the
variant needs to match the default's LUFS), on the synthetic corpus in fixtures/corpus.
"""
import argparse
import json
import os
import sys

import numpy as np
from scipy import signal

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)

from oslimiter import bench as B                                   # noqa: E402
from oslimiter import corpus as C                                  # noqa: E402
from oslimiter import kernels as K                                 # noqa: E402
from oslimiter.components import OnePoleRelease, _db_over, LFTrackedWindow  # noqa: E402
from oslimiter.core import DEFAULT_CONFIG, Component, ms_coef, merge_config, register  # noqa: E402
from numba import njit  # noqa: E402

DEFAULT = merge_config(DEFAULT_CONFIG, json.load(open(os.path.join(ROOT, "presets", "recommended.json"))))


# ------------------------------------------------------------------------- adaptive release (asc)
def release_asc(h, a_rel, a_avg, frac, floor):
    """One-pole release in dB of gain reduction, with FFmpeg-alimiter-`asc`-style slowing.

    FFmpeg's idea: keep the mean of the recent over-limit peaks; while the gain is recovering
    towards the gain those peaks need, recover in proportion to the remaining distance (never
    slower than `floor` x the normal rate), then release normally. Here, in dB of GR: the target
    T is `frac` x the running mean of the required GR over the samples that needed any."""
    n = h.shape[0]
    out = np.empty(n)
    e = 0.0
    s_req = 0.0
    s_cnt = 0.0
    for i in range(n):
        x = h[i]
        if x > 0.0:
            s_req = a_avg * s_req + (1 - a_avg) * x
            s_cnt = a_avg * s_cnt + (1 - a_avg)
        if x >= e:
            e = x
        else:
            step = (e - x) * (1 - a_rel)
            T = frac * s_req / s_cnt if s_cnt > 1e-9 else 0.0
            if e > T > x:
                step = min(step, max((e - T) * (1 - a_rel), floor * step))
            e -= step
        out[i] = e
    return out


release_asc_nb = njit(cache=True)(release_asc)


@register("release", "asc")
class AscRelease(OnePoleRelease):
    DOC = ("EXPERIMENT (#21): one_pole release that slows down near the GR the recent peaks needed "
           "(FFmpeg alimiter `asc` strategy).")
    DEFAULTS = {"avg_ms": 100.0, "frac": 1.0, "floor": 0.1}

    def process(self, ctx):
        a = ms_coef(self.p["release_ms"], ctx.fs)
        av = ms_coef(self.p["avg_ms"], ctx.fs)
        ctx.sig["env"] = np.stack([release_asc_nb(np.ascontiguousarray(h), a, av, float(self.p["frac"]),
                                                  float(self.p["floor"])) for h in ctx.sig["hold"]])


# ------------------------------------------------------------------------- two-path LF envelope
@register("window", "two_path")
class TwoPathWindow(Component):
    DOC = ("EXPERIMENT (#21): x42-dpl-style two paths. Main: short fixed hold of the linked "
           "requirement. LF: one-pole low-pass (lf_hz) of each channel, peak, dB over the chain "
           "threshold, linked, longer hold (lf_ms). Hold = max of both (gain = min).")
    DEFAULTS = {"main_ms": 1.2, "lf_hz": 500.0, "lf_ms": 16.0, "lf_raise_db": 0.0}

    def process(self, ctx):
        n = ctx.x.shape[0]
        main = np.stack([K.sliding_max_var(np.ascontiguousarray(ctx.sig["link"][ch]),
                                           np.full(n, max(1, int(round(self.p["main_ms"] * 1e-3 * ctx.fs))),
                                                   dtype=np.int64)) for ch in range(2)])
        w = 1 - np.exp(-2 * np.pi * self.p["lf_hz"] / ctx.fs)
        lp = signal.lfilter([w], [1, -(1 - w)], ctx.x, axis=0)
        req = _db_over(np.abs(lp).max(axis=1), ctx.thr_db + self.p["lf_raise_db"])
        W = np.full(n, max(1, int(round(self.p["lf_ms"] * 1e-3 * ctx.fs))), dtype=np.int64)
        lf = K.sliding_max_var(np.ascontiguousarray(req), W)
        ctx.sig["window_ms"] = np.full(n, self.p["main_ms"])
        ctx.sig["hold_lf"] = lf
        ctx.sig["hold"] = np.maximum(main, lf[None, :])


@register("window", "lf_tracked_plus_lf")
class TrackedPlusLF(LFTrackedWindow):
    DOC = "EXPERIMENT (#21): the default lf_tracked window, plus x42's LF path combined by max."
    DEFAULTS = {**LFTrackedWindow.DEFAULTS, "lf_hz": 500.0, "lf_ms": 16.0, "lf_raise_db": 0.0}

    def process(self, ctx):
        super().process(ctx)
        n = ctx.x.shape[0]
        w = 1 - np.exp(-2 * np.pi * self.p["lf_hz"] / ctx.fs)
        lp = signal.lfilter([w], [1, -(1 - w)], ctx.x, axis=0)
        req = _db_over(np.abs(lp).max(axis=1), ctx.thr_db + self.p["lf_raise_db"])
        W = np.full(n, max(1, int(round(self.p["lf_ms"] * 1e-3 * ctx.fs))), dtype=np.int64)
        lf = K.sliding_max_var(np.ascontiguousarray(req), W)
        ctx.sig["hold"] = np.maximum(ctx.sig["hold"], lf[None, :])


# ------------------------------------------------------------------------- rate-dependent TP oversampling
from oslimiter.components import LookaheadHannTP  # noqa: E402


def rate_fir(fs):
    """libebur128-style choice: 4x below 88.2 kHz (the shipped 48 kHz x 4 FIR), 2x from 88.2 kHz, none
    from 176.4 kHz. Every choice puts the detector on a grid of at least 176.4 kHz. Returns (h, os, delay)."""
    from oslimiter.tpfir import DELAY, OS, tp_fir
    if fs < 88200:
        return tp_fir(), OS, DELAY
    if fs < 176400:
        taps = 16       # 8 per phase: flat to 20 kHz (+-0.001 dB), images from fs - 20 kHz down >= 78 dB
        h = signal.remez(taps, [0, 20000, fs - 20000, fs], [1, 0], fs=2 * fs) * 2
        return h, 2, int(np.ceil((taps - 1) / 4))
    return np.array([1.0]), 1, 0


@register("tp", "lookahead_hann_rate")
class LookaheadHannRateTP(LookaheadHannTP):
    DOC = "EXPERIMENT (#21): lookahead_hann with the TP detector's oversampling chosen by sample rate."

    def gain(self, y, ceiling_db, fs):
        from oslimiter.components import _rbj_hp, hf_corner_hz
        from scipy.ndimage import minimum_filter1d
        h, os_, delay = rate_fir(fs)
        n = len(y)
        c = 10 ** ((ceiling_db - self.p["guard_db"]) / 20)
        yp = np.vstack([y, np.zeros((delay + 2, 2))])
        tpc = K.tp_detect_causal(np.ascontiguousarray(yp[:, 0]), np.ascontiguousarray(yp[:, 1]), h, os_, delay)
        hz = hf_corner_hz(self.p["hf_hz"], fs)
        b1, a1 = _rbj_hp(hz, fs, 0.5411961001461969)
        b2, a2 = _rbj_hp(hz, fs, 1.3065629648763766)
        frac = K.hf_fraction(np.ascontiguousarray(yp[:, 0]), np.ascontiguousarray(yp[:, 1]),
                             np.array([b1, b2]), np.array([a1, a2]), ms_coef(self.p["hf_ms"], fs))
        cg = c * 10 ** (-self.p["hf_guard_db"] * np.minimum(1.0, frac) / 20)
        g_req = np.minimum(1.0, cg[delay:delay + n] / np.maximum(tpc[delay:delay + n], 1e-12))
        La = max(2, int(round(self.p["la_ms"] * 1e-3 * fs)))
        gmin = minimum_filter1d(g_req, La, origin=(La - 1) // 2, mode="nearest")
        w = np.hanning(La + 2)[1:-1]
        w /= w.sum()
        g = signal.lfilter(w, [1.0], np.concatenate([gmin, np.ones(La)]))[La - 1:La - 1 + n]
        return g, La - 1 + delay


# ------------------------------------------------------------------------- runner
COLS = ["drive", "lufs_out", "punch", "gmod_lf", "gmod_hf", "sub_h3", "sub_imd", "smpte_imd",
        "image_wander", "tp16_worst", "rt"]


def bench(variants, character=0.5, only=None, out=None):
    """variants: [(label, override dict)], first must be the default. Returns the leaderboard."""
    class A:
        fixtures = os.path.join(ROOT, "fixtures", "corpus")
        corpus = stems = None
        dur, over = 8.0, 2.0
    A.only = only
    items = B.load_corpus(A)
    cfgs = [(lbl, merge_config(merge_config(DEFAULT, {"character": character}), o)) for lbl, o in variants]
    from oslimiter.analysis import lufs_i
    ref = B.Chain(merge_config(cfgs[0][1], {"character": 0.5}))
    iso = {k: lufs_i(B._process(ref, x), C.FS) for k, (x, m) in items.items()}
    df = B.run(cfgs, items, iso_targets=iso)
    agg = B.leaderboard(df)
    agg = agg.loc[[lbl for lbl, _ in variants]]
    if out:
        os.makedirs(out, exist_ok=True)
        df.to_csv(os.path.join(out, "results.csv"), index=False)
    return df, agg


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("what", choices=["release", "lf", "custom"])
    ap.add_argument("--character", default="0.5")
    ap.add_argument("--only")
    ap.add_argument("--out")
    ap.add_argument("--var", action="append", default=[], help="label=json override (custom)")
    a = ap.parse_args()
    if a.what == "release":
        variants = [("default", {}),
                    ("crest", {"release": {"type": "crest"}}),
                    ("asc", {"release": {"type": "asc"}}),
                    ("asc avg20", {"release": {"type": "asc", "avg_ms": 20.0}}),
                    ("asc frac0.5", {"release": {"type": "asc", "frac": 0.5}}),
                    ("asc avg400", {"release": {"type": "asc", "avg_ms": 400.0}})]
    elif a.what == "lf":
        variants = [("default", {}),
                    ("peak+lf_tracked", {"detector": {"type": "peak"}}),
                    ("peak+two_path", {"detector": {"type": "peak"}, "window": {"type": "two_path"}}),
                    ("bass_aware+two_path", {"window": {"type": "two_path"}}),
                    ("bass_aware+two_path lf32", {"window": {"type": "two_path", "lf_ms": 32.0}}),
                    ("bass_aware+two_path 150Hz", {"window": {"type": "two_path", "lf_hz": 150.0}}),
                    ("bass_aware+tracked+lf", {"window": {"type": "lf_tracked_plus_lf"}}),
                    ("bass_aware+tracked+lf raise1.3", {"window": {"type": "lf_tracked_plus_lf", "lf_raise_db": 1.3}})]
    else:
        variants = [("default", {})] + [(v.split("=", 1)[0], json.loads(v.split("=", 1)[1])) for v in a.var]
    import pandas as pd
    pd.set_option("display.width", 250)
    pd.set_option("display.max_columns", 30)
    for ch in [float(c) for c in a.character.split(",")]:
        df, agg = bench(variants, ch, a.only, a.out)
        print(f"\n### Character {ch}\n")
        print(agg[[c for c in COLS if c in agg]].round(3).add(0.0).to_markdown())


if __name__ == "__main__":
    main()
