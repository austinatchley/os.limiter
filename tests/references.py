"""What the stored render references (fixtures/reference) were made from: shared by the tests and by
tools/regen_fixtures.py, so both render exactly the same cases.

The references were frozen from the C++ engine while it still nulled against the retired Python
reference implementation (better than -100 dB on every case). They are regression checks: a change that
moves a render needs its reason in the PR and `python tools/regen_fixtures.py references`.
"""
import os
import subprocess

import numpy as np

import measure as M

REF = os.path.join(M.ROOT, "fixtures", "reference")
NULL_LIMIT_DB = -100.0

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
PARITY_SECONDS = 3.0
PARITY_BLOCK = 333


def combo_id(sets):
    return ",".join(sets) or "default"


def parity_items():
    return M.normalise(M.corpus_items(PARITY_SECONDS), -0.6, 3.0)


def tones():
    """Steady tones at fs/4 and fs/6 (#44), where the TP detector's parabolic interpolation does the most."""
    fs = M.FS
    t = np.arange(int(1.5 * fs)) / fs
    fade = np.minimum(1.0, np.minimum(t, t[-1] - t) / 0.05)
    out = {}
    for name, f, ph in (("fs/4", fs / 4, np.pi / 4), ("fs/6", fs / 6, 0.3), ("0.99fs/4", fs / 4 * 0.99, 1.0)):
        x = 0.5 * np.stack([np.sin(2 * np.pi * f * t + ph), np.sin(2 * np.pi * f * t + ph + 0.2)], 1)
        out[name] = (x * fade[:, None]).astype(np.float32)
    return out


def tone_sets(interp):
    return ["input_gain_db=6", f"tp.interp={interp}"]


CLI_SRC = os.path.join(M.CORPUS, "mix_edm.wav")
CLI_CASES = [
    ["--bits", "32"],
    ["--preset", "presets/punchy.json", "--gain", "3", "--character", "70", "--set", "smoother.type=raised_cosine"],
    ["--preset", "presets/sub_safe.json", "--ceiling", "-1", "--set", "detector.type=true_peak", "--bits", "16"],
]

_REL = "plugin/build/{0}_artefacts/Release/{0}"
SHOOTOUT = os.path.join(M.ROOT, _REL.format("osl_shootout"))
HOST = os.path.join(M.ROOT, _REL.format("osl_host_render"))
SELFTEST = os.path.join(M.ROOT, _REL.format("osl_plugin_selftest"))
VST3 = os.path.join(M.ROOT, "plugin/build/OsLimiter_artefacts/Release/VST3/os-limiter.vst3")
SHOOTOUT_CONFIG = os.path.join(M.ROOT, "shootouts", "self_test.json")
SHOOTOUT_ONLY = ["Character=0", "Character=100"]   # 100 exhausts the drive range


def built_exe(path):
    """`path`, or its Windows .exe; None if neither has been built."""
    return next((p for p in (path, path + ".exe") if os.path.exists(p)), None)


def shootout_built():
    return bool(built_exe(SHOOTOUT) and built_exe(HOST) and os.path.exists(VST3))


def run_shootout(only, out):
    subprocess.check_call([built_exe(SHOOTOUT), SHOOTOUT_CONFIG, "--fixtures", M.CORPUS, "--only", only, "--target", "-9",
                           "--out", str(out)], cwd=M.ROOT, stdout=subprocess.DEVNULL)
