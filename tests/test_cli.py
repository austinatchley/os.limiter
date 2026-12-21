"""osl_process against stored references (fixtures/reference/cli.json): same options, same file.

The references were frozen while osl_process still matched the retired Python CLI. Checks the chain
label, the printed summary, the output and null files (null better than -100 dB, same format) and
the GR traces.
Run: python -m pytest tests/test_cli.py -q   (needs cpp/build/osl_process: cmake --build cpp/build)
After an intended change: python tools/regen_fixtures.py references
"""
import json
import os
import re
import subprocess

import numpy as np
import pytest
import soundfile as sf

import measure as M
import references as R

GR_NULL_LIMIT_DB = -120.0      # GR traces (dB): ~1e-6 relative


def _numbers(text):
    return [float(v) for v in re.findall(r"-?\d+\.\d+", text)]


def _summary(stdout):
    return [ln for ln in stdout.splitlines() if ln.startswith(("in(gained)", "out ", "latency"))]


@pytest.mark.skipif(not os.path.exists(M.PROCESS), reason="build cpp/build/osl_process first")
@pytest.mark.parametrize("args", R.CLI_CASES, ids=lambda a: " ".join(a))
def test_cli_matches_reference(args, tmp_path):
    ref = json.load(open(os.path.join(R.REF, "cli.json")))[" ".join(args)]
    o, n, g = (str(tmp_path / f"{k}.wav") for k in ("out", "null", "gr"))
    r = subprocess.run([M.PROCESS, R.CLI_SRC, o, *args, "--null", n, "--gr", g], cwd=M.ROOT, capture_output=True,
                       text=True, check=True)
    assert r.stdout.splitlines()[0] == ref["stdout"].splitlines()[0]                    # chain label
    got, want = _summary(r.stdout), _summary(ref["stdout"])
    assert len(got) == len(want) == 3
    assert np.allclose(_numbers("\n".join(got)), _numbers("\n".join(want)), atol=0.011)   # printed to 2 decimals
    assert sf.info(o).subtype == ref["subtype"]
    for path, key, limit in ((o, "out", R.NULL_LIMIT_DB), (n, "null", R.NULL_LIMIT_DB), (g, "gr", GR_NULL_LIMIT_DB)):
        nd = M.null_db(sf.read(path, always_2d=True)[0], ref[key])
        assert nd <= limit, f"{key}: null only {nd:.1f} dB"
