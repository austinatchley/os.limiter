"""The plugin's default sound, and its Soft clip OS option, hold the ceiling on the 16x reference meter (#1).

These grids are far wider than the bench's one drive setting: every corpus signal at every Input and
Character, steady tones where a 4x detector reads low between its points (#44), and noise up to Nyquist.
At 44.1 kHz and from 88.2 kHz up the TP FIR is designed for the rate (tp.fir=1, the default, #42);
tp.fir=0 uses the 48 kHz one at every rate, and at 44.1 kHz its HF guard starts at 17 kHz (#37).
"""
import itertools

import numpy as np
import pytest
from scipy import signal

import measure as M
from signals import cosine_ramp, faded, sine, stereo, times

INPUT_GAINS_DB = [0, 6, 12, 13.22, 18, 24]
CHARACTERS = [0, 0.5, 1]


def assert_ceiling_holds(peak_of, jobs):
    """`peak_of(job)` gives a render's true peak in dBTP."""
    jobs = list(jobs)
    over = [f"{job}: {peak:.3f} dBTP" for job, peak in zip(jobs, M.in_parallel(peak_of, jobs)) if peak > M.CEILING_DB]
    assert not over, "16x true peak over the ceiling:\n" + "\n".join(over)


@pytest.mark.parametrize("tp,fs,fir", [
    ("lookahead_hann", 48000, 1), ("lookahead_hann", 44100, 1), ("lookahead_hann", 96000, 1),
    ("softclip_os", 48000, 1), ("softclip_os", 44100, 1), ("softclip_os", 96000, 1),       # softclip: #25
    ("lookahead_hann", 44100, 0),
])
def test_on_the_corpus(tp, fs, fir):
    signals = {name: M.resampled(x, fs) for name, (x, _) in M.normalise(M.load_fixtures()).items()}

    def peak_of(job):
        name, gain, character = job
        sets = [*M.PLUGIN_DEFAULT, f"tp.type={tp}", f"tp.fir={fir}", f"input_gain_db={gain}", f"character={character}"]
        return M.true_peak_ref_db(M.render(signals[name], sets, fs))

    assert_ceiling_holds(peak_of, itertools.product(signals, INPUT_GAINS_DB, CHARACTERS))


@pytest.mark.parametrize("fs,fir", [(44100, 1), (48000, 1), (88200, 1), (96000, 1), (192000, 1), (44100, 0), (96000, 0)])
def test_on_steady_tones(fs, fir):
    """The plain 4x detector went 0.09 dB over here. The 2x detector used from 88.2 kHz up reads up to
    0.69 dB low at fs/4 before the parabolic interpolation (#44)."""
    frequencies = [fs / 4, fs / 4 * 0.99, fs / 6, fs / 8, 9000, 15000]
    phases = np.linspace(0, np.pi / 2, 7)

    def peak_of(job):
        hz, phase, gain = job
        x = faded(sine(hz, 1.5, 0.5, fs, phase), cosine_ramp(0.3, fs))
        return M.true_peak_ref_db(M.render(x, [*M.PLUGIN_DEFAULT, f"tp.fir={fir}", f"input_gain_db={gain}"], fs))

    assert_ceiling_holds(peak_of, itertools.product(frequencies, phases, [6, 12]))


@pytest.mark.parametrize("fs", [44100, 48000, 88200, 96000, 176400, 192000])
def test_on_full_band_noise(fs):
    """Content up to Nyquist, which the resampled corpus does not have above 24 kHz. A 2x TP FIR flat only
    to 20 kHz went up to 0.42 dB over here (#42)."""
    bass = stereo(np.sin(2 * np.pi * 50 * times(0.5, fs)))

    def peak_of(job):
        seed, bass_level, gain = job
        x = np.random.default_rng(seed).normal(0, 0.5, bass.shape) + bass_level * bass
        y = M.render(x, [*M.PLUGIN_DEFAULT, f"input_gain_db={gain}"], fs)[64:-64]
        # The render starts and stops at full level; without a fade the meter would ring on the cut.
        return M.true_peak_ref_db(y * signal.windows.tukey(len(y), 0.05)[:, None])

    assert_ceiling_holds(peak_of, itertools.product(range(3), [0, 1.5], [6, 18]))
