"""C++ osl_process vs the Python CLI (python -m oslimiter): same options, same files.
Run: python -m pytest tests/test_cli.py -q   (needs cpp/build/osl_process: cmake --build cpp/build)
"""
import os
import re
import subprocess
import sys

import numpy as np
import pytest
import soundfile as sf

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.join(ROOT, "cpp", "build", "osl_process")
SRC = os.path.join(ROOT, "fixtures", "corpus", "mix_edm.wav")
NULL_LIMIT_DB = -100.0          # as tests/test_parity.py

CASES = [
    ["--bits", "32"],
    ["--preset", "presets/punchy.json", "--gain", "3", "--character", "70", "--set", "smoother.type=raised_cosine"],
    ["--preset", "presets/sub_safe.json", "--ceiling", "-1", "--set", "detector.type=true_peak", "--bits", "16"],
]


def _numbers(text):
    return [float(v) for v in re.findall(r"-?\d+\.\d+", text)]


@pytest.mark.skipif(not os.path.exists(BIN), reason="build cpp/build/osl_process first")
@pytest.mark.parametrize("args", CASES, ids=lambda a: " ".join(a))
def test_cli_matches_python(args, tmp_path):
    outs = {}
    for tag, cmd in (("py", [sys.executable, "-m", "oslimiter"]), ("cpp", [BIN])):
        o, n, g = (str(tmp_path / f"{tag}_{k}.wav") for k in ("out", "null", "gr"))
        r = subprocess.run(cmd + [SRC, o, *args, "--null", n, "--gr", g], cwd=ROOT, capture_output=True, text=True,
                           check=True)
        summary = [ln for ln in r.stdout.splitlines() if ln.startswith(("in(gained)", "out ", "latency"))]
        outs[tag] = (o, n, g, summary, r.stdout.splitlines()[0])
    (po, pn, pg, ps, pl), (co, cn, cg, cs, cl) = outs["py"], outs["cpp"]
    assert pl == cl                                             # chain label
    assert len(ps) == len(cs) == 3
    assert np.allclose(_numbers("\n".join(ps)), _numbers("\n".join(cs)), atol=0.011)   # printed to 2 decimals
    for p, c, limit in ((po, co, NULL_LIMIT_DB), (pn, cn, NULL_LIMIT_DB)):
        a, fa = sf.read(p, always_2d=True)
        b, fb = sf.read(c, always_2d=True)
        assert fa == fb and a.shape == b.shape and sf.info(p).subtype == sf.info(c).subtype
        assert 20 * np.log10(np.abs(a - b).max() + 1e-30) <= limit, p
    a, _ = sf.read(pg, always_2d=True)
    b, _ = sf.read(cg, always_2d=True)
    assert a.shape == b.shape and np.abs(a - b).max() < 1e-6          # GR traces, dB
