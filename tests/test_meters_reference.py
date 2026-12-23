"""Our meters against independent references, so they are not only checked against each other.

- Loudness (BS.1770-4): the plugin's meter (osl::LoudnessMeter, through osl_meter) against libebur128, the
  reference implementation that passes EBU Tech 3341.
- True peak: on slowly faded sines the continuous peak is the amplitude exactly, so no reference meter is
  needed. On short bursts the 4x meter must match an ideal 4x meter.
- The minimum-requirement cases of EBU Tech 3341, synthesized from the spec's Table 1.
"""

import numpy as np
import pytest
from scipy import signal

import measure as M
from measure import MeterReading, true_peak_4x_db, true_peak_ref_db
from signals import as_float32, cosine_ramp, faded, linear_ramp, silence, sine, stereo

LOUDNESS_TOL = 0.01      # LU; observed 0.0000 against libebur128 1.2.6


def tone(dbfs, seconds, fs=M.FS):
    return sine(1000, seconds, 10 ** (dbfs / 20), fs)


# ---- loudness against libebur128 ------------------------------------------------------------------------

def loudness_signals(fs):
    signals = {f"sine {hz} Hz": sine(hz, 6, 0.1, fs) for hz in (25, 60, 150, 1000, 5000, 10000, 16000)}
    signals["1 kHz -23 dBFS"] = tone(-23, 10, fs)
    signals["gate -36/-23/-36"] = np.vstack([tone(-36, 5, fs), tone(-23, 20, fs), tone(-36, 5, fs)])
    signals["gate -72/-36/-23/-36/-72"] = np.vstack([tone(-72, 5, fs), signals["gate -36/-23/-36"], tone(-72, 5, fs)])
    signals["steps -26/-20/-26"] = np.vstack([tone(-26, 10, fs), tone(-20, 10.1, fs), tone(-26, 10, fs)])
    signals["white noise"] = 0.1 * np.random.default_rng(1).standard_normal((6 * fs, 2))
    signals["left channel only"] = tone(-20, 6, fs) * [1, 0]
    return signals


def corpus_below_full_scale():
    return {name: 0.9 * x / max(1.0, np.abs(x).max()) for name, (x, _) in M.load_fixtures().items()}


def assert_matches_libebur128(signals, fs):
    wrong = []
    for name, x in signals.items():
        reading = MeterReading(x, fs)
        integrated, momentary, short_term = M.libebur128_loudness(as_float32(x), fs)
        pairs = {"integrated": (reading.integrated, integrated)}
        if len(x) % round(0.01 * fs) == 0:      # ours updates every 10 ms, libebur128 with every sample
            pairs["short-term"] = (reading.short_term, short_term)
            if momentary > -70:                 # they report silence differently
                pairs["momentary"] = (reading.momentary, momentary)
        wrong += [f"{name}: {kind} {ours:.4f}, libebur128 {theirs:.4f}"
                  for kind, (ours, theirs) in pairs.items() if abs(ours - theirs) > LOUDNESS_TOL]
    assert not wrong, "\n".join(wrong)


@pytest.mark.parametrize("fs", [44100, 48000, 96000, 192000])
def test_loudness_matches_libebur128(fs):
    assert_matches_libebur128(loudness_signals(fs), fs)


def test_corpus_loudness_matches_libebur128():
    assert_matches_libebur128(corpus_below_full_scale(), M.FS)


# ---- true peak --------------------------------------------------------------------------------------

@pytest.mark.parametrize("fs", [44100, 48000, 96000])
def test_true_peak_meters_on_sines(fs):
    """The 16x reference, which the ceiling tests trust, reads the peak within 0.005 dB. The 4x meter may
    over-read by 0.05 dB (libebur128 reaches +0.105 dB on these signals), and under-read only by what any 4x
    meter misses between its points, 20 log10 cos(pi f / 4 fs), plus ripple."""
    wrong = []
    for hz in [997, 5000, 8000, 10000, 12000, 15000, 18000, 19900, fs / 4]:
        missed_between_points = 20 * np.log10(np.cos(np.pi * hz / (4 * fs)))
        for phase in (0.0, np.pi / 4, 1.0):
            x = as_float32(faded(sine(hz, 2, 10 ** (-6 / 20), fs, phase), cosine_ramp(0.5, fs)))
            reference_error = true_peak_ref_db(x) + 6
            meter_error = true_peak_4x_db(x, fs) + 6
            if abs(reference_error) > 0.005:
                wrong.append(f"16x reference, {hz:.0f} Hz, phase {phase:.2f}: {reference_error:+.4f} dB")
            if not missed_between_points - 0.01 <= meter_error <= 0.05:
                wrong.append(f"4x meter, {hz:.0f} Hz, phase {phase:.2f}: {meter_error:+.4f} dB")
    assert not wrong, "\n".join(wrong)


def ideal_4x_db(x):
    """What a 4x meter with a perfect FIR reads: the samples, and the points its even-length FIR lands on (half
    a 4x step off the samples), from a 16x upsampling."""
    fir = signal.firwin(16 * 64 + 1, 1 / 16, window=("kaiser", 12)) * 16
    upsampled = signal.upfirdn(fir, x[:, 0], 16)[512:512 + 16 * len(x)]
    return 20 * np.log10(max(np.abs(x).max(), np.abs(upsampled[2::4]).max()))


@pytest.mark.parametrize("fs", [44100, 48000, 88200, 96000, 176400, 192000])
def test_true_peak_meter_is_flat_on_bursts(fs):
    """1 ms bursts up to 19 kHz (0.39 fs from 88.2 kHz up). Steady sines don't show a drooping FIR: sooner or
    later a plain sample lands on the peak. The 48 kHz FIR read bursts at 18-19 kHz up to 0.29 dB low at
    44.1 kHz."""
    phases = np.random.default_rng(0)
    n = round(1e-3 * fs)
    wrong = []
    for hz in np.linspace(10000, max(19000, 0.39 * fs) if fs > 50000 else 19000, 60):
        x = np.zeros((4 * n + 256, 2))
        phase = phases.uniform(0, 2 * np.pi)
        x[n:2 * n] = 0.5 * np.hanning(n)[:, None] * sine(hz, 1e-3, 1.0, fs, phase)[:n]
        x = as_float32(x)
        error = true_peak_4x_db(x, fs) - ideal_4x_db(x)
        if abs(error) > 0.02:
            wrong.append(f"{hz:.0f} Hz: {error:+.4f} dB")
    assert not wrong, "\n".join(wrong)


# ---- EBU Tech 3341 (V4, 2023), Table 1 "minimum requirements test signals" -------------------------------
# Synthesized from the spec's definitions. Not covered: case 6 (5.0 channels; the meters are stereo) and
# cases 7-8 (authentic programme, only available as files).

def assert_lufs(readings, expected):
    np.testing.assert_allclose(readings, expected, rtol=0, atol=0.1)      # the spec's tolerance


@pytest.mark.parametrize("dbfs", [-23.0, -33.0])
def test_ebu_cases_1_and_2_steady_tone(dbfs):
    reading = MeterReading(tone(dbfs, 20))
    assert_lufs([reading.momentary, reading.short_term, reading.integrated], dbfs)


@pytest.mark.parametrize("levels", [
    [(-36, 10), (-23, 60), (-36, 10)],
    [(-72, 10), (-36, 10), (-23, 60), (-36, 10), (-72, 10)],
    [(-26, 20), (-20, 20.1), (-26, 20)],
], ids=["case 3", "case 4", "case 5"])
def test_ebu_cases_3_to_5_gating(levels):
    x = np.vstack([tone(dbfs, seconds) for dbfs, seconds in levels])
    assert_lufs(MeterReading(x).integrated, -23.0)


def test_ebu_case_9_short_term_is_steady():
    x = np.vstack([tone(-20, 1.34), tone(-30, 1.66)] * 5)
    reading = MeterReading(x, trace=True)
    assert_lufs(reading.short_term_trace[reading.time > 3.0 - 1e-6], -23.0)


def test_ebu_case_12_momentary_is_steady():
    x = np.vstack([tone(-20, 0.18), tone(-30, 0.22)] * 25)
    reading = MeterReading(x, trace=True)
    assert_lufs(reading.momentary_trace[reading.time > 1.0 - 1e-6], -23.0)


def test_ebu_case_10_highest_short_term_of_a_file():
    for i in range(20):
        x = np.vstack([silence(i * 0.15), tone(-23, 3), silence(1)])
        assert_lufs(MeterReading(x, trace=True).short_term_trace.max(), -23.0)


def test_ebu_case_13_highest_momentary_of_a_file():
    for i in range(20):
        x = np.vstack([silence(i * 0.02), tone(-23, 0.4), silence(1)])
        assert_lufs(MeterReading(x, trace=True).momentary_trace.max(), -23.0)


def highest_per_segment(time, trace, seconds):
    """The highest reading in each of 20 segments of a live signal."""
    segment = np.ceil(time / seconds - 1e-6).astype(int) - 1
    return [trace[segment == i].max() for i in range(20)]


def test_ebu_case_11_highest_short_term_live():
    x = np.vstack([part for i in range(20) for part in (silence(i * 0.15), tone(-38 + i, 3), silence(3 - i * 0.15))])
    reading = MeterReading(x, trace=True)
    assert_lufs(highest_per_segment(reading.time, reading.short_term_trace, 6), -38.0 + np.arange(20))


def test_ebu_case_14_highest_momentary_live():
    x = np.vstack([part for i in range(20)
                   for part in (silence(i * 0.02), tone(-38 + i, 0.4), silence(0.4 - i * 0.02))])
    reading = MeterReading(x, trace=True)
    assert_lufs(highest_per_segment(reading.time, reading.momentary_trace, 0.8), -38.0 + np.arange(20))


def ebu_burst(fs, offset):
    """Cases 20-23: fs/6 at 0.5 of full scale with one period of fs/4 at full scale, phase-continuous,
    synthesized at 4 fs, then low-pass filtered and downsampled from sample `offset` on."""
    period = 24                                           # of fs/6 at 4 fs
    periods = int(0.5 * fs / period * 4)
    quiet = 0.5 * np.sin(2 * np.pi * np.arange(period * periods) / period)
    loud = np.sin(2 * np.pi * np.arange(16) / 16)         # one period of fs/4
    x = faded(stereo(np.concatenate([quiet, loud, quiet])), linear_ramp(0.01, 4 * fs))
    return signal.resample_poly(x[offset:], 1, 4, axis=0)


def ebu_true_peak_cases(fs):
    """case -> (signal, expected dBTP)"""
    def faded_tone(hz, amplitude, phase_degrees):
        return faded(sine(hz, 1, amplitude, fs, np.deg2rad(phase_degrees)), linear_ramp(0.01, fs))

    return {15: (faded_tone(fs / 4, 0.5, 0), -6.0), 16: (faded_tone(fs / 4, 0.5, 45), -6.0),
            17: (faded_tone(fs / 6, 0.5, 60), -6.0), 18: (faded_tone(fs / 8, 0.5, 67.5), -6.0),
            19: (faded_tone(fs / 4, 1.41, 45), 3.0),
            **{20 + offset: (ebu_burst(fs, offset), 0.0) for offset in range(4)}}


@pytest.mark.parametrize("fs", [44100, 48000, 96000])
@pytest.mark.parametrize("case", range(15, 24))
def test_ebu_true_peak_case(case, fs):
    x, expected = ebu_true_peak_cases(fs)[case]
    for reading in (true_peak_4x_db(x, fs), true_peak_ref_db(as_float32(x))):
        assert expected - 0.4 <= reading <= expected + 0.2      # the spec's tolerance
