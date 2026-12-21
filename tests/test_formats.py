"""C++ audio readers (cpp/include/osl/Wav.h) vs soundfile: WAV, AIFF/AIFC and FLAC in every subtype
both support must decode to the same sample values. osl_convert reads a file and writes float32 WAV.
Run: python -m pytest tests/test_formats.py -q   (needs cpp/build/osl_convert: cmake --build cpp/build)
"""
import os
import subprocess

import numpy as np
import pytest
import soundfile as sf

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.join(ROOT, "cpp", "build", "osl_convert")
PROC = os.path.join(ROOT, "cpp", "build", "osl_process")
SRC = os.path.join(ROOT, "fixtures", "corpus", "mix_edm.wav")

CASES = [  # (format, subtype, endian, rate, channels)
    ("WAV", "PCM_U8", "FILE", 48000, 2), ("WAV", "PCM_16", "FILE", 44100, 2), ("WAV", "PCM_24", "FILE", 96000, 2),
    ("WAV", "PCM_32", "FILE", 48000, 1), ("WAV", "FLOAT", "FILE", 48000, 2), ("WAV", "DOUBLE", "FILE", 48000, 2),
    ("AIFF", "PCM_S8", "FILE", 48000, 2), ("AIFF", "PCM_16", "FILE", 44100, 2), ("AIFF", "PCM_24", "FILE", 88200, 2),
    ("AIFF", "PCM_32", "FILE", 48000, 2), ("AIFF", "FLOAT", "FILE", 48000, 2), ("AIFF", "DOUBLE", "FILE", 48000, 1),
    ("AIFF", "PCM_16", "LITTLE", 48000, 2), ("AIFF", "PCM_24", "LITTLE", 48000, 2), ("AIFF", "PCM_32", "LITTLE", 48000, 2),
    ("FLAC", "PCM_S8", "FILE", 48000, 2), ("FLAC", "PCM_16", "FILE", 44100, 2), ("FLAC", "PCM_24", "FILE", 48000, 2),
    ("FLAC", "PCM_16", "FILE", 22050, 1), ("FLAC", "PCM_24", "FILE", 192000, 6),
]
EXT = {"WAV": "wav", "AIFF": "aiff", "FLAC": "flac"}


def _signal(rate, ch):
    """Music (every subframe type gets used), digital silence (constant subframes), a full-scale
    square (escape partitions and verbatim frames), noise, and an odd length (short last frame)."""
    x, fs = sf.read(SRC, frames=96000)
    rng = np.random.default_rng(7)
    n = int(1.5 * rate) + 37
    t = np.arange(n) / rate
    mus = np.interp(np.arange(n) * fs / rate, np.arange(len(x)), x[:, 0])
    out = np.zeros((n, ch))
    for c in range(ch):
        seg = mus * (0.9 - 0.1 * c)
        seg[n // 3: n // 3 + 4000] = 0.0
        seg[n // 2: n // 2 + 3000] = np.sign(np.sin(2 * np.pi * 997 * t[: 3000])) * 0.999
        seg[-5000:] = rng.uniform(-1, 1, 5000)
        out[:, c] = seg
    return out


@pytest.mark.skipif(not os.path.exists(BIN), reason="build cpp/build/osl_convert first")
@pytest.mark.parametrize("fmt,sub,endian,rate,ch", CASES, ids=lambda v: str(v))
def test_reader_matches_soundfile(fmt, sub, endian, rate, ch, tmp_path):
    src = str(tmp_path / f"in.{EXT[fmt]}")
    sf.write(src, _signal(rate, ch), rate, format=fmt, subtype=sub, endian=endian)
    ref, rfs = sf.read(src, always_2d=True)                        # float64, as tests/measure.py reads
    out = str(tmp_path / "out.wav")
    subprocess.run([BIN, src, out], check=True, capture_output=True)
    got, gfs = sf.read(out, always_2d=True, dtype="float32")
    assert gfs == rfs and got.shape == ref.shape
    np.testing.assert_array_equal(got, ref.astype(np.float32))     # exact: the tools hold float32


@pytest.mark.skipif(not os.path.exists(PROC), reason="build cpp/build/osl_process first")
def test_process_reads_flac_like_wav(tmp_path):
    """osl_process gives the same output from a FLAC copy as from the WAV it was made from."""
    x, fs = sf.read(SRC, frames=96000)
    w, f = str(tmp_path / "in.wav"), str(tmp_path / "in.flac")
    sf.write(w, x, fs, subtype="PCM_24"); sf.write(f, x, fs, subtype="PCM_24")
    outs = []
    for i, src in enumerate((w, f)):
        o = str(tmp_path / f"out{i}.wav")
        subprocess.run([PROC, src, o, "--gain", "6"], cwd=ROOT, check=True, capture_output=True)
        outs.append(sf.read(o, dtype="float32")[0])
    np.testing.assert_array_equal(outs[0], outs[1])


def test_unsupported_file_is_an_error(tmp_path):
    if not os.path.exists(BIN):
        pytest.skip("build cpp/build/osl_convert first")
    p = tmp_path / "x.ogg"
    p.write_bytes(b"OggS" + bytes(100))
    r = subprocess.run([BIN, str(p), str(tmp_path / "o.wav")], capture_output=True, text=True)
    assert r.returncode == 2 and "not WAV, AIFF or FLAC" in r.stderr
