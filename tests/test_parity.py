"""C++ engine renders against the stored references (fixtures/reference/parity.json).

Every component combination on five corpus signals, plus steady tones for the TP detector's
interpolation (#44). The references were frozen while the C++ engine still nulled against the retired
Python implementation; see tests/references.py. Null is estimated from stored projections (tests/measure.py).
Run: python -m pytest tests/test_parity.py -q   (needs cpp/build/osl_render: cmake --build cpp/build)
After an intended change: python tools/regen_fixtures.py references
"""
import json
import os
import subprocess
import tempfile

import numpy as np
import pytest
import soundfile as sf

import measure as M
import references as R

pytestmark = pytest.mark.skipif(not os.path.exists(M.RENDER), reason="build cpp/build/osl_render first")


@pytest.fixture(scope="module")
def stored():
    return json.load(open(os.path.join(R.REF, "parity.json")))


@pytest.fixture(scope="module")
def items():
    return R.parity_items()


def _render(x, sets):
    with tempfile.TemporaryDirectory() as d:
        fi, fo = os.path.join(d, "in.wav"), os.path.join(d, "out.wav")
        sf.write(fi, x.astype(np.float32), M.FS, subtype="FLOAT")
        subprocess.run([M.RENDER, fi, fo, "--block", str(R.PARITY_BLOCK), *sets], check=True, capture_output=True)
        return sf.read(fo, always_2d=True)[0]


def test_reference_covers_every_case(stored):
    assert set(stored["cases"]) == {R.combo_id(s) for s in R.COMBOS}
    assert stored["signals"] == R.SIGNALS


@pytest.mark.parametrize("sets", R.COMBOS, ids=R.combo_id)
def test_parity(items, stored, sets):
    ref = stored["cases"][R.combo_id(sets)]
    worst = max(M.null_db(_render(items[s][0], sets), ref[s]) for s in R.SIGNALS)
    assert worst < R.NULL_LIMIT_DB, f"null only {worst:.1f} dB"


@pytest.mark.parametrize("interp", [1, 0])
def test_parity_tp_interp_on_tones(stored, interp):
    """Steady tones at fs/4 and fs/6 (#44), where the TP detector's parabolic interpolation does the most."""
    ref = stored["tones"][str(interp)]
    worst = max(M.null_db(_render(x, R.tone_sets(interp)), ref[tid]) for tid, x in R.tones().items())
    assert worst < R.NULL_LIMIT_DB, f"null only {worst:.1f} dB"
