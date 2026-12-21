"""C++ engine vs Python reference: render identical inputs, null them.
Run: python -m pytest tests/test_parity.py -q   (builds cpp/build/osl_render first if missing)"""
import os
import subprocess
import sys
import tempfile

import numpy as np
import pytest
import soundfile as sf

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)
from oslimiter import corpus as C  # noqa: E402
from oslimiter.core import Chain, merge_config, parse_set  # noqa: E402

BIN = os.path.join(ROOT, "cpp", "build", "osl_render")

COMBOS = [
    [],
    ["character=0"], ["character=1"],
    ["smoother.type=cascade", "smoother.order=3"], ["smoother.type=slew_jerk"],
    ["smoother.type=raised_cosine"], ["smoother.type=smoothstep"], ["smoother.type=none"],
    ["release.type=one_pole"], ["release.type=crest"],
    ["window.type=none"], ["window.type=fixed"], ["window.type=note"],
    ["linker.type=dual_mono"], ["linker.type=fixed"], ["linker.type=mid_weighted"],
    ["detector.type=slope_predict"], ["tp.type=none"], ["tp.type=hard_clip"],
    ["detector.type=bass_aware"], ["detector.type=bass_aware", "release.type=one_pole", "character=0.2"],
    ["detector.type=true_peak"], ["detector.type=true_peak", "detector.align=false"],
    ["detector.type=true_peak", "detector.os=8", "character=0.2"],
    ["tp.type=softclip_os"], ["tp.type=softclip_os", "tp.os=2", "tp.knee_db=1.0"],
    ["window.sign_start=0"], ["window.sign_start=0", "detector.type=true_peak"],   # pre-#2 behaviour
    ["tp.interp=0"], ["tp.type=softclip_os", "tp.interp=0"],                       # pre-#44 behaviour
    ["detector.type=bass_aware", "release.type=one_pole", "smoother.order=3", "window.lf_path=1"],
    ["window.lf_path=1", "window.lf_path_hz=250", "window.lf_path_ms=8", "character=0"],
    ["window.lf_path=1", "detector.type=true_peak", "character=1"],
]
SIGNALS = ["mix_edm", "src_bass", "src_hats", "src_pad_wide", "probe_sub41"]   # sub41: LF from the first sample
NULL_LIMIT_DB = -100.0


def build():
    srcs = [os.path.join(dp, f) for dp, _, fs in os.walk(os.path.join(ROOT, "cpp")) for f in fs
            if f.endswith((".h", ".cpp")) and "build" not in dp]
    if not os.path.exists(BIN) or max(map(os.path.getmtime, srcs)) > os.path.getmtime(BIN):
        os.makedirs(os.path.dirname(BIN), exist_ok=True)
        subprocess.check_call(["g++", "-std=c++17", "-O2", "-I", os.path.join(ROOT, "cpp", "include"),
                               os.path.join(ROOT, "cpp", "tools", "osl_render.cpp"), "-o", BIN])


@pytest.fixture(scope="module")
def items():
    build()
    return C.normalise(C.synth_items(dur=3.0), -0.6, 3.0)


def py_cfg(sets):
    cfg = {}
    for s in sets:
        cfg = merge_config(cfg, parse_set(s))
    return cfg


@pytest.mark.parametrize("sets", COMBOS, ids=lambda s: ",".join(s) or "default")
def test_parity(items, sets):
    worst = -999
    with tempfile.TemporaryDirectory() as d:
        for name in SIGNALS:
            x = items[name][0].astype(np.float32)
            fi, fo = os.path.join(d, "in.wav"), os.path.join(d, "out.wav")
            sf.write(fi, x, C.FS, subtype="FLOAT")
            subprocess.run([BIN, fi, fo, "--block", "333", *sets], check=True, capture_output=True)
            yc, _ = sf.read(fo)
            yp = Chain(py_cfg(sets)).process(x.astype(np.float64), C.FS)
            diff = yc - yp
            nd = 20 * np.log10(np.sqrt(np.mean(diff ** 2)) / np.sqrt(np.mean(yp ** 2)) + 1e-30)
            worst = max(worst, nd)
    assert worst < NULL_LIMIT_DB, f"null only {worst:.1f} dB"


@pytest.mark.parametrize("interp", [1, 0])
def test_parity_tp_interp_on_tones(interp):
    """Steady tones at fs/4 and fs/6 (#44), where the TP detector's parabolic interpolation does the most."""
    build()
    fs = C.FS
    t = np.arange(int(1.5 * fs)) / fs
    fade = np.minimum(1.0, np.minimum(t, t[-1] - t) / 0.05)
    worst = -999
    with tempfile.TemporaryDirectory() as d:
        for f, ph in ((fs / 4, np.pi / 4), (fs / 6, 0.3), (fs / 4 * 0.99, 1.0)):
            x = (0.5 * np.stack([np.sin(2 * np.pi * f * t + ph), np.sin(2 * np.pi * f * t + ph + 0.2)], 1))
            x *= fade[:, None]   # an abrupt full-level end differs at the last samples (offline edge, #47)
            x = x.astype(np.float32)
            fi, fo = os.path.join(d, "in.wav"), os.path.join(d, "out.wav")
            sf.write(fi, x, fs, subtype="FLOAT")
            sets = ["input_gain_db=6", f"tp.interp={interp}"]
            subprocess.run([BIN, fi, fo, "--block", "333", *sets], check=True, capture_output=True)
            yc, _ = sf.read(fo)
            yp = Chain(py_cfg(sets)).process(x.astype(np.float64), fs)
            diff = yc - yp
            worst = max(worst, 20 * np.log10(np.sqrt(np.mean(diff ** 2)) / np.sqrt(np.mean(yp ** 2)) + 1e-30))
    assert worst < NULL_LIMIT_DB, f"null only {worst:.1f} dB"
