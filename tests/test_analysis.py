"""The analysis metrics (cpp/include/osl/Analysis.h, osl_analyze) on the stored clips in
fixtures/analysis against the values stored there (first written by the retired Python analysis these
metrics were ported from; also checked by ctest, for Windows). After an intended change to the
analysis: python tools/regen_fixtures.py analysis
Run: python -m pytest tests/test_analysis.py -q   (needs cpp/build/osl_analyze)
"""
import json
import os
import subprocess

import pytest

import measure as M

BIN = os.path.join(M.BUILD, "osl_analyze")
ANALYSIS = os.path.join(M.ROOT, "fixtures", "analysis")
need = pytest.mark.skipif(not os.path.exists(BIN), reason="build cpp/build/osl_analyze first")


@need
def test_analysis_matches_stored_values():
    r = subprocess.run([BIN, "--check", ANALYSIS], capture_output=True, text=True)
    assert r.returncode == 0, r.stdout + r.stderr


@need
def test_dump_covers_every_stored_metric():
    """tools/regen_fixtures.py analysis rewrites expected.json from `osl_analyze --dump`."""
    out = subprocess.check_output([BIN, "--dump", ANALYSIS], text=True)
    got = {(c, k) for c, k, _ in (ln.split() for ln in out.splitlines())}
    man = json.load(open(os.path.join(ANALYSIS, "expected.json")))
    assert {(c, k) for c, v in man["cases"].items() for k in v["expected"]} <= got
