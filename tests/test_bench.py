"""C++ osl_bench vs the Python bench, through the stored Python results in fixtures/expected.

The expected results come from `python -m oslimiter.fixtures expected`: the Python bench on the corpus
fixtures with --f32 (float32 audio in and out, as in the C++ engine). osl_bench must reproduce every
metric, the leaderboard order and the Pareto front. rt_factor is timing and is not compared.
Run: python -m pytest tests/test_bench.py -q   (needs cpp/build/osl_bench: cmake --build cpp/build)
"""
import json
import os
import subprocess
import sys

import numpy as np
import pandas as pd
import pytest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)
from oslimiter.fixtures import CORPUS, EXPECTED, EXPECTED_RUNS  # noqa: E402

BIN = os.path.join(ROOT, "cpp", "build", "osl_bench")
# Worst seen: 1e-11 relative (the iso search compounds rounding over its secant steps).
REL_TOL = 1e-9


def _md_without_rt(path):
    """Leaderboard markdown with the timing column (rt) dropped. Exact ties are in name order in
    both benches (stable sort), so the order is compared as is."""
    out = []
    for ln in open(path).read().splitlines():
        cells = ln.split("|")
        out.append("|".join(cells[:-2] + cells[-1:]) if ln.startswith("|") else ln)
    return out


@pytest.mark.skipif(not os.path.exists(BIN), reason="build cpp/build/osl_bench first")
@pytest.mark.parametrize("tag", list(EXPECTED_RUNS))
def test_bench_matches_python(tag, tmp_path):
    args = EXPECTED_RUNS[tag]
    subprocess.check_call([BIN, *args, "--fixtures", CORPUS, "--out", str(tmp_path)], cwd=ROOT,
                          stdout=subprocess.DEVNULL)
    mode = args[0]
    exp = pd.read_csv(os.path.join(EXPECTED, tag, f"results_{mode}.csv"))
    got = pd.read_csv(tmp_path / f"results_{mode}.csv")
    assert list(got.columns) == list(exp.columns)
    assert list(zip(got.combo, got.signal)) == list(zip(exp.combo, exp.signal))
    for c in exp.columns:
        if c == "rt_factor":
            continue
        e, g = exp[c], got[c]
        if not pd.api.types.is_numeric_dtype(e) or e.dtype == bool:
            assert (e.astype(str) == g.astype(str)).all(), c
            continue
        assert (e.isna() == g.isna()).all(), c
        ok = ~e.isna()
        err = np.abs(e[ok] - g[ok]) / np.maximum(1.0, np.abs(e[ok]))
        assert err.max() <= REL_TOL if len(err) else True, f"{c}: worst relative error {err.max():.3g}"
    assert _md_without_rt(tmp_path / f"leaderboard_{mode}.md") == \
        _md_without_rt(os.path.join(EXPECTED, tag, f"leaderboard_{mode}.md"))



def test_preset_config_character_override():
    from oslimiter.bench import preset_config
    from oslimiter.core import DEFAULT_CONFIG
    preset = {"character": 0.5, "window": {"type": "lf_tracked"}}
    assert preset_config(DEFAULT_CONFIG, preset, 0.0, None)["character"] == 0.5    # preset's own kept
    assert preset_config(DEFAULT_CONFIG, preset, 0.0, "0")["character"] == 0.0     # --character wins
    assert preset_config(DEFAULT_CONFIG, {}, 0.2, None)["character"] == 0.2


def _bench_csv(cmd, out):
    subprocess.check_call([*cmd, "--fixtures", CORPUS, "--only", "src_kick", "--out", str(out)], cwd=ROOT,
                          stdout=subprocess.DEVNULL)
    return pd.read_csv(out / "results_preset.csv").drop(columns=["rt_factor", "combo"])


@pytest.mark.parametrize("which", ["python", "cpp"])
def test_bench_character_overrides_preset(which, tmp_path):
    """`preset recommended.json --character 0` must equal a copy of the preset saved at Character 0:
    recommended.json sets character 0.5 itself, which used to win over --character."""
    if which == "cpp" and not os.path.exists(BIN):
        pytest.skip("build cpp/build/osl_bench first")
    cmd = [BIN] if which == "cpp" else [sys.executable, "-m", "oslimiter.bench"]
    rec = os.path.join(ROOT, "presets", "recommended.json")
    at0 = tmp_path / "rec0.json"
    at0.write_text(json.dumps({**json.load(open(rec)), "character": 0.0}))
    flag = _bench_csv([*cmd, "preset", rec, "--character", "0"], tmp_path / "flag")
    saved = _bench_csv([*cmd, "preset", str(at0)], tmp_path / "saved")
    pd.testing.assert_frame_equal(flag, saved)
    own = _bench_csv([*cmd, "preset", rec], tmp_path / "own")
    assert not np.allclose(own.lufs_out, flag.lufs_out)          # Character 0 really differs from 50
