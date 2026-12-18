"""Our meters against independent references, so they are not only checked against each other.

- Loudness (BS.1770-4 integrated, momentary, short-term): the Python reference (`analysis.lufs_i`) and
  the plugin's C++ meter (`osl::LoudnessMeter`, via `osl_meter`) against libebur128 (through pyebur128),
  the reference implementation that passes EBU Tech 3341. Signals: sines 25 Hz - 16 kHz, gating
  sequences, noise, one channel only, the corpus; 44.1 - 192 kHz.
- True peak: on slowly faded sines the continuous peak is the amplitude exactly, so no reference meter
  is needed. The 16x reference meter (`analysis.true_peak_ref_db`, which the ceiling tests trust) must
  read it within 0.005 dB. The 4x meters (Python `true_peak_db`; C++ `osl::TruePeakMeter`, the same
  interpolator as the limiter's TP stage) may over-read by at most 0.05 dB (Python's SciPy resampler
  reaches +0.037 dB at 18 kHz / 44.1 kHz; libebur128 itself reaches +0.105 dB on these signals), and may
  under-read only by what any 4x meter does between its points, 20 log10 cos(pi f / 4 fs), plus ripple.
Run: python -m pytest tests/test_meters_reference.py -q   (needs cpp/build/osl_meter and pyebur128)
"""
import os
import subprocess

import numpy as np
import pytest
import soundfile as sf

from oslimiter.analysis import lufs_i, true_peak_db, true_peak_ref_db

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
        got = {"integrated (Python)": (lufs_i(x, fs), ref_i), "integrated (C++)": (i_cpp, ref_i)}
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
            for meter, v in (("4x Python", true_peak_db(x)), ("4x C++", _osl_meter(x, fs, tmp_path)[3])):
                e = v - amp
                if not floor <= e <= 0.05:
                    bad.append(f"{meter} {f:.0f} Hz phase {phase:.2f}: {e:+.4f} dB (allowed {floor:+.3f} .. +0.05)")
    assert not bad, "\n".join(bad)
