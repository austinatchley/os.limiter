"""osl_shootout on shootouts/self_test.json (our plugin against itself) against stored references
(fixtures/reference/shootout): identical report text, the same metrics, and a null for every audio file.
After an intended change: python tools/regen_fixtures.py references
"""
import json
import os

import pandas as pd
import pytest

import measure as M
import references as R

# The references come from Linux; on macOS the metrics differ by up to 7e-7 (float rounding in the plugin).
REL_TOL = 1e-5


@pytest.mark.parametrize("only", R.SHOOTOUT_ONLY)
def test_shootout_matches_reference(only, tmp_path):
    reference = R.shootout_folder(only)
    R.run_shootout(only, tmp_path)

    with open(os.path.join(reference, "shootout.md")) as file:
        assert (tmp_path / "shootout.md").read_text() == file.read()
    R.assert_tables_match(pd.read_csv(tmp_path / "shootout.csv"),
                          pd.read_csv(os.path.join(reference, "shootout.csv")), REL_TOL)

    with open(os.path.join(reference, "wavs.json")) as file:
        stored = json.load(file)
    assert R.wav_files(tmp_path) == sorted(stored)
    assert any(name.startswith("prints/") for name in stored)
    for name, expected in stored.items():
        got = R.describe_wav(tmp_path / name)
        assert (got["fs"], got["subtype"]) == (expected["fs"], expected["subtype"]), name
        null = M.null_db(M.read_audio(tmp_path / name), expected)
        assert null <= R.NULL_LIMIT_DB, f"{name}: null only {null:.1f} dB"
