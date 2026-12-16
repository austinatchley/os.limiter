"""Agentic test layer 1: invariants every component combination must satisfy.
Fast enough to run on every change:  python -m pytest tests -q"""
import itertools
import os
import sys

import numpy as np
import pytest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from oslimiter import corpus as C  # noqa: E402
from oslimiter.analysis import true_peak_db, true_peak_ref_db  # noqa: E402
from oslimiter import components  # noqa: E402,F401  (populates REGISTRY)
from oslimiter.core import REGISTRY, Chain  # noqa: E402

FS = C.FS
CEIL = -0.6
TOL = 0.01


def _sig(kind, n=FS, seed=0):
    x = _raw(kind, n, seed)
    f = int(0.005 * FS)                    # 5 ms fades: a step at the file edge rings in any meter
    r = np.sin(np.linspace(0, np.pi / 2, f)) ** 2
    x[:f] *= r[:, None]
    x[-f:] *= r[::-1, None]
    return x


def _raw(kind, n=FS, seed=0):
    rng = np.random.default_rng(seed)
    t = np.arange(n) / FS
    if kind == "silence":
        return np.zeros((n, 2))
    if kind == "dc":
        return np.full((n, 2), 1.5)
    if kind == "impulses":
        x = np.zeros((n, 2)); x[::4800] = 3.0; return x
    if kind == "square":
        return np.stack([np.sign(np.sin(2 * np.pi * 997 * t))] * 2, 1) * 2.0
    if kind == "nyquist":
        return np.stack([np.cos(np.pi * np.arange(n) + 0.3)] * 2, 1) * 1.5
    if kind == "noise_hot":
        return rng.standard_normal((n, 2)) * 1.0
    if kind == "hard_pan":
        x = np.zeros((n, 2)); x[:, 0] = 1.8 * np.sin(2 * np.pi * 60 * t); return x
    if kind == "antiphase":
        s = 1.6 * np.sin(2 * np.pi * 220 * t); return np.stack([s, -s], 1)
    raise ValueError(kind)


EDGE = ["silence", "dc", "impulses", "square", "nyquist", "noise_hot", "hard_pan", "antiphase"]
STAGE1 = [dict(zip(["detector", "smoother", "release"], c)) for c in itertools.product(
    REGISTRY["detector"], ["cascade", "slew_jerk", "smoothstep", "none"], ["one_pole", "dual", "crest"])]


def _cfg(d):
    return {k: {"type": v} for k, v in d.items()}


@pytest.mark.parametrize("kind", EDGE)
def test_ceiling_edge_signals(kind):
    """Strict TP stage holds the ceiling on pathological inputs (4x meter and 16x reference)."""
    x = _sig(kind)
    y = Chain({}).process(x, FS)
    assert np.all(np.isfinite(y))
    if kind != "silence":
        assert true_peak_db(y) <= CEIL + TOL
        assert true_peak_ref_db(y) <= CEIL + 0.05, "continuous-time reference"


@pytest.mark.parametrize("kind", EDGE)
def test_softclip_holds_ceiling(kind):
    """Issue #25: filtering the clipped signal back to 1x must not push it over the ceiling."""
    y = Chain({"tp": {"type": "softclip_os"}}).process(_sig(kind), FS)
    assert np.all(np.isfinite(y))
    if kind != "silence":
        assert true_peak_db(y) <= CEIL + TOL
        assert true_peak_ref_db(y) <= CEIL + 0.05, "continuous-time reference"


def test_softclip_gr_readout_is_real_reduction():
    """Nothing clipped reads 0 dB (it used to read several dB near zero crossings), and a steady
    over reads what the stage takes off its peak."""
    t = np.arange(FS) / FS
    bypass = {"input_gain_db": 0.0, "headroom_db": -60.0, "tp": {"type": "softclip_os"}}   # stage 1 idle
    for hz, lvl, want in ((5000.3, 0.5, 0.0), (200.0, 10 ** (5.4 / 20), 6.0)):
        tone = np.stack([np.sin(2 * np.pi * hz * t), np.sin(2 * np.pi * 1.4 * hz * t)], 1) * lvl
        ctx = Chain(bypass).process(tone, FS, return_ctx=True)[1]
        assert ctx.sig["gr"].max() < 1e-9
        assert abs(ctx.sig["tp_gr"][2000:-2000].max() - want) < 0.5


def test_tp_interpolator_is_flat():
    """Passband ripple is detector error: it must be far smaller than the TP stage's 0.05 dB guard."""
    from scipy import signal
    from oslimiter.tpfir import OS, tp_fir
    f = np.linspace(20, 20000, 2000)
    H = np.abs(signal.freqz(tp_fir(), worN=2 * np.pi * f / (48000 * OS))[1]) / OS
    assert np.max(np.abs(20 * np.log10(H))) < 0.01


@pytest.mark.parametrize("combo", STAGE1, ids=lambda d: "-".join(d.values()))
def test_ceiling_all_stage1_variants(combo):
    """Whatever stage 1 does, the TP stage guarantees the ceiling."""
    items = C.normalise({k: v for k, v in C.synth_items(dur=2).items() if k in ("mix_edm", "src_kick")}, CEIL, 6.0)
    for x, _ in items.values():
        y = Chain(_cfg(combo)).process(x, FS)
        assert true_peak_db(y) <= CEIL + TOL


@pytest.mark.parametrize("character", [0.0, 0.25, 0.5, 0.75, 1.0])
def test_character_monotone_sub_distortion(character):
    """More Character must never make 41 Hz third harmonic worse (macro sanity)."""
    t = np.arange(2 * FS) / FS
    x = np.stack([1.4 * np.sin(2 * np.pi * 41 * t)] * 2, 1)
    def h3(c):
        y = Chain({"character": c}).process(x, FS)[FS // 2:, 0]
        S = np.abs(np.fft.rfft(y * np.blackman(len(y))))
        f = np.fft.rfftfreq(len(y), 1 / FS)
        pk = lambda q: S[np.abs(f - q) < 2].max()  # noqa: E731
        return 20 * np.log10(pk(123) / pk(41))
    if character > 0:
        assert h3(character) <= h3(character - 0.25) + 0.5


def test_character_trades_loudness_for_hold():
    """With the plugin's detector and release: turning left gives more loudness for the same Input with
    less stage-1 reduction, and turning right does not hold the mix down much longer than 50 %."""
    from oslimiter.analysis import lufs_i
    x = C.normalise(C.synth_items(dur=4.0), CEIL, 0.0)["mix_edm"][0] * 10 ** (9 / 20)
    cfg = {"detector": {"type": "bass_aware"}, "release": {"type": "one_pole"}, "smoother": {"type": "cascade", "order": 3}}
    loud, gr = [], []
    for c in (0.0, 0.25, 0.5, 0.75, 1.0):
        y, ctx = Chain({**cfg, "character": c}).process(x, FS, return_ctx=True)
        loud.append(lufs_i(y, FS)); gr.append(ctx.sig["gr"].mean())
    assert all(np.diff(loud) < 0) and all(np.diff(gr) > 0)
    assert loud[0] - loud[2] > 0.3
    assert gr[4] < 1.5 * gr[2]


def test_below_threshold_is_transparent():
    """Signals that never reach threshold pass bit-transparently (apart from latency alignment)."""
    rng = np.random.default_rng(1)
    x = rng.standard_normal((FS, 2)) * 0.05
    y = Chain({}).process(x, FS)
    assert np.max(np.abs(y - x)) < 1e-12


def test_gain_reduction_bounded_and_finite():
    items = C.normalise(C.synth_items(dur=2), CEIL, 3.0)
    for name, (x, _) in items.items():
        _, ctx = Chain({}).process(x, FS, return_ctx=True)
        gr = ctx.sig["gr"]
        assert np.all(np.isfinite(gr)) and gr.min() >= 0 and gr.max() < 12, name


def test_link_full_means_identical_gain():
    x = _sig("hard_pan")
    _, ctx = Chain({"linker": {"type": "fixed", "amount": 1.0}}).process(x, FS, return_ctx=True)
    assert np.allclose(ctx.sig["gr"][0], ctx.sig["gr"][1])


def test_mono_input_mono_output():
    x = np.sin(2 * np.pi * 80 * np.arange(FS) / FS) * 2.0
    y = Chain({}).process(x, FS)
    assert np.allclose(y[:, 0], y[:, 1])


@pytest.mark.parametrize("fs", [44100, 88200, 96000, 192000])
def test_sample_rate_ceiling(fs):
    """Ceiling holds at other rates. NOTE: TP FIR is designed for 48k; at 44.1k its passband edge
    scales to 19.75 kHz - covered by the HF guard."""
    t = np.arange(fs) / fs
    rng = np.random.default_rng(2)
    x = np.stack([np.sin(2 * np.pi * 50 * t)] * 2, 1) + 0.6 * rng.standard_normal((fs, 2))
    y = Chain({}).process(x * 1.5, fs)
    assert true_peak_db(y) <= CEIL + TOL


def test_bass_aware_threshold():
    """Sustained sub uses the chain threshold (clean); bass-free material gets it raised by raise_db."""
    fs = 48000
    t = np.arange(2 * fs) / fs
    for f0, want in ((41.0, 1.0), (1000.0, 0.0)):
        x = np.stack([1.2 * np.sin(2 * np.pi * f0 * t)] * 2, axis=1)
        _, ctx = Chain({"detector": {"type": "bass_aware"}}).process(x, fs, return_ctx=True)
        assert abs(ctx.sig["bass"][fs:].mean() - want) < 0.02
        _, ref = Chain({"detector": {"type": "peak"}, "headroom_db": 0.3 - 1.3 * (1 - want)}).process(x, fs, return_ctx=True)
        assert np.allclose(ctx.sig["det"][:, fs:], ref.sig["det"][:, fs:], atol=0.05)


@pytest.mark.parametrize("pad", [10, 137, 500])
def test_lf_tracker_sign_start_ignores_leading_silence(pad):
    """Issue #2: with window.sign_start the half-period tracker measures crossing to crossing, so
    leading digital silence (a transport start, an upstream lookahead delay) does not change it."""
    from scipy import signal
    from oslimiter import kernels as K
    fs = 48000
    t = np.arange(int(0.6 * fs)) / fs
    mono = 0.5 * np.sin(2 * np.pi * 41 * t + 0.3)
    sos = signal.butter(4, 150, "low", fs=fs, output="sos")
    runs = []
    for p in (0, pad):
        m = np.concatenate([np.zeros(p), mono])
        runs.append(K.lf_halfperiod(signal.sosfilt(sos, m), m, fs, 1.15, 5.0, 20.0, 0.05, True)[p:])
    np.testing.assert_array_equal(runs[0], runs[1])


def test_non_finite_input_is_silence_not_poison():
    """#12: a NaN/inf burst from upstream is treated as silence; output stays finite and the
    limiter keeps working afterwards (the C++ engine does the same, see cpp/tests/test_core.cpp)."""
    fs = 48000
    t = np.arange(fs) / fs
    x = np.stack([1.8 * np.sin(2 * np.pi * 55 * t)] * 2, axis=1)
    x[1000:1064] = np.nan
    x[2000:2010, 0] = np.inf
    x[3000:3010, 1] = -np.inf
    y = Chain({"input_gain_db": 0}).process(x, fs)
    assert np.all(np.isfinite(y))
    assert np.max(np.abs(y[fs // 2:])) > 10 ** (-3 / 20)          # recovered
    assert 20 * np.log10(np.max(np.abs(y))) <= -0.6 + 1e-6
