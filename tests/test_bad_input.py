"""The command-line tools reject bad input: a non-zero exit and a message, never a silent default.
A misspelled setting that is quietly ignored would let a test pass while testing nothing.
"""
import json
import os
import subprocess

import numpy as np
import pytest
import soundfile as sf

import measure as M
from binaries import ROOT, engine_tool

SOURCE = os.path.join(M.CORPUS, "src_kick.wav")


def error_from(tool, *args):
    """The tool's error message. The timeout catches a tool that hangs instead of failing."""
    result = subprocess.run([engine_tool(tool), *map(str, args)], cwd=ROOT, capture_output=True, text=True, timeout=30)
    assert result.returncode == 2, result.stdout + result.stderr
    return result.stderr


@pytest.mark.parametrize("args,message", [
    (["tp.gaurd_db=6"], "unknown parameter tp.gaurd_db"),
    (["charcter=1"], "unknown key charcter"),
    (["smother.type=none"], "unknown slot smother"),
    (["character=half"], "not a number"),
    (["--block", "0"], "block size"),
    (["--block", "abc"], "not a number"),
    (["--block"], "missing value for --block"),
])
def test_render_rejects_bad_setting(args, message, tmp_path):
    assert message in error_from("osl_render", SOURCE, tmp_path / "out.wav", *args)


@pytest.mark.parametrize("preset,message", [
    ({"charcter": 1}, "unknown key charcter"),
    ({"smother": {"type": "none"}}, "unknown slot smother"),
    ({"smoother": {"ordr": 3}}, "unknown parameter smoother.ordr"),
    ({"character": "1"}, "expected a number"),
])
def test_process_rejects_bad_preset(preset, message, tmp_path):
    path = tmp_path / "preset.json"
    path.write_text(json.dumps(preset))
    assert message in error_from("osl_process", SOURCE, tmp_path / "out.wav", "--preset", path)


def test_process_rejects_dither_for_float(tmp_path):
    assert "--dither needs" in error_from("osl_process", SOURCE, tmp_path / "out.wav", "--bits", 32, "--dither")


def test_bench_rejects_unknown_grid_slot(tmp_path):
    grid = tmp_path / "grid.json"
    grid.write_text(json.dumps({"smother": ["none"], "release": ["dual"]}))
    assert "unknown slot smother" in error_from("osl_bench", "grid", "--grid", grid, "--out", tmp_path / "out")


def test_meter_rejects_missing_file(tmp_path):
    assert "cannot open" in error_from("osl_meter", tmp_path / "missing.wav")


def test_meter_reads_pcm_like_float(tmp_path):
    """It used to read every file as 32-bit float: a 16-bit WAV measured +770 dBTP."""
    x = np.round(M.load_fixtures()["src_kick"][0] * 2 ** 14) / 2 ** 15       # exact in 16 bits
    readings = []
    for subtype in ("PCM_16", "FLOAT"):
        path = tmp_path / f"{subtype}.wav"
        sf.write(path, x, M.FS, subtype=subtype)
        readings.append(M.run(engine_tool("osl_meter"), path).stdout)
    assert readings[0] == readings[1]
