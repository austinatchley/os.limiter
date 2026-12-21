"""Issue #1: the plugin's default sound (and its Soft clip OS option) holds the ceiling on the 16x reference meter over the corpus
grid (every fixture signal x Input 0..24 dB x Character 0/50/100), not only at the bench's drive. Also at
44.1 kHz (issue #37: the TP FIR is designed at 48 kHz, so the HF guard's corner drops to 17 kHz there).
And on steady tones at fs/4 and fs/6, where the 4x detector reads low between its points (issue #44).
Renders with the C++ engine (osl_render), which tests/test_parity.py ties to the Python reference.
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

from oslimiter import corpus as C
from oslimiter.analysis import true_peak_ref_db

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.join(ROOT, "cpp", "build", "osl_render")
PLUGIN_DEFAULT = ["detector.type=bass_aware", "linker.type=correlation", "linker.min=0.5", "linker.max=1.0",
                  "smoother.type=cascade", "smoother.order=3", "release.type=one_pole",
                  "window.type=lf_tracked"]   # PluginProcessor::buildConfig
GAINS = [0, 6, 12, 13.22, 18, 24]
CHARS = [0, 0.5, 1]
CEILING_DB = -0.6


@pytest.mark.skipif(not os.path.exists(BIN), reason="build cpp/build/osl_render first")
@pytest.mark.parametrize("tp,fs", [("lookahead_hann", 48000), ("softclip_os", 48000),   # softclip_os: #25
                                   ("lookahead_hann", 44100)])                        # 44.1 kHz: #37
def test_plugin_holds_ceiling_on_16x(tmp_path, tp, fs):
    items = C.normalise(C.load_fixtures(os.path.join(ROOT, "fixtures", "corpus")))
    r = Fraction(fs, 48000)
    for name, (x, _) in items.items():
        y = x if fs == 48000 else signal.resample_poly(x, r.numerator, r.denominator, axis=0)
        sf.write(str(tmp_path / f"{name}.wav"), y.astype(np.float32), fs, subtype="FLOAT")

    def run(job):
        name, g, ch = job
        out = str(tmp_path / f"{name}_{g}_{ch}.out.wav")
        subprocess.run([BIN, str(tmp_path / f"{name}.wav"), out, f"input_gain_db={g}", f"character={ch}",
                        f"ceiling_db={CEILING_DB}", *PLUGIN_DEFAULT, f"tp.type={tp}"], check=True, capture_output=True)
        y, _ = sf.read(out)
        os.remove(out)
        return name, g, ch, true_peak_ref_db(y)

    jobs = [(n, g, c) for n in items for g in GAINS for c in CHARS]
    with ThreadPoolExecutor(os.cpu_count() or 2) as ex:
        res = list(ex.map(run, jobs))
    over = [f"{n} +{g} dB ch{c}: {tp:.3f} dBTP" for n, g, c, tp in res if tp > CEILING_DB]
    assert not over, "16x TP over the ceiling:\n" + "\n".join(over)


@pytest.mark.skipif(not os.path.exists(BIN), reason="build cpp/build/osl_render first")
@pytest.mark.parametrize("fs", [44100, 48000, 96000])
def test_plugin_holds_ceiling_on_tones(tmp_path, fs):
    """#44: the grid that went 0.09 dB over with the plain 4x detector (12 of 84 at 44.1 and 48 kHz)."""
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
                        "tp.type=lookahead_hann"], check=True, capture_output=True)
        y, _ = sf.read(out)
        os.remove(out)
        return os.path.basename(name), g, true_peak_ref_db(y)

    with ThreadPoolExecutor(os.cpu_count() or 2) as ex:
        res = list(ex.map(run, jobs))
    over = [f"{n} +{g} dB: {tp:.3f} dBTP" for n, g, tp in res if tp > CEILING_DB]
    assert not over, "16x TP over the ceiling:\n" + "\n".join(over)
