"""Plugin binary (VST3, hosted by osl_host_render) vs C++ engine (osl_render): bit-level parity of
the wrapper's parameter mapping. Skips if the plugin hasn't been built (see plugin/CMakeLists.txt)."""
import glob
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

HOST = (glob.glob(os.path.join(ROOT, "plugin/build/osl_host_render_artefacts/*/osl_host_render*")) or [None])[0]
VST3 = (glob.glob(os.path.join(ROOT, "plugin/build/OsLimiter_artefacts/*/VST3/os-limiter.vst3")) or [None])[0]
ENGINE = os.path.join(ROOT, "cpp/build/osl_render")
BASE = {"detector.type": "bass_aware", "smoother.order": "3", "release.type": "one_pole", "linker.min": "0.5", "linker.max": "1"}
CASES = [
    ([], {}),
    (["Character=20"], {"character": "0.2"}),
    (["Character=100"], {"character": "1"}),
    (["Input=3", "Ceiling=-1"], {"input_gain_db": "3", "ceiling_db": "-1"}),
    (["Stereo_Link=@0.5"], {"linker.min": "0", "linker.max": "0"}),
    (["Stereo_Link=@1"], {"linker.min": "1", "linker.max": "1"}),
    (["Dev:_Release=@0.5"], {"release.type": "dual"}),
    (["Dev:_Release=@1"], {"release.type": "crest"}),
    (["Dev:_Smoother=@0.6666667", "Character=80"], {"smoother.type": "smoothstep", "character": "0.8"}),
    (["Dev:_Window=@0.3333333"], {"window.type": "none"}),                       # 4 choices since #21
    (["Dev:_Window=@1", "Character=20"], {"window.lf_path": "1", "character": "0.2"}),   # LF tracked + LF path
    (["Dev:_Detector=@1"], {"detector.type": "true_peak"}),                       # 45 samples latency
    (["Dev:_TP_Stage=@1"], {"tp.type": "softclip_os"}),                           # 20
    (["Dev:_Detector=@1", "Dev:_TP_Stage=@1", "Character=70"],
     {"detector.type": "true_peak", "tp.type": "softclip_os", "character": "0.7"}),  # 30
]


@pytest.mark.skipif(not (HOST and VST3 and os.path.exists(ENGINE)), reason="plugin/host/engine not built")
@pytest.mark.parametrize("plug,eng", CASES, ids=lambda c: ",".join(c) if isinstance(c, list) else None)
def test_plugin_matches_engine(plug, eng):
    x = C.normalise(C.synth_items(dur=3), -0.6, 1.0)["mix_edm"][0].astype(np.float32)
    cfg = dict(BASE)
    if "smoother.type" in eng:
        cfg.pop("smoother.order")
    cfg.update(eng)
    args = sorted((f"{k}={v}" for k, v in cfg.items()), key=lambda s: 0 if ".type=" in s else 1)
    with tempfile.TemporaryDirectory() as d:
        sf.write(f"{d}/in.wav", x, C.FS, subtype="FLOAT")
        subprocess.run([HOST, VST3, f"{d}/in.wav", f"{d}/p.wav", *plug], check=True, capture_output=True)
        subprocess.run([ENGINE, f"{d}/in.wav", f"{d}/e.wav", *args], check=True, capture_output=True)
        a, _ = sf.read(f"{d}/p.wav")
        b, _ = sf.read(f"{d}/e.wav")
    nd = 20 * np.log10(np.sqrt(np.mean((a - b) ** 2)) / np.sqrt(np.mean(b ** 2)) + 1e-30)
    assert nd < -120, f"plugin/engine null only {nd:.1f} dB"


@pytest.mark.skipif(not (HOST and VST3), reason="plugin/host not built")
@pytest.mark.parametrize("extra,db", [(["Output=-12"], -12), (["Gain_Match=@1"], -9), (["Output=-6", "Gain_Match=@1"], -15)],
                         ids=lambda c: ",".join(c) if isinstance(c, list) else None)
def test_output_and_gain_match_only_change_level(extra, db):
    x = C.normalise(C.synth_items(dur=3), -0.6, 1.0)["mix_edm"][0].astype(np.float32)
    with tempfile.TemporaryDirectory() as d:
        sf.write(f"{d}/in.wav", x, C.FS, subtype="FLOAT")
        for name, args in (("ref", []), ("out", extra)):
            subprocess.run([HOST, VST3, f"{d}/in.wav", f"{d}/{name}.wav", "Input=9", *args], check=True, capture_output=True)
        ref, _ = sf.read(f"{d}/ref.wav")
        out, _ = sf.read(f"{d}/out.wav")
    assert np.max(np.abs(ref)) > 0.8
    assert np.max(np.abs(out - ref * 10 ** (db / 20))) < 1e-6


SELFTEST = (glob.glob(os.path.join(ROOT, "plugin/build/osl_plugin_selftest_artefacts/*/osl_plugin_selftest")) or [None])[0]


@pytest.mark.skipif(SELFTEST is None, reason="osl_plugin_selftest not built")
def test_presets_ab_state():
    r = subprocess.run([SELFTEST], capture_output=True, text=True, timeout=120)
    assert r.returncode == 0, r.stdout + r.stderr
