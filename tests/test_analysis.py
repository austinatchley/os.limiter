"""The analysis metrics (cpp/include/osl/offline/Analysis.h, through osl_analyze) on the stored clips in
fixtures/analysis against the values stored there. They were first written by the retired Python analysis
these metrics were ported from; CTest checks them too, for Windows.
After an intended change to the analysis: python tools/regen_fixtures.py analysis
"""
import json
import os

import measure as M
from binaries import ROOT, engine_tool

ANALYSIS = os.path.join(ROOT, "fixtures", "analysis")


def test_analysis_matches_stored_values():
    M.run(engine_tool("osl_analyze"), "--check", ANALYSIS)


def test_dump_covers_every_stored_metric():
    """tools/regen_fixtures.py rewrites expected.json from this dump."""
    dump = M.run(engine_tool("osl_analyze"), "--dump", ANALYSIS).stdout
    dumped = {tuple(line.split()[:2]) for line in dump.splitlines()}
    with open(os.path.join(ANALYSIS, "expected.json")) as file:
        cases = json.load(file)["cases"]
    assert {(case, metric) for case, entry in cases.items() for metric in entry["expected"]} <= dumped
