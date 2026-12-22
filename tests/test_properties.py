"""Invariants every component combination must satisfy, checked on the C++ engine (osl_process).
Run: python -m pytest tests/test_properties.py -q   (needs cpp/build: cmake --build cpp/build)"""
import itertools
import os
import sys

import numpy as np
import pytest

import measure as M
from measure import FS, render, true_peak_ref_db

pytestmark = pytest.mark.skipif(not (os.path.exists(M.PROCESS) and os.path.exists(M.METER)),
                                reason="build cpp/build first")
CEIL = -0.6
TOL = 0.01


def tp4(y, fs=FS):
    """The plugin's 4x true-peak meter (the same interpolator as the TP stage)."""
    return M.osl_meter(y, fs)[3]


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
DETECTORS = ["peak", "true_peak", "slope_predict", "bass_aware"]
STAGE1 = [dict(zip(["detector", "smoother", "release"], c)) for c in itertools.product(
    DETECTORS, ["cascade", "slew_jerk", "smoothstep", "none"], ["one_pole", "dual", "crest"])]


def _sets(d):
    return [f"{k}.type={v}" for k, v in d.items()]


@pytest.mark.parametrize("kind", EDGE)
def test_ceiling_edge_signals(kind):
    """Strict TP stage holds the ceiling on pathological inputs (4x meter and 16x reference)."""
    y = render(_sig(kind))
    assert np.all(np.isfinite(y))
    if kind != "silence":
        assert tp4(y) <= CEIL + TOL
        assert true_peak_ref_db(y) <= CEIL + 0.05, "continuous-time reference"


@pytest.mark.parametrize("kind", EDGE)
def test_softclip_holds_ceiling(kind):
    """Issue #25: filtering the clipped signal back to 1x must not push it over the ceiling."""
    y = render(_sig(kind), ["tp.type=softclip_os"])
    assert np.all(np.isfinite(y))
    if kind != "silence":
        assert tp4(y) <= CEIL + TOL
        assert true_peak_ref_db(y) <= CEIL + 0.05, "continuous-time reference"


def test_softclip_gr_readout_is_real_reduction():
    """Nothing clipped reads 0 dB (it used to read several dB near zero crossings), and a steady
    over reads what the stage takes off its peak."""
    t = np.arange(FS) / FS
    bypass = ["input_gain_db=0", "headroom_db=-60", "tp.type=softclip_os"]   # stage 1 idle
    for hz, lvl, want in ((5000.3, 0.5, 0.0), (200.0, 10 ** (5.4 / 20), 6.0)):
        tone = np.stack([np.sin(2 * np.pi * hz * t), np.sin(2 * np.pi * 1.4 * hz * t)], 1) * lvl
        _, gr, tp = render(tone, bypass, gr=True)
        assert gr.max() < 1e-9
        assert abs(tp[2000:-2000].max() - want) < 0.5


def test_tp_interpolator_is_flat():
    """Passband ripple is detector error: it must be far smaller than the TP stage's 0.05 dB guard."""
    from scipy import signal
    sys.path.insert(0, os.path.join(M.ROOT, "tools"))
    from tpfir import OS, tp_fir
    f = np.linspace(20, 20000, 2000)
    H = np.abs(signal.freqz(tp_fir(), worN=2 * np.pi * f / (48000 * OS))[1]) / OS
    assert np.max(np.abs(20 * np.log10(H))) < 0.01


def _header_arrays():
    import re
    text = open(os.path.join(M.ROOT, "cpp", "include", "osl", "TpFir.h")).read()
    return {m.group(1): np.array([float(v) for v in m.group(2).replace("\n", "").split(",")])
            for m in re.finditer(r"constexpr double (\w+)\[\d+\] = \{(.*?)\};", text, re.S)}


# The design solves a linear system, so its last digits depend on the maths library (1.8e-15 seen on macOS).
# This is still about 240 dB below the filter's peak.
FIR_TOL = 1e-12


def test_tp_fir_header_is_generated_from_design():
    """cpp/include/osl/TpFir.h is what tools/tpfir.py designs (regenerate: python tools/tpfir.py)."""
    sys.path.insert(0, os.path.join(M.ROOT, "tools"))
    from tpfir import RATE_DESIGNS, meter_fir_44100, rate_fir, tp_fir
    arrays = _header_arrays()
    np.testing.assert_allclose(arrays.pop("kH"), tp_fir(), rtol=0, atol=FIR_TOL)
    for fs in RATE_DESIGNS:
        np.testing.assert_allclose(arrays.pop(f"kH_{fs}"), rate_fir(fs), rtol=0, atol=FIR_TOL)
    np.testing.assert_allclose(arrays.pop("kHMeter_44100"), meter_fir_44100(), rtol=0, atol=FIR_TOL)
    assert not arrays


def test_rate_designs_are_flat():
    """#42: each per-rate design is flat to its band edge, within the 48 kHz design's ripple budget
    (0.01 dB, far inside the TP stage's 0.05 dB guard). The edge is 20 kHz at 44.1 kHz and scales with the
    rate from 88.2 kHz up, or ultrasonic content is under-read."""
    from scipy import signal
    sys.path.insert(0, os.path.join(M.ROOT, "tools"))
    from tpfir import RATE_DESIGNS, rate_fir
    for fs, (os_, _, edge) in RATE_DESIGNS.items():
        assert edge >= max(20000, 0.4 * fs), fs
        f = np.linspace(20, edge, 2000)
        H = np.abs(signal.freqz(rate_fir(fs), worN=2 * np.pi * f / (fs * os_))[1]) / os_
        assert np.max(np.abs(20 * np.log10(H))) < 0.01, fs


@pytest.fixture(scope="module")
def short_items():
    return M.corpus_items(2.0)


@pytest.mark.parametrize("combo", STAGE1, ids=lambda d: "-".join(d.values()))
def test_ceiling_all_stage1_variants(combo, short_items):
    """Whatever stage 1 does, the TP stage guarantees the ceiling."""
    items = M.normalise({k: v for k, v in short_items.items() if k in ("mix_edm", "src_kick")}, CEIL, 6.0)
    for x, _ in items.values():
        assert tp4(render(x, _sets(combo))) <= CEIL + TOL


def _h3(character):
    t = np.arange(2 * FS) / FS
    x = np.stack([1.4 * np.sin(2 * np.pi * 41 * t)] * 2, 1)
    y = render(x, [f"character={character}"])[FS // 2:, 0]
    S = np.abs(np.fft.rfft(y * np.blackman(len(y))))
    f = np.fft.rfftfreq(len(y), 1 / FS)
    pk = lambda q: S[np.abs(f - q) < 2].max()  # noqa: E731
    return 20 * np.log10(pk(123) / pk(41))


@pytest.mark.parametrize("character", [0.25, 0.5, 0.75, 1.0])
def test_character_monotone_sub_distortion(character):
    """More Character must never make 41 Hz third harmonic worse (macro sanity)."""
    assert _h3(character) <= _h3(character - 0.25) + 0.5


def test_character_trades_loudness_for_hold():
    """With the plugin's detector and release: turning left gives more loudness for the same Input with
    less stage-1 reduction, and turning right does not hold the mix down much longer than 50 %."""
    x = M.normalise(M.corpus_items(4.0), CEIL, 0.0)["mix_edm"][0] * 10 ** (9 / 20)
    sets = ["detector.type=bass_aware", "release.type=one_pole", "smoother.type=cascade", "smoother.order=3"]
    loud, gr = [], []
    for c in (0.0, 0.25, 0.5, 0.75, 1.0):
        y, g, _ = render(x, sets + [f"character={c}"], gr=True)
        loud.append(M.lufs_i(y)); gr.append(g.mean())
    assert all(np.diff(loud) < 0) and all(np.diff(gr) > 0)
    assert loud[0] - loud[2] > 0.3
    assert gr[4] < 1.5 * gr[2]


def test_below_threshold_is_transparent():
    """Signals that never reach threshold pass bit-transparently (apart from latency alignment)."""
    rng = np.random.default_rng(1)
    x = (rng.standard_normal((FS, 2)) * 0.05).astype(np.float32).astype(np.float64)
    assert np.max(np.abs(render(x) - x)) < 1e-12


def test_gain_reduction_bounded_and_finite(short_items):
    for name, (x, _) in M.normalise(short_items, CEIL, 3.0).items():
        _, gr, tp = render(x, gr=True)
        assert np.all(np.isfinite(gr)) and gr.min() >= 0 and gr.max() < 12, name
        assert np.all(np.isfinite(tp)) and tp.min() > -1e-9, name   # float rounding only


def test_link_full_means_identical_gain():
    _, gr, _ = render(_sig("hard_pan"), ["linker.type=fixed", "linker.amount=1.0"], gr=True)
    assert gr.max() > 1.0
    assert np.allclose(gr[:, 0], gr[:, 1])


def test_mono_input_mono_output():
    y = render(np.sin(2 * np.pi * 80 * np.arange(FS) / FS) * 2.0)
    assert np.allclose(y[:, 0], y[:, 1])


@pytest.mark.parametrize("fs", [44100, 88200, 96000, 192000])
def test_sample_rate_ceiling(fs):
    """Ceiling holds at other rates (the TP FIR is designed for 48k; the HF guard covers 44.1k)."""
    t = np.arange(fs) / fs
    rng = np.random.default_rng(2)
    x = np.stack([np.sin(2 * np.pi * 50 * t)] * 2, 1) + 0.6 * rng.standard_normal((fs, 2))
    assert tp4(render(x * 1.5, fs=fs), fs) <= CEIL + TOL


def test_bass_aware_threshold():
    """Sustained sub uses the chain threshold (clean); bass-free material gets it raised by raise_db.
    Observed through the gain: bass_aware must reduce like a peak detector with the threshold moved."""
    t = np.arange(2 * FS) / FS
    for f0, bass in ((41.0, 1.0), (1000.0, 0.0)):
        x = np.stack([1.2 * np.sin(2 * np.pi * f0 * t)] * 2, axis=1)
        _, g, _ = render(x, ["detector.type=bass_aware"], gr=True)
        _, ref, _ = render(x, ["detector.type=peak", f"headroom_db={0.3 - 1.3 * (1 - bass)}"], gr=True)
        assert g[FS:].mean() > 0.5
        assert np.allclose(g[FS:], ref[FS:], atol=0.05)


@pytest.mark.parametrize("pad", [137, 500])
def test_lf_tracker_sign_start_ignores_leading_silence(pad):
    """Issue #2: with window.sign_start the half-period tracker measures crossing to crossing, so the
    length of leading digital silence (a transport start, an upstream lookahead delay) does not change
    the result. Without it (control) the first half-period includes the silence and the output moves."""
    t = np.arange(int(0.6 * FS)) / FS
    x = np.stack([1.5 * np.sin(2 * np.pi * 41 * t + 0.3)] * 2, 1)
    run = lambda p, sets=(): render(np.concatenate([np.zeros((p, 2)), x]), sets)[p:]  # noqa: E731
    np.testing.assert_array_equal(run(10), run(pad))
    off = ["window.sign_start=0"]
    assert np.abs(run(10, off) - run(pad, off)).max() > 1e-4


def test_non_finite_input_is_silence_not_poison():
    """#12: a NaN/inf burst from upstream is treated as silence; output stays finite and the
    limiter keeps working afterwards (see also cpp/tests/test_core.cpp)."""
    t = np.arange(FS) / FS
    x = np.stack([1.8 * np.sin(2 * np.pi * 55 * t)] * 2, axis=1)
    x[1000:1064] = np.nan
    x[2000:2010, 0] = np.inf
    x[3000:3010, 1] = -np.inf
    y = render(x, ["input_gain_db=0"])
    assert np.all(np.isfinite(y))
    assert np.max(np.abs(y[FS // 2:])) > 10 ** (-3 / 20)          # recovered
    assert 20 * np.log10(np.max(np.abs(y))) <= -0.6 + 1e-6
