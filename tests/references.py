"""What the stored render references (fixtures/reference) were made from: shared by the tests and by
tools/regen_fixtures.py, so both render exactly the same cases.

The references were frozen from the C++ engine while it still nulled against the retired Python
reference implementation (better than -100 dB on every case). They are regression checks: a change that
moves a render needs its reason in the PR and `python tools/regen_fixtures.py references`.
"""
import glob
import json
import os

import numpy as np
import soundfile as sf

import measure as M
from binaries import ROOT, plugin_tool, plugin_vst3
from signals import stereo, times

REF = os.path.join(ROOT, "fixtures", "reference")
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


def load(name):
    with open(os.path.join(REF, name)) as file:
        return json.load(file)


def parity_items():
    return M.normalise(M.corpus_items(PARITY_SECONDS), M.CEILING_DB, 3.0)


def parity_render(x, sets):
    return M.render(x, sets, block=PARITY_BLOCK)


def tones():
    """Steady tones at fs/4 and fs/6 (#44), where the TP detector's parabolic interpolation does the most."""
    fs = M.FS
    t = times(1.5)
    fade = np.minimum(1.0, np.minimum(t, t[-1] - t) / 0.05)
    out = {}
    for name, hz, phase in (("fs/4", fs / 4, np.pi / 4), ("fs/6", fs / 6, 0.3), ("0.99fs/4", fs / 4 * 0.99, 1.0)):
        x = 0.5 * stereo(np.sin(2 * np.pi * hz * t + phase), np.sin(2 * np.pi * hz * t + phase + 0.2))
        out[name] = x * fade[:, None]
    return out


def tone_sets(interp):
    return ["input_gain_db=6", f"tp.interp={interp}"]


# ---- the command-line processor ---------------------------------------------------------------------

CLI_CASES = [
    ["--bits", "32"],
    ["--preset", "presets/punchy.json", "--gain", "3", "--character", "70", "--set", "smoother.type=raised_cosine"],
    ["--preset", "presets/sub_safe.json", "--ceiling", "-1", "--set", "detector.type=true_peak", "--bits", "16"],
]


def run_cli(args, folder):
    """Runs osl_process with `args`. Returns what it printed and its files: {"out", "null", "gr"}."""
    files = {name: os.path.join(folder, f"{name}.wav") for name in ("out", "null", "gr")}
    source = os.path.join(M.CORPUS, "mix_edm.wav")
    result = M.run(M.engine_tool("osl_process"), source, files["out"], *args, "--null", files["null"],
                   "--gr", files["gr"])
    return result.stdout, files


# ---- the shootout -----------------------------------------------------------------------------------

SHOOTOUT_ONLY = ["Character=0", "Character=100"]   # 100 exhausts the drive range


def shootout_folder(only):
    return os.path.join(REF, "shootout", only.replace("=", "_"))


def run_shootout(only, folder):
    """Our plugin against itself at one Character setting; reports and audio go to `folder`."""
    plugin_vst3()    # shootouts/self_test.json loads it
    M.run(plugin_tool("osl_shootout"), "shootouts/self_test.json", "--fixtures", M.CORPUS, "--only", only,
          "--target", "-9", "--out", folder)


def wav_files(folder):
    """Every WAV below `folder`, as sorted relative paths with "/"."""
    found = glob.glob(os.path.join(folder, "**", "*.wav"), recursive=True)
    return sorted(os.path.relpath(path, folder).replace(os.sep, "/") for path in found)


def describe_wav(path):
    """Format and fingerprint, as stored for each shootout file."""
    info = sf.info(str(path))
    return {"fs": info.samplerate, "subtype": info.subtype, **M.fingerprint(M.read_audio(path))}


# ---- the bench --------------------------------------------------------------------------------------

EXPECTED = os.path.join(ROOT, "fixtures", "expected")


def bench_runs():
    """name -> osl_bench arguments of the stored runs. CTest reads the same list."""
    with open(os.path.join(EXPECTED, "runs.txt")) as file:
        lines = [line.split() for line in file if line.strip() and not line.startswith("#")]
    return {name: args for name, *args in lines}


def run_bench(args, folder):
    M.run(M.engine_tool("osl_bench"), *args, "--fixtures", M.CORPUS, "--out", folder)


def assert_tables_match(got, expected, tolerance):
    """The same columns, rows and text; numbers within `tolerance` relative to max(1, |expected|)."""
    assert list(got.columns) == list(expected.columns)
    assert len(got) == len(expected)
    for name, column in expected.items():
        if column.dtype.kind != "f":
            assert list(got[name]) == list(column), name
            continue
        assert list(got[name].isna()) == list(column.isna()), name
        error = ((got[name] - column).abs() / column.abs().clip(lower=1.0)).max()     # NaN is skipped
        assert not error > tolerance, f"{name}: worst relative error {error:.3g}"
