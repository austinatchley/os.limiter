"""osl_bench against the stored results in fixtures/expected (CTest checks them too, for Windows).

The stored results were first written by the retired Python bench. osl_bench must reproduce every metric,
the leaderboard order and the Pareto front; rt_factor is timing and is not compared.
After an intended change: python tools/regen_fixtures.py expected
"""
import json
import os

import numpy as np
import pandas as pd
import pytest

import references as R
from binaries import ROOT

REL_TOL = 1e-9      # worst seen: 1e-11 (the iso search compounds rounding over its secant steps)
RECOMMENDED = os.path.join(ROOT, "presets", "recommended.json")


def leaderboard_without_timing(path):
    """The lines of a leaderboard without the last table column (rt)."""
    with open(path) as file:
        lines = file.read().splitlines()
    return [line.rsplit("|", 2)[0] if line.startswith("|") else line for line in lines]


@pytest.mark.parametrize("name", R.bench_runs())
def test_bench_matches_expected(name, tmp_path):
    args = R.bench_runs()[name]
    mode = args[0]
    R.run_bench(args, tmp_path)
    expected_folder = os.path.join(R.EXPECTED, name)

    expected = pd.read_csv(os.path.join(expected_folder, f"results_{mode}.csv")).drop(columns="rt_factor")
    got = pd.read_csv(tmp_path / f"results_{mode}.csv").drop(columns="rt_factor")
    R.assert_tables_match(got, expected, REL_TOL)
    leaderboard = f"leaderboard_{mode}.md"
    assert leaderboard_without_timing(tmp_path / leaderboard) == \
        leaderboard_without_timing(os.path.join(expected_folder, leaderboard))


def test_character_option_overrides_the_preset(tmp_path):
    """`preset recommended.json --character 0` must equal a copy of the preset saved at Character 0.
    recommended.json sets character 0.5 itself, which used to win over --character."""
    def metrics(name, *args):
        R.run_bench(["preset", *args, "--only", "src_kick"], tmp_path / name)
        return pd.read_csv(tmp_path / name / "results_preset.csv").drop(columns=["rt_factor", "combo"])

    at_zero = tmp_path / "at_zero.json"
    with open(RECOMMENDED) as file:
        at_zero.write_text(json.dumps({**json.load(file), "character": 0.0}))
    with_option = metrics("option", RECOMMENDED, "--character", "0")
    pd.testing.assert_frame_equal(with_option, metrics("saved", at_zero))
    assert not np.allclose(with_option.lufs_out, metrics("own", RECOMMENDED).lufs_out)
