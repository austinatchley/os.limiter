"""The C++ audio readers (cpp/include/osl/offline/AudioFile.h, Flac.h) against soundfile: WAV, AIFF/AIFC and
FLAC in every subtype both support must decode to the same sample values.
"""
import os
import subprocess

import numpy as np
import pytest
import soundfile as sf

import measure as M
from binaries import engine_tool
from signals import times

SOURCE = os.path.join(M.CORPUS, "mix_edm.wav")
CASES = [  # (format, subtype, endian, rate, channels)
    ("WAV", "PCM_U8", "FILE", 48000, 2), ("WAV", "PCM_16", "FILE", 44100, 2), ("WAV", "PCM_24", "FILE", 96000, 2),
    ("WAV", "PCM_32", "FILE", 48000, 1), ("WAV", "FLOAT", "FILE", 48000, 2), ("WAV", "DOUBLE", "FILE", 48000, 2),
    ("AIFF", "PCM_S8", "FILE", 48000, 2), ("AIFF", "PCM_16", "FILE", 44100, 2), ("AIFF", "PCM_24", "FILE", 88200, 2),
    ("AIFF", "PCM_32", "FILE", 48000, 2), ("AIFF", "FLOAT", "FILE", 48000, 2), ("AIFF", "DOUBLE", "FILE", 48000, 1),
    ("AIFF", "PCM_16", "LITTLE", 48000, 2), ("AIFF", "PCM_24", "LITTLE", 48000, 2),
    ("AIFF", "PCM_32", "LITTLE", 48000, 2),
    ("FLAC", "PCM_S8", "FILE", 48000, 2), ("FLAC", "PCM_16", "FILE", 44100, 2), ("FLAC", "PCM_24", "FILE", 48000, 2),
    ("FLAC", "PCM_16", "FILE", 22050, 1), ("FLAC", "PCM_24", "FILE", 192000, 6),
]


def every_kind_of_block(rate, channels):
    """Music (every FLAC subframe type gets used), digital silence (constant subframes), a full-scale square
    (escape partitions and verbatim frames), noise, and an odd length (short last frame)."""
    music, music_rate = sf.read(SOURCE, frames=96000)
    n = int(1.5 * rate) + 37
    stretched = np.interp(np.arange(n) * music_rate / rate, np.arange(len(music)), music[:, 0])
    square = np.sign(np.sin(2 * np.pi * 997 * times(3000 / rate, rate))) * 0.999
    noise = np.random.default_rng(7)
    out = np.zeros((n, channels))
    for ch in range(channels):
        x = stretched * (0.9 - 0.1 * ch)
        x[n // 3:n // 3 + 4000] = 0.0
        x[n // 2:n // 2 + 3000] = square
        x[-5000:] = noise.uniform(-1, 1, 5000)
        out[:, ch] = x
    return out


@pytest.mark.parametrize("file_format,subtype,endian,rate,channels", CASES)
def test_reader_matches_soundfile(file_format, subtype, endian, rate, channels, tmp_path):
    source, output = tmp_path / f"in.{file_format.lower()}", tmp_path / "out.wav"
    sf.write(source, every_kind_of_block(rate, channels), rate, format=file_format, subtype=subtype, endian=endian)
    M.run(engine_tool("osl_convert"), source, output)
    assert sf.info(output).samplerate == rate
    # exact, in 32-bit float: what the tools hold
    np.testing.assert_array_equal(M.read_audio(output), M.read_audio(source).astype(np.float32))


def test_process_reads_flac_like_wav(tmp_path):
    music, rate = sf.read(SOURCE, frames=96000)
    outputs = []
    for extension in ("wav", "flac"):
        source, output = tmp_path / f"in.{extension}", tmp_path / f"{extension}_out.wav"
        sf.write(source, music, rate, subtype="PCM_24")
        M.run(engine_tool("osl_process"), source, output, "--gain", 6)
        outputs.append(M.read_audio(output))
    np.testing.assert_array_equal(*outputs)


def test_unsupported_file_is_an_error(tmp_path):
    ogg = tmp_path / "x.ogg"
    ogg.write_bytes(b"OggS" + bytes(100))
    result = subprocess.run([engine_tool("osl_convert"), ogg, tmp_path / "out.wav"], capture_output=True, text=True)
    assert result.returncode == 2
    assert "not WAV, AIFF or FLAC" in result.stderr
