"""C++ loudness / true-peak meters (cpp/include/osl/Meters.h) vs the Python reference."""
import os, subprocess, sys, tempfile
import numpy as np, pytest, soundfile as sf
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)
from oslimiter import corpus as C  # noqa: E402
from oslimiter.analysis import lufs_i, true_peak_db  # noqa: E402
BIN = os.path.join(ROOT, "cpp", "build", "osl_meter")


@pytest.fixture(scope="module")
def build():
    os.makedirs(os.path.dirname(BIN), exist_ok=True)
    subprocess.check_call(["g++", "-std=c++17", "-O2", "-I", os.path.join(ROOT, "cpp", "include"),
                           os.path.join(ROOT, "cpp", "tools", "osl_meter.cpp"), "-o", BIN])


@pytest.mark.parametrize("name", ["mix_edm", "mix_acoustic", "src_vocal", "src_kick", "src_pad_wide"])
@pytest.mark.parametrize("fs", [44100, 48000, 96000])
def test_meters_match_python(build, name, fs):
    x = C.synth_items(dur=6)[name][0] * 0.3
    if fs != C.FS:
        from scipy import signal
        x = signal.resample_poly(x, fs // 100, C.FS // 100, axis=0)
    # loudness steps so gating matters: quiet second half
    x[len(x) // 2:] *= 0.1
    with tempfile.TemporaryDirectory() as d:
        sf.write(f"{d}/x.wav", x.astype(np.float32), fs, subtype="FLOAT")
        m, st, i, tp = map(float, subprocess.check_output([BIN, f"{d}/x.wav"]).split())
        xf, _ = sf.read(f"{d}/x.wav")
    assert abs(i - lufs_i(xf, fs)) < 0.05, (i, lufs_i(xf, fs))
    assert abs(tp - true_peak_db(xf)) < 0.3
