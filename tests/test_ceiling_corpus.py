"""Issue #1: the plugin's default sound (and its Soft clip OS option) holds the ceiling on the 16x reference meter over the corpus
grid (every fixture signal x Input 0..24 dB x Character 0/50/100), not only at the bench's drive.
Renders with the C++ engine (osl_render), which tests/test_parity.py ties to the Python reference.
Run: python -m pytest tests/test_ceiling_corpus.py -q   (needs cpp/build/osl_render)
"""
import os
import subprocess
from concurrent.futures import ThreadPoolExecutor

import numpy as np
import pytest
import soundfile as sf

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
@pytest.mark.parametrize("tp", ["lookahead_hann", "softclip_os"])      # softclip_os: issue #25
def test_plugin_holds_ceiling_on_16x(tmp_path, tp):
    items = C.normalise(C.load_fixtures(os.path.join(ROOT, "fixtures", "corpus")))
    for name, (x, _) in items.items():
        sf.write(str(tmp_path / f"{name}.wav"), x.astype(np.float32), 48000, subtype="FLOAT")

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
