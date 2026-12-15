"""C++ osl_shootout vs the Python shootout on shootouts/self_test.json (our plugin against itself).

Both tools host the same plugin binary on the corpus fixtures' mixes, so renders, inputs and
prints must be bit-identical and every metric must agree. Needs the plugin build (README):
skipped without it.
Run: python -m pytest tests/test_shootout.py -q
"""
import glob
import os
import subprocess
import sys

import numpy as np
import pandas as pd
import pytest
import soundfile as sf

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
REL = "plugin/build/{0}_artefacts/Release/{0}"
CPP = os.path.join(ROOT, REL.format("osl_shootout"))
HOST = os.path.join(ROOT, REL.format("osl_host_render"))
VST3 = os.path.join(ROOT, "plugin/build/OsLimiter_artefacts/Release/VST3/os-limiter.vst3")
CONFIG = os.path.join(ROOT, "shootouts", "self_test.json")
FIXTURES = os.path.join(ROOT, "fixtures", "corpus")
# Worst seen: 2.6e-10 relative (image_wander_est: exact running sum here, fftconvolve in scipy).
REL_TOL = 1e-8

need = pytest.mark.skipif(not all(os.path.exists(p) for p in (CPP, HOST, VST3)),
                          reason="build the plugin first (cmake -S plugin -B plugin/build)")


def _find(path):
    return path if os.path.exists(path) else path + ".exe"


@need
@pytest.mark.parametrize("only", ["Character=0", "Character=100"])   # 100 exhausts the drive range
def test_shootout_matches_python(only, tmp_path):
    py, cc = tmp_path / "py", tmp_path / "cpp"
    common = ["--only", only, "--target", "-9"]
    subprocess.check_call([sys.executable, "-m", "oslimiter.shootout", CONFIG, "--fixtures", FIXTURES, *common,
                           "--out", str(py)], cwd=ROOT, stdout=subprocess.DEVNULL)
    subprocess.check_call([_find(CPP), CONFIG, "--fixtures", FIXTURES, *common, "--out", str(cc)], cwd=ROOT,
                          stdout=subprocess.DEVNULL)

    assert (py / "shootout.md").read_text() == (cc / "shootout.md").read_text()
    e, g = pd.read_csv(py / "shootout.csv"), pd.read_csv(cc / "shootout.csv")
    assert list(e.columns) == list(g.columns)
    for c in e.columns:
        if pd.api.types.is_numeric_dtype(e[c]) and e[c].dtype != bool:
            err = np.abs(e[c] - g[c]) / np.maximum(1.0, np.abs(e[c]))
            assert err.max() <= REL_TOL, f"{c}: worst relative error {err.max():.3g}"
        else:
            assert (e[c].astype(str) == g[c].astype(str)).all(), c

    files = sorted(os.path.relpath(f, py) for f in glob.glob(str(py / "**" / "*.wav"), recursive=True))
    assert files == sorted(os.path.relpath(f, cc) for f in glob.glob(str(cc / "**" / "*.wav"), recursive=True))
    assert any(f.startswith("prints") for f in files)
    for f in files:
        a, fa = sf.read(py / f, always_2d=True)
        b, fb = sf.read(cc / f, always_2d=True)
        assert fa == fb and sf.info(str(py / f)).subtype == sf.info(str(cc / f)).subtype, f
        assert np.array_equal(a, b), f"{f}: max diff {np.abs(a - b).max()}"
