"""The plugin binary (VST3, hosted by osl_host_render) against the C++ engine (osl_render): the plugin's
parameters must select the same engine settings.
"""
import subprocess

import numpy as np
import pytest

import measure as M
from binaries import plugin_tool, plugin_vst3

CASES = [  # plugin parameters, the same as engine settings on top of the plugin's defaults
    ([], []),
    (["Character=20"], ["character=0.2"]),
    (["Character=100"], ["character=1"]),
    (["Input=3", "Ceiling=-1"], ["input_gain_db=3", "ceiling_db=-1"]),
    (["Stereo_Link=@0.5"], ["linker.min=0", "linker.max=0"]),
    (["Stereo_Link=@1"], ["linker.min=1", "linker.max=1"]),
    (["Dev:_Release=@0.5"], ["release.type=dual"]),
    (["Dev:_Release=@1"], ["release.type=crest"]),
    (["Dev:_Smoother=@0.6666667", "Character=80"], ["smoother.type=smoothstep", "character=0.8"]),
    (["Dev:_Window=@0.3333333"], ["window.type=none"]),
    (["Dev:_Window=@1", "Character=20"], ["window.lf_path=1", "character=0.2"]),
    (["Dev:_Detector=@1"], ["detector.type=true_peak"]),                            # latency 45 samples at 48 kHz
    (["Dev:_TP_Stage=@1"], ["tp.type=softclip_os"]),                                # latency 55
    (["Dev:_Detector=@1", "Dev:_TP_Stage=@1", "Character=70"],
     ["detector.type=true_peak", "tp.type=softclip_os", "character=0.7"]),          # latency 65
]


@pytest.fixture(scope="module")
def mix():
    return M.normalise(M.corpus_items(3.0), M.CEILING_DB, 1.0)["mix_edm"][0]


@pytest.fixture
def render_plugin(mix, tmp_path):
    def render(*parameters):
        source, output = tmp_path / "in.wav", tmp_path / "out.wav"
        M.write_wav(source, mix)
        M.run(plugin_tool("osl_host_render"), plugin_vst3(), source, output, *parameters)
        return M.read_audio(output)
    return render


@pytest.mark.parametrize("parameters,sets", CASES, ids=lambda values: ",".join(values) or "default")
def test_plugin_matches_engine(parameters, sets, mix, render_plugin):
    engine = M.render(mix, M.PLUGIN_DEFAULT + sets)
    difference = render_plugin(*parameters) - engine
    null = 10 * np.log10(np.mean(difference ** 2) / np.mean(engine ** 2) + 1e-30)
    assert null < -120, f"null only {null:.1f} dB"


@pytest.mark.parametrize("parameters,change_db", [
    (["Output=-12"], -12), (["Gain_Match=@1"], -9), (["Output=-6", "Gain_Match=@1"], -15),
], ids=str)
def test_output_and_gain_match_only_change_level(parameters, change_db, render_plugin):
    reference = render_plugin("Input=9")
    output = render_plugin("Input=9", *parameters)
    assert np.max(np.abs(reference)) > 0.8
    assert np.max(np.abs(output - reference * 10 ** (change_db / 20))) < 1e-6


def test_presets_ab_state_and_output_stage():
    """plugin/tools/SelfTest.cpp, on the real processor."""
    result = subprocess.run([plugin_tool("osl_plugin_selftest")], capture_output=True, text=True, timeout=120)
    assert result.returncode == 0, result.stdout + result.stderr
