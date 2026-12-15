"""C++ osl_bench vs the Python bench, through the stored Python results in fixtures/expected.

The expected results come from `python -m oslimiter.fixtures expected`: the Python bench on the corpus
fixtures with --f32 (float32 audio in and out, as in the C++ engine). osl_bench must reproduce every
metric, the leaderboard order and the Pareto front. rt_factor is timing and is not compared.
Run: python -m pytest tests/test_bench.py -q   (needs cpp/build/osl_bench: cmake --build cpp/build)
"""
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
    """Leaderboard markdown with the timing column (rt) dropped. Rows with equal scores are put
    in name order: pandas orders exact ties with numpy's unstable sort, so their order is not part
    of the result (the scores themselves are compared)."""
    lines = open(path).read().splitlines()
    out, group = [], []

    def flush():
        out.extend(sorted(group))
        group.clear()

    for ln in lines:
        cells = ln.split("|")
        if ln.startswith("|"):
            ln = "|".join(cells[:-2] + cells[-1:])
        data = ln.startswith("|") and not ln.startswith("|:") and cells[1].strip() != "combo"
        if data and group and group[-1].split("|")[2] != cells[2]:
            flush()
        if data:
            group.append(ln)
        else:
            flush()
            out.append(ln)
    flush()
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

