"""Issue #1: the plugin's default sound (and its Soft clip OS option) holds the ceiling on the 16x reference meter over the corpus
grid (every fixture signal x Input 0..24 dB x Character 0/50/100), not only at the bench's drive. Also at
44.1 and 96 kHz, where the default TP FIR is the one designed for that rate (tp.fir=1, #42).
And on steady tones at fs/4 and fs/6, where the 4x detector reads low between its points (issue #44).
tp.fir=0 (the 48 kHz FIR at every rate) stays covered: at 44.1 kHz the HF guard's corner drops to 17 kHz
for it (#37).
Renders with the C++ engine (osl_render).
Run: python -m pytest tests/test_ceiling_corpus.py -q   (needs cpp/build/osl_render)
"""
import os
import subprocess
from concurrent.futures import ThreadPoolExecutor
from fractions import Fraction

import numpy as np
import pytest
import soundfile as sf
from scipy import signal

import measure as M
from measure import true_peak_ref_db

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.join(ROOT, "cpp", "build", "osl_render")
PLUGIN_DEFAULT = ["detector.type=bass_aware", "linker.type=correlation", "linker.min=0.5", "linker.max=1.0",
                  "smoother.type=cascade", "smoother.order=3", "release.type=one_pole",
                  "window.type=lf_tracked"]   # PluginProcessor::buildConfig
GAINS = [0, 6, 12, 13.22, 18, 24]
CHARS = [0, 0.5, 1]
CEILING_DB = -0.6


@pytest.mark.skipif(not os.path.exists(BIN), reason="build cpp/build/osl_render first")
@pytest.mark.parametrize("tp,fs,fir", [("lookahead_hann", 48000, 1), ("softclip_os", 48000, 1),   # softclip_os: #25
                                       ("lookahead_hann", 44100, 1), ("lookahead_hann", 96000, 1),   # per-rate FIR: #42
                                       ("softclip_os", 44100, 1), ("softclip_os", 96000, 1),
                                       ("lookahead_hann", 44100, 0)])                          # 48 kHz FIR: #37
def test_plugin_holds_ceiling_on_16x(tmp_path, tp, fs, fir):
    items = M.normalise(M.load_fixtures())
    r = Fraction(fs, 48000)
    for name, (x, _) in items.items():
        y = x if fs == 48000 else signal.resample_poly(x, r.numerator, r.denominator, axis=0)
        sf.write(str(tmp_path / f"{name}.wav"), y.astype(np.float32), fs, subtype="FLOAT")

    def run(job):
        name, g, ch = job
        out = str(tmp_path / f"{name}_{g}_{ch}.out.wav")
        subprocess.run([BIN, str(tmp_path / f"{name}.wav"), out, f"input_gain_db={g}", f"character={ch}",
                        f"ceiling_db={CEILING_DB}", *PLUGIN_DEFAULT, f"tp.type={tp}", f"tp.fir={fir}"], check=True,
                       capture_output=True)
        y, _ = sf.read(out)
        os.remove(out)
        return name, g, ch, true_peak_ref_db(y)

    jobs = [(n, g, c) for n in items for g in GAINS for c in CHARS]
    with ThreadPoolExecutor(os.cpu_count() or 2) as ex:
        res = list(ex.map(run, jobs))
    over = [f"{n} +{g} dB ch{c}: {tp:.3f} dBTP" for n, g, c, tp in res if tp > CEILING_DB]
    assert not over, "16x TP over the ceiling:\n" + "\n".join(over)


@pytest.mark.skipif(not os.path.exists(BIN), reason="build cpp/build/osl_render first")
@pytest.mark.parametrize("fs,fir", [(44100, 1), (48000, 1), (88200, 1), (96000, 1), (192000, 1),   # default (#42)
                                    (44100, 0), (96000, 0)])
def test_plugin_holds_ceiling_on_tones(tmp_path, fs, fir):
    """#44: the grid that went 0.09 dB over with the plain 4x detector (12 of 84 at 44.1 and 48 kHz). With
    tp.fir=1 the detector is 2x from 88.2 kHz up, where points read up to 0.69 dB low at fs/4 before the
    parabolic interpolation."""
    t = np.arange(int(1.5 * fs)) / fs
    n = int(0.3 * fs)
    w = 0.5 - 0.5 * np.cos(np.pi * np.arange(n) / n)
    jobs = []
    for f in (fs / 4, fs / 4 * 0.99, fs / 6, fs / 8, 9000, 15000):
        for ph in np.linspace(0, np.pi / 2, 7):
            x = np.stack([np.sin(2 * np.pi * f * t + ph)] * 2, 1) * 0.5
            x[:n] *= w[:, None]
            x[-n:] *= w[::-1, None]
            name = str(tmp_path / f"{f:.1f}_{ph:.3f}.wav")
            sf.write(name, x.astype(np.float32), fs, subtype="FLOAT")
            jobs += [(name, g) for g in (6, 12)]

    def run(job):
        name, g = job
        out = f"{name}.{g}.out.wav"
        subprocess.run([BIN, name, out, f"input_gain_db={g}", f"ceiling_db={CEILING_DB}", *PLUGIN_DEFAULT,
                        "tp.type=lookahead_hann", f"tp.fir={fir}"], check=True, capture_output=True)
        y, _ = sf.read(out)
        os.remove(out)
        return os.path.basename(name), g, true_peak_ref_db(y)

    with ThreadPoolExecutor(os.cpu_count() or 2) as ex:
        res = list(ex.map(run, jobs))
    over = [f"{n} +{g} dB: {tp:.3f} dBTP" for n, g, tp in res if tp > CEILING_DB]
    assert not over, "16x TP over the ceiling:\n" + "\n".join(over)


@pytest.mark.skipif(not os.path.exists(BIN), reason="build cpp/build/osl_render first")
@pytest.mark.parametrize("fs", [44100, 48000, 88200, 96000, 176400, 192000])
def test_plugin_holds_ceiling_on_full_band_noise(tmp_path, fs):
    """Content up to Nyquist, which the resampled 48 kHz corpus does not have above 24 kHz. A 2x TP FIR flat
    only to 20 kHz went up to 0.42 dB over here (#42)."""
    n = fs // 2
    t = np.arange(n) / fs

    def run(job):
        seed, sub, g = job
        x = np.random.default_rng(seed).normal(0, 0.5, (n, 2)) + sub * np.sin(2 * np.pi * 50 * t)[:, None]
        name = str(tmp_path / f"{seed}_{sub}_{g}.wav")
        sf.write(name, x.astype(np.float32), fs, subtype="FLOAT")
        subprocess.run([BIN, name, name + ".out.wav", f"input_gain_db={g}", f"ceiling_db={CEILING_DB}",
                        *PLUGIN_DEFAULT], check=True, capture_output=True)
        # faded ends: the render starts and stops at full level, and the meter would ring on the cut
        y = sf.read(name + ".out.wav")[0][64:-64] * signal.windows.tukey(n - 128, 0.05)[:, None]
        return job, true_peak_ref_db(y)

    jobs = [(s, sub, g) for s in range(3) for sub in (0, 1.5) for g in (6, 18)]
    with ThreadPoolExecutor(os.cpu_count() or 2) as ex:
        over = [f"{j}: {tp:.3f} dBTP" for j, tp in ex.map(run, jobs) if tp > CEILING_DB]
    assert not over, "16x TP over the ceiling:\n" + "\n".join(over)
