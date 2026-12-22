"""osl_shootout on shootouts/self_test.json (our plugin against itself) against stored references
(fixtures/reference/shootout). The references were frozen while the C++ shootout still matched the
retired Python shootout bit for bit on these runs.

Report text must be identical, every metric must agree, and every render and print must null
against its stored fingerprint. Needs the plugin build (README).
Run: python -m pytest tests/test_shootout.py -q
After an intended change: python tools/regen_fixtures.py references
"""
import glob
import json
import os

import numpy as np
import pandas as pd
import pytest
import soundfile as sf

import measure as M
import references as R

# The references come from Linux; on macOS the metrics differ by up to 7e-7 (float rounding in the plugin).
REL_TOL = 1e-5

need = pytest.mark.skipif(not R.shootout_built(), reason="build the plugin first (cmake -S plugin -B plugin/build)")


@need
@pytest.mark.parametrize("only", R.SHOOTOUT_ONLY)
def test_shootout_matches_reference(only, tmp_path):
    ref = os.path.join(R.REF, "shootout", only.replace("=", "_"))
    R.run_shootout(only, tmp_path)

    assert open(os.path.join(ref, "shootout.md")).read() == (tmp_path / "shootout.md").read_text()
    e, g = pd.read_csv(os.path.join(ref, "shootout.csv")), pd.read_csv(tmp_path / "shootout.csv")
    assert list(e.columns) == list(g.columns)
    for c in e.columns:
        if pd.api.types.is_numeric_dtype(e[c]) and e[c].dtype != bool:
            err = np.abs(e[c] - g[c]) / np.maximum(1.0, np.abs(e[c]))
            assert err.max() <= REL_TOL, f"{c}: worst relative error {err.max():.3g}"
        else:
            assert (e[c].astype(str) == g[c].astype(str)).all(), c

    wavs = json.load(open(os.path.join(ref, "wavs.json")))
    files = sorted(os.path.relpath(f, tmp_path) for f in glob.glob(str(tmp_path / "**" / "*.wav"), recursive=True))
    assert files == sorted(wavs)
    assert any(f.startswith("prints") for f in files)
    for f in files:
        y, fs = sf.read(tmp_path / f, always_2d=True)
        assert fs == wavs[f]["fs"] and sf.info(str(tmp_path / f)).subtype == wavs[f]["subtype"], f
        nd = M.null_db(y, wavs[f])
        assert nd <= R.NULL_LIMIT_DB, f"{f}: null only {nd:.1f} dB"
