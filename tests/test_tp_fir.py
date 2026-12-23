"""The true-peak interpolators designed by tools/tpfir.py, and the C++ header it generates."""
import os
import re

import numpy as np
import pytest
from scipy import signal

import tpfir
from binaries import ROOT

# The design solves a linear system, so its last digits depend on the maths library (1.8e-15 seen on macOS).
# This is still about 240 dB below the filter's peak.
FIR_TOL = 1e-12
RIPPLE_LIMIT_DB = 0.01      # ripple is detector error: it must stay far inside the TP stage's 0.05 dB guard


def ripple_db(fir, factor, fs, edge_hz):
    """Largest deviation from flat, 20 Hz to `edge_hz`."""
    frequencies = np.linspace(20, edge_hz, 2000)
    response = np.abs(signal.freqz(fir, worN=2 * np.pi * frequencies / (fs * factor))[1]) / factor
    return np.max(np.abs(20 * np.log10(response)))


def header_arrays():
    with open(os.path.join(ROOT, "cpp", "include", "osl", "TpFir.h")) as file:
        found = re.finditer(r"constexpr double (\w+)\[\d+\] = \{(.*?)\};", file.read(), re.S)
    return {match.group(1): np.array([float(v) for v in match.group(2).split(",")]) for match in found}


def test_header_is_generated_from_the_design():
    """If not: python tools/tpfir.py"""
    designs = {"kH": tpfir.tp_fir(), "kHMeter_44100": tpfir.meter_fir_44100(),
               **{f"kH_{fs}": tpfir.rate_fir(fs) for fs in tpfir.RATE_DESIGNS}}
    arrays = header_arrays()
    assert set(arrays) == set(designs)
    for name, design in designs.items():
        np.testing.assert_allclose(arrays[name], design, rtol=0, atol=FIR_TOL, err_msg=name)


def test_48k_design_is_flat():
    assert ripple_db(tpfir.tp_fir(), tpfir.OS, 48000, 20000) < RIPPLE_LIMIT_DB


@pytest.mark.parametrize("fs", tpfir.RATE_DESIGNS)
def test_rate_design_is_flat(fs):
    """#42. The edge is 20 kHz at 44.1 kHz and scales with the rate from 88.2 kHz up, or ultrasonic content is
    under-read."""
    factor, _, edge = tpfir.RATE_DESIGNS[fs]
    assert edge >= max(20000, 0.4 * fs)
    assert ripple_db(tpfir.rate_fir(fs), factor, fs, edge) < RIPPLE_LIMIT_DB
