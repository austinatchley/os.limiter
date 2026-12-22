"""Our meters against independent references, so they are not only checked against each other.

- Loudness (BS.1770-4 integrated, momentary, short-term): the plugin's C++ meter (`osl::LoudnessMeter`, via `osl_meter`) against libebur128 (through pyebur128),
  the reference implementation that passes EBU Tech 3341. Signals: sines 25 Hz - 16 kHz, gating
  sequences, noise, one channel only, the corpus; 44.1 - 192 kHz.
- True peak: on slowly faded sines the continuous peak is the amplitude exactly, so no reference meter
  is needed. The 16x reference meter (`tests/measure.py: true_peak_ref_db`, which the ceiling tests trust) must
  read it within 0.005 dB. The 4x meter (C++ `osl::TruePeakMeter`) may over-read by at most 0.05 dB (libebur128 itself reaches +0.105 dB on these signals), and may
  under-read only by what any 4x meter does between its points, 20 log10 cos(pi f / 4 fs), plus ripple. On short bursts it
  must match an ideal 4x meter within 0.02 dB.
- EBU Tech 3341 minimum-requirement cases 1-5 and 9-23, synthesized from the spec's Table 1, with
  the spec's expected readings and tolerances (below).
Run: python -m pytest tests/test_meters_reference.py -q   (needs cpp/build/osl_meter and pyebur128)
"""
import os
import subprocess

import numpy as np
import pytest
import soundfile as sf

from measure import true_peak_ref_db

E = pytest.importorskip("pyebur128")
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
METER = os.path.join(ROOT, "cpp", "build", "osl_meter")
need_meter = pytest.mark.skipif(not os.path.exists(METER), reason="build cpp/build/osl_meter first")
RATES = [44100, 48000, 96000, 192000]
LOUDNESS_TOL = 0.01      # LU; observed 0.0000 for both of ours vs libebur128 1.2.6


def _libebur128(x, fs):
    mode = E.MeasurementMode
    m = E.R128State(2, fs, mode.MODE_I | mode.MODE_M | mode.MODE_S)
    m.add_frames(np.ascontiguousarray(x, dtype=np.float64).ravel(), len(x))
    return E.get_loudness_global(m), E.get_loudness_momentary(m), E.get_loudness_shortterm(m)


def _osl_meter(x, fs, tmp_path):
    p = str(tmp_path / "x.wav")
    sf.write(p, x.astype(np.float32), fs, subtype="FLOAT")
    m, s, i, tp = (float(v) for v in subprocess.check_output([METER, p]).split())
    return i, m, s, tp


def _sine(f, dbfs, dur, fs, phase=0.0):
    t = np.arange(int(round(dur * fs))) / fs
    return np.stack([10 ** (dbfs / 20) * np.sin(2 * np.pi * f * t + phase)] * 2, axis=1)


def _signals(fs):
    seg = lambda d, lvl: _sine(1000, lvl, d, fs)  # noqa: E731
    out = {f"sine {f} Hz": _sine(f, -20, 6, fs) for f in (25, 60, 150, 1000, 5000, 10000, 16000)}
    out["1 kHz -23 dBFS"] = _sine(1000, -23, 10, fs)
    out["gate -36/-23/-36"] = np.vstack([seg(5, -36), seg(20, -23), seg(5, -36)])
    out["gate -72/-36/-23/-36/-72"] = np.vstack([seg(5, -72), seg(5, -36), seg(20, -23), seg(5, -36), seg(5, -72)])
    out["steps -26/-20/-26"] = np.vstack([seg(10, -26), seg(10.1, -20), seg(10, -26)])
    out["white noise"] = 0.1 * np.random.default_rng(1).standard_normal((6 * fs, 2))
    one = _sine(1000, -20, 6, fs)
    one[:, 1] = 0
    out["left channel only"] = one
    return out


def _corpus():
    d = os.path.join(ROOT, "fixtures", "corpus")
    for f in sorted(os.listdir(d)):
        if f.endswith(".wav"):
            x, fs = sf.read(os.path.join(d, f), always_2d=True)
            yield f[:-4], 0.9 * x / max(1.0, np.abs(x).max()), fs


def _cases():
    for fs in RATES:
        for name, x in _signals(fs).items():
            yield f"{name} @ {fs}", x, fs
    yield from ((f"{n} @ {fs}", x, fs) for n, x, fs in _corpus())


@need_meter
def test_loudness_matches_libebur128(tmp_path):
    bad = []
    for name, x, fs in _cases():
        x = x.astype(np.float32).astype(np.float64)        # what osl_meter reads
        ref_i, ref_m, ref_s = _libebur128(x, fs)
        i_cpp, m_cpp, s_cpp, _ = _osl_meter(x, fs, tmp_path)
        got = {"integrated (C++)": (i_cpp, ref_i)}
        if len(x) % int(0.1 * fs) == 0:                     # C++ M/S update per 100 ms block
            got["short-term (C++)"] = (s_cpp, ref_s)
            if ref_m > -70:                                 # both report silence differently
                got["momentary (C++)"] = (m_cpp, ref_m)
        bad += [f"{name}: {k} {v:.4f} vs libebur128 {r:.4f}" for k, (v, r) in got.items() if abs(v - r) > LOUDNESS_TOL]
    assert not bad, "\n".join(bad)


def _faded_sine(f, dbfs, fs, phase):
    x = _sine(f, dbfs, 2, fs, phase)
    n = int(0.5 * fs)
    w = 0.5 - 0.5 * np.cos(np.pi * np.arange(n) / n)       # slow fades: no edge overshoot
    x[:n] *= w[:, None]
    x[-n:] *= w[::-1, None]
    return x.astype(np.float32).astype(np.float64)


TP_FREQS = [997, 5000, 8000, 10000, 12000, 15000, 18000, 19900]


@need_meter
@pytest.mark.parametrize("fs", [44100, 48000, 96000])
def test_true_peak_meters_on_sines(fs, tmp_path):
    bad = []
    for f in TP_FREQS + [fs / 4]:
        for phase in (0.0, np.pi / 4, 1.0):
            x = _faded_sine(f, -6.0, fs, phase)
            amp = 20 * np.log10(10 ** (-6 / 20) * np.float32(1))   # exact continuous peak
            ref16 = true_peak_ref_db(x) - amp
            if abs(ref16) > 0.005:
                bad.append(f"16x reference {f:.0f} Hz phase {phase:.2f}: {ref16:+.4f} dB")
            floor = 20 * np.log10(np.cos(np.pi * f / (4 * fs))) - 0.01   # between-point loss + ripple
            for meter, v in (("4x C++", _osl_meter(x, fs, tmp_path)[3]),):
                e = v - amp
                if not floor <= e <= 0.05:
                    bad.append(f"{meter} {f:.0f} Hz phase {phase:.2f}: {e:+.4f} dB (allowed {floor:+.3f} .. +0.05)")
    assert not bad, "\n".join(bad)


def _ideal_4x_db(x):
    """What a 4x meter with a perfect FIR reads: the samples, and the points its even-length FIR lands on
    (half a 4x step off the samples), from a 16x upsampling."""
    from scipy import signal
    h = signal.firwin(16 * 64 + 1, 1 / 16, window=("kaiser", 12)) * 16
    u = signal.upfirdn(h, x[:, 0], 16)[512:512 + 16 * len(x)]
    return 20 * np.log10(max(np.abs(x).max(), np.abs(u[2::4]).max()))


@need_meter
@pytest.mark.parametrize("fs", [44100, 48000, 88200, 96000, 176400, 192000])
def test_true_peak_meter_is_flat_on_bursts(fs, tmp_path):
    """1 ms bursts up to 19 kHz (0.39 fs from 88.2 kHz up) against an ideal 4x meter. Steady sines don't
    show a drooping FIR: sooner or later a plain sample lands on the peak. The 48 kHz FIR read bursts at
    18-19 kHz up to 0.29 dB low at 44.1 kHz."""
    rng = np.random.default_rng(0)
    bad = []
    n = int(round(1e-3 * fs))
    for f in np.linspace(10000, max(19000, 0.39 * fs) if fs > 50000 else 19000, 60):
        x = np.zeros((4 * n + 256, 2))
        x[n:2 * n] = (0.5 * np.hanning(n) * np.sin(2 * np.pi * f * np.arange(n) / fs + rng.uniform(0, 2 * np.pi)))[:, None]
        x = x.astype(np.float32).astype(np.float64)
        e = _osl_meter(x, fs, tmp_path)[3] - _ideal_4x_db(x)
        if abs(e) > 0.02:
            bad.append(f"{f:.0f} Hz: {e:+.4f} dB")
    assert not bad, "\n".join(bad)


# ---- EBU Tech 3341 (V4, 2023), Table 1 "minimum requirements test signals", synthesized from the
# spec's definitions. Not covered: case 6 (5.0 channels; the meters are stereo) and cases 7-8 (authentic
# programme, only available as files). Loudness at 48 kHz; true peak at 44.1, 48 and 96 kHz.

def _tone(dbfs, dur, fs, f=1000.0):
    return _sine(f, dbfs, dur, fs)


def _sil(dur, fs):
    return np.zeros((int(round(dur * fs)), 2))


def _trace(x, fs, tmp_path):
    """C++ meter readings every 10 ms: rows of (t, momentary, short-term)."""
    p = str(tmp_path / "x.wav")
    sf.write(p, x.astype(np.float32), fs, subtype="FLOAT")
    lines = subprocess.check_output([METER, p, "--trace"]).decode().split("\n")
    return np.array([[float(v) for v in ln.split()] for ln in lines if len(ln.split()) == 3])


def _in(t, a, b):
    return (t[:, 0] > a + 1e-9) & (t[:, 0] <= b + 1e-9)


@need_meter
def test_ebu_tech3341_loudness_cases(tmp_path):
    fs, tol, bad = 48000, 0.1, []

    def check(case, what, got, want):
        if abs(got - want) > tol:
            bad.append(f"case {case} {what}: {got:.3f}, expected {want:.1f} +-{tol}")

    for case, lvl in ((1, -23.0), (2, -33.0)):                       # M, S, I
        x = _tone(lvl, 20, fs)
        i, m, s, _ = _osl_meter(x, fs, tmp_path)
        for k, v in (("M", m), ("S", s), ("I", i)):
            check(case, k, v, lvl)
    for case, seq in ((3, [(10, -36), (60, -23), (10, -36)]),          # I, gating
                      (4, [(10, -72), (10, -36), (60, -23), (10, -36), (10, -72)]),
                      (5, [(20, -26), (20.1, -20), (20, -26)])):
        x = np.vstack([_tone(lvl, d, fs) for d, lvl in seq])
        check(case, "I", _osl_meter(x, fs, tmp_path)[0], -23.0)
    x = np.vstack([np.vstack([_tone(-20, 1.34, fs), _tone(-30, 1.66, fs)]) for _ in range(5)])
    t = _trace(x, fs, tmp_path)                                         # 9: S constant after 3 s
    for v in t[t[:, 0] >= 3.0 - 1e-9, 2]:
        check(9, "S", v, -23.0)
    for i in range(20):                                                 # 10: max S per file
        t = _trace(np.vstack([_sil(i * 0.15, fs), _tone(-23, 3, fs), _sil(1, fs)]), fs, tmp_path)
        check(10, f"max S, file {i}", t[:, 2].max(), -23.0)
    x = np.vstack([np.vstack([_sil(i * 0.15, fs), _tone(-38 + i, 3, fs), _sil(3 - i * 0.15, fs)]) for i in range(20)])
    t = _trace(x, fs, tmp_path)                                         # 11: live, successive max S
    for i in range(20):
        check(11, f"max S, segment {i}", t[_in(t, 6 * i, 6 * (i + 1)), 2].max(), -38.0 + i)
    x = np.vstack([np.vstack([_tone(-20, 0.18, fs), _tone(-30, 0.22, fs)]) for _ in range(25)])
    t = _trace(x, fs, tmp_path)                                         # 12: M constant after 1 s
    for v in t[t[:, 0] >= 1.0 - 1e-9, 1]:
        check(12, "M", v, -23.0)
    for i in range(20):                                                 # 13: max M per file
        t = _trace(np.vstack([_sil(i * 0.02, fs), _tone(-23, 0.4, fs), _sil(1, fs)]), fs, tmp_path)
        check(13, f"max M, file {i}", t[:, 1].max(), -23.0)
    x = np.vstack([np.vstack([_sil(i * 0.02, fs), _tone(-38 + i, 0.4, fs), _sil(0.4 - i * 0.02, fs)]) for i in range(20)])
    t = _trace(x, fs, tmp_path)                                         # 14: live, successive max M
    for i in range(20):
        check(14, f"max M, segment {i}", t[_in(t, 0.8 * i, 0.8 * (i + 1)), 1].max(), -38.0 + i)
    assert not bad, "\n".join(bad)


def _tp_tone(f, amp, phase_deg, fs):
    t = np.arange(fs) / fs
    x = amp * np.sin(2 * np.pi * f * t + np.deg2rad(phase_deg))
    n = int(0.01 * fs)                                                  # 10 ms fade-in and fade-out
    w = np.linspace(0, 1, n)
    x[:n] *= w
    x[-n:] *= w[::-1]
    return np.stack([x, x], 1)


def _tp_burst(fs, offset):
    """Cases 20-23: fs/6 at 0.5 FFS with one period of fs/4 at 1.0 FFS, phase-continuous, synthesized
    at 4 fs, then low-pass filtered and downsampled with `offset` samples (at 4 fs)."""
    from scipy import signal
    fs4 = 4 * fs
    per1 = int(round(fs4 / (fs / 6)))                                   # 24 samples
    p1 = 0.5 * np.sin(2 * np.pi * np.arange(per1 * int(0.5 * fs / per1 * 4)) / per1)
    p2 = np.sin(2 * np.pi * np.arange(16) / 16)                          # one period of fs/4 at 4 fs
    x4 = np.concatenate([p1, p2, p1])
    n = int(0.01 * fs4)
    w = np.linspace(0, 1, n)
    x4[:n] *= w
    x4[-n:] *= w[::-1]
    y = signal.resample_poly(x4[offset:], 1, 4)
    return np.stack([y, y], 1)


@need_meter
@pytest.mark.parametrize("fs", [44100, 48000, 96000])
def test_ebu_tech3341_true_peak_cases(fs, tmp_path):
    cases = {15: (_tp_tone(fs / 4, 0.5, 0, fs), -6.0), 16: (_tp_tone(fs / 4, 0.5, 45, fs), -6.0),
             17: (_tp_tone(fs / 6, 0.5, 60, fs), -6.0), 18: (_tp_tone(fs / 8, 0.5, 67.5, fs), -6.0),
             19: (_tp_tone(fs / 4, 1.41, 45, fs), 3.0)}
    cases.update({20 + k: (_tp_burst(fs, k), 0.0) for k in range(4)})
    bad = []
    for case, (x, want) in cases.items():
        x = x.astype(np.float32).astype(np.float64)
        for meter, v in (("C++ 4x", _osl_meter(x, fs, tmp_path)[3]),
                         ("16x reference", true_peak_ref_db(x))):
            if not want - 0.4 <= v <= want + 0.2:                       # spec tolerance +0.2 / -0.4 dB
                bad.append(f"case {case} {meter}: {v:.3f} dBTP, expected {want:.1f} +0.2/-0.4")
    assert not bad, "\n".join(bad)
