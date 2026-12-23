"""C++ engine renders against the stored references (fixtures/reference/parity.json).

Every component combination on five corpus signals, plus steady tones for the TP detector's interpolation
(#44). The null is estimated from stored projections (measure.py); references.py has the cases.
After an intended change: python tools/regen_fixtures.py references
"""
import pytest

import measure as M
import references as R


@pytest.fixture(scope="module")
def stored():
    return R.load("parity.json")


@pytest.fixture(scope="module")
def items():
    return R.parity_items()


def test_reference_covers_every_case(stored):
    assert set(stored["cases"]) == {R.combo_id(sets) for sets in R.COMBOS}
    assert stored["signals"] == R.SIGNALS


@pytest.mark.parametrize("sets", R.COMBOS, ids=R.combo_id)
def test_render_matches_reference(items, stored, sets):
    reference = stored["cases"][R.combo_id(sets)]
    nulls = {name: M.null_db(R.parity_render(items[name][0], sets), reference[name]) for name in R.SIGNALS}
    assert max(nulls.values()) < R.NULL_LIMIT_DB, nulls


@pytest.mark.parametrize("interp", [1, 0])
def test_tones_match_reference(stored, interp):
    reference = stored["tones"][str(interp)]
    nulls = {name: M.null_db(R.parity_render(x, R.tone_sets(interp)), reference[name])
             for name, x in R.tones().items()}
    assert max(nulls.values()) < R.NULL_LIMIT_DB, nulls
