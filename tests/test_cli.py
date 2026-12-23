"""osl_process against stored references (fixtures/reference/cli.json): what it prints, and its output, null
and gain-reduction files.
After an intended change: python tools/regen_fixtures.py references
"""
import re

import numpy as np
import pytest
import soundfile as sf

import measure as M
import references as R

NULL_LIMITS_DB = {"out": R.NULL_LIMIT_DB, "null": R.NULL_LIMIT_DB, "gr": -120.0}


def printed_numbers(text):
    return [float(number) for number in re.findall(r"-?\d+\.\d+", text)]


@pytest.mark.parametrize("args", R.CLI_CASES, ids=" ".join)
def test_cli_matches_reference(args, tmp_path):
    stored = R.load("cli.json")[" ".join(args)]
    printed, files = R.run_cli(args, tmp_path)

    chain, *levels = printed.splitlines()
    stored_chain, *stored_levels = stored["stdout"].splitlines()
    assert chain == stored_chain
    assert [line.split()[0] for line in levels[:3]] == ["in(gained)", "out", "latency"]
    np.testing.assert_allclose(printed_numbers("\n".join(levels[:3])), printed_numbers("\n".join(stored_levels[:3])),
                               atol=0.011, rtol=0)       # printed to 2 decimals

    assert sf.info(files["out"]).subtype == stored["subtype"]
    for name, path in files.items():
        null = M.null_db(M.read_audio(path), stored[name])
        assert null <= NULL_LIMITS_DB[name], f"{name}: null only {null:.1f} dB"
