"""Invariants of the limiter, checked on renders of the C++ engine."""
import itertools

import numpy as np
import pytest

import measure as M
from measure import CEILING_DB, FS, render, render_with_traces, true_peak_4x_db, true_peak_ref_db
from signals import faded, sine, sine_squared_ramp, stereo, times

TP_TOLERANCE_DB = 0.01             # on the plugin's 4x meter
REFERENCE_TOLERANCE_DB = 0.05      # on the 16x reference


# ---- the ceiling ------------------------------------------------------------------------------------

def edge_signal(kind):
    """One second of a pathological signal."""
    t = times(1.0)
    if kind == "dc":
        x = np.full((FS, 2), 1.5)
    elif kind == "impulses":
        x = np.zeros((FS, 2))
        x[::4800] = 3.0
    elif kind == "square":
        x = stereo(2.0 * np.sign(np.sin(2 * np.pi * 997 * t)))
    elif kind == "nyquist":
        x = stereo(1.5 * np.cos(np.pi * np.arange(FS) + 0.3))
    elif kind == "noise_hot":
        x = np.random.default_rng(0).standard_normal((FS, 2))
    elif kind == "hard_pan":
        x = stereo(1.8 * np.sin(2 * np.pi * 60 * t), np.zeros(FS))
    elif kind == "antiphase":
        tone = 1.6 * np.sin(2 * np.pi * 220 * t)
        x = stereo(tone, -tone)
    return faded(x, sine_squared_ramp(0.005))      # a step at the file edge rings in any meter


@pytest.mark.parametrize("tp", ["lookahead_hann", "softclip_os"])      # softclip_os: #25
@pytest.mark.parametrize("kind", ["dc", "impulses", "square", "nyquist", "noise_hot", "hard_pan", "antiphase"])
def test_ceiling_on_edge_signals(kind, tp):
    y = render(edge_signal(kind), [f"tp.type={tp}"])
    assert np.all(np.isfinite(y))
    assert true_peak_4x_db(y) <= CEILING_DB + TP_TOLERANCE_DB
    assert true_peak_ref_db(y) <= CEILING_DB + REFERENCE_TOLERANCE_DB


@pytest.mark.parametrize("tp", ["lookahead_hann", "softclip_os"])
def test_silence_stays_silent(tp):
    assert not np.any(render(np.zeros((FS, 2)), [f"tp.type={tp}"]))


@pytest.fixture(scope="module")
def hot_items():
    items = {name: item for name, item in M.corpus_items(2.0).items() if name in ("mix_edm", "src_kick")}
    return M.normalise(items, CEILING_DB, 6.0)


@pytest.mark.parametrize("detector,smoother,release", list(itertools.product(
    ["peak", "true_peak", "slope_predict", "bass_aware"], ["cascade", "slew_jerk", "smoothstep", "none"],
    ["one_pole", "dual", "crest"])))
def test_ceiling_whatever_stage_1_does(detector, smoother, release, hot_items):
    sets = [f"detector.type={detector}", f"smoother.type={smoother}", f"release.type={release}"]
    for x, _ in hot_items.values():
        assert true_peak_4x_db(render(x, sets)) <= CEILING_DB + TP_TOLERANCE_DB


@pytest.mark.parametrize("fs", [44100, 88200, 96000, 192000])
def test_ceiling_at_other_sample_rates(fs):
    noise = np.random.default_rng(2).standard_normal((fs, 2))
    x = 1.5 * (sine(50, 1.0, fs=fs) + 0.6 * noise)
    assert true_peak_4x_db(render(x, fs=fs), fs) <= CEILING_DB + TP_TOLERANCE_DB


# ---- transparency and gain reduction ------------------------------------------------------------------

def test_below_threshold_is_transparent():
    x = (np.random.default_rng(1).standard_normal((FS, 2)) * 0.05).astype(np.float32)
    assert np.max(np.abs(render(x) - x)) < 1e-12


def test_gain_reduction_is_finite_and_bounded():
    for name, (x, _) in M.normalise(M.corpus_items(2.0), CEILING_DB, 3.0).items():
        _, stage1, tp = render_with_traces(x)
        assert np.all(np.isfinite(stage1)) and stage1.min() >= 0 and stage1.max() < 12, name
        assert np.all(np.isfinite(tp)) and tp.min() > -1e-9, name      # float rounding only


def test_softclip_reads_its_real_reduction():
    """Nothing clipped reads 0 dB (it used to read several dB near zero crossings), and a steady over reads
    what the stage takes off its peak."""
    stage1_idle = ["input_gain_db=0", "headroom_db=-60", "tp.type=softclip_os"]
    t = times(1.0)
    for hz, level_db, reduction_db in ((5000.3, -6.0, 0.0), (200.0, 5.4, 6.0)):
        tones = stereo(np.sin(2 * np.pi * hz * t), np.sin(2 * np.pi * 1.4 * hz * t))
        _, stage1, tp = render_with_traces(10 ** (level_db / 20) * tones, stage1_idle)
        assert stage1.max() < 1e-9
        assert abs(tp[2000:-2000].max() - reduction_db) < 0.5


def test_non_finite_input_is_silence_not_poison():
    """#12: a NaN or inf burst from upstream counts as silence, and the limiter keeps working afterwards."""
    x = sine(55, 1.0, 1.8)
    x[1000:1064] = np.nan
    x[2000:2010, 0] = np.inf
    x[3000:3010, 1] = -np.inf
    y = render(x)
    assert np.all(np.isfinite(y))
    assert np.max(np.abs(y[FS // 2:])) > 10 ** (-3 / 20)
    assert 20 * np.log10(np.max(np.abs(y))) <= CEILING_DB + 1e-6


# ---- stereo -----------------------------------------------------------------------------------------

def test_full_link_gives_both_channels_the_same_gain():
    _, stage1, _ = render_with_traces(edge_signal("hard_pan"), ["linker.type=fixed", "linker.amount=1.0"])
    assert stage1.max() > 1.0
    np.testing.assert_allclose(stage1[:, 0], stage1[:, 1])


def test_mono_input_gives_mono_output():
    y = render(sine(80, 1.0, 2.0)[:, 0])
    np.testing.assert_allclose(y[:, 0], y[:, 1])


# ---- Character ----------------------------------------------------------------------------------------

def third_harmonic_db(character):
    """Of a 41 Hz sine, relative to the fundamental."""
    y = render(sine(41, 2.0, 1.4), [f"character={character}"])[FS // 2:, 0]
    spectrum = np.abs(np.fft.rfft(y * np.blackman(len(y))))
    frequencies = np.fft.rfftfreq(len(y), 1 / FS)

    def level(hz):
        return spectrum[np.abs(frequencies - hz) < 2].max()

    return 20 * np.log10(level(123) / level(41))


def test_more_character_never_distorts_the_sub_more():
    harmonics = [third_harmonic_db(character) for character in (0.0, 0.25, 0.5, 0.75, 1.0)]
    assert max(np.diff(harmonics)) <= 0.5, harmonics


def test_character_trades_loudness_for_hold():
    """With the plugin's settings: turning left gives more loudness for the same Input with less stage-1
    reduction, and turning right does not hold the mix down much longer than 50 %."""
    x = M.normalise(M.corpus_items(4.0), CEILING_DB, 9.0)["mix_edm"][0]
    loudness, reduction = [], []
    for character in (0.0, 0.25, 0.5, 0.75, 1.0):
        y, stage1, _ = render_with_traces(x, [*M.PLUGIN_DEFAULT, f"character={character}"])
        loudness.append(M.lufs_i(y))
        reduction.append(stage1.mean())
    assert max(np.diff(loudness)) < 0 < min(np.diff(reduction))
    assert loudness[0] - loudness[2] > 0.3
    assert reduction[4] < 1.5 * reduction[2]


# ---- single components ----------------------------------------------------------------------------------

@pytest.mark.parametrize("hz,raised_db", [(41.0, 0.0), (1000.0, 1.3)])
def test_bass_aware_threshold(hz, raised_db):
    """A sustained sub uses the chain threshold (clean); bass-free material gets it raised by raise_db. Seen
    through the gain: bass_aware must reduce like a peak detector with the threshold moved."""
    x = sine(hz, 2.0, 1.2)
    _, bass_aware, _ = render_with_traces(x, ["detector.type=bass_aware"])
    _, peak, _ = render_with_traces(x, ["detector.type=peak", f"headroom_db={0.3 - raised_db}"])
    assert bass_aware[FS:].mean() > 0.5
    np.testing.assert_allclose(bass_aware[FS:], peak[FS:], atol=0.05)


@pytest.mark.parametrize("silent_samples", [137, 500])
def test_lf_tracker_ignores_leading_silence(silent_samples):
    """#2: with window.sign_start the half-period tracker measures crossing to crossing, so the length of
    leading digital silence (a transport start, an upstream lookahead delay) does not change the result.
    Without it (control) the first half-period includes the silence and the output moves."""
    tone = sine(41, 0.6, 1.5, phase=0.3)

    def render_after_silence(samples, sets=()):
        return render(np.concatenate([np.zeros((samples, 2)), tone]), sets)[samples:]

    np.testing.assert_array_equal(render_after_silence(10), render_after_silence(silent_samples))
    old = ["window.sign_start=0"]
    assert np.abs(render_after_silence(10, old) - render_after_silence(silent_samples, old)).max() > 1e-4
