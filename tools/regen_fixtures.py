"""Regenerate the stored test references from the C++ tools, after an intended change.

    python tools/regen_fixtures.py references   # fixtures/reference: renders (parity, CLI, shootout)
    python tools/regen_fixtures.py expected     # fixtures/expected/{ofat,preset_iso}: osl_bench results
    python tools/regen_fixtures.py analysis     # fixtures/analysis/expected.json: osl_analyze on the stored clips
    python tools/regen_fixtures.py cpu          # fixtures/expected/cpu.json: osl_cpubench

Build first (cmake --build cpp/build; the shootout also needs the plugin build). The corpus
(fixtures/corpus) and the analysis clips are frozen inputs and are not regenerated. A changed
reference changes what the tests accept: say why in the PR, with the measurements.
"""
import argparse
import glob
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

import numpy as np
import soundfile as sf

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tests"))
import measure as M  # noqa: E402
import references as R  # noqa: E402

BUILD = os.path.join(ROOT, "cpp", "build")


def _render_file(x, sets, fs=M.FS, block=R.PARITY_BLOCK):
    with tempfile.TemporaryDirectory() as d:
        fi, fo = os.path.join(d, "in.wav"), os.path.join(d, "out.wav")
        sf.write(fi, x.astype(np.float32), fs, subtype="FLOAT")
        subprocess.run([M.RENDER, fi, fo, "--block", str(block), *sets], check=True, capture_output=True)
        return sf.read(fo, always_2d=True)[0]


def references():
    os.makedirs(R.REF, exist_ok=True)
    items = R.parity_items()
    parity = {"_doc": __doc__.splitlines()[0], "signals": R.SIGNALS, "cases": {}, "tones": {}}
    for sets in R.COMBOS:
        parity["cases"][R.combo_id(sets)] = {s: M.fingerprint(_render_file(items[s][0], sets)) for s in R.SIGNALS}
    for interp in (1, 0):
        parity["tones"][str(interp)] = {tid: M.fingerprint(_render_file(x, R.tone_sets(interp)))
                                        for tid, x in R.tones().items()}
    json.dump(parity, open(os.path.join(R.REF, "parity.json"), "w"))

    cli = {}
    with tempfile.TemporaryDirectory() as d:
        for args in R.CLI_CASES:
            o, n, g = (os.path.join(d, f"{k}.wav") for k in ("out", "null", "gr"))
            r = subprocess.run([M.PROCESS, R.CLI_SRC, o, *args, "--null", n, "--gr", g], cwd=ROOT,
                               capture_output=True, text=True, check=True)
            cli[" ".join(args)] = {"stdout": r.stdout, "subtype": sf.info(o).subtype,
                                   **{k: M.fingerprint(sf.read(p, always_2d=True)[0]) for k, p in
                                      (("out", o), ("null", n), ("gr", g))}}
    json.dump(cli, open(os.path.join(R.REF, "cli.json"), "w"))

    for only in R.SHOOTOUT_ONLY:
        dst = os.path.join(R.REF, "shootout", only.replace("=", "_"))
        shutil.rmtree(dst, ignore_errors=True)
        with tempfile.TemporaryDirectory() as d:
            R.run_shootout(only, d)
            os.makedirs(dst)
            for f in ("shootout.md", "shootout.csv"):
                shutil.copy(os.path.join(d, f), dst)
            wavs = {}
            for f in sorted(glob.glob(os.path.join(d, "**", "*.wav"), recursive=True)):
                y, fs = sf.read(f, always_2d=True)
                wavs[os.path.relpath(f, d)] = {"fs": fs, "subtype": sf.info(f).subtype, **M.fingerprint(y)}
            json.dump(wavs, open(os.path.join(dst, "wavs.json"), "w"))
    print("wrote", R.REF)


# Keep in step with the bench tests in cpp/CMakeLists.txt.
EXPECTED_RUNS = {
    "preset_iso": ["preset", "presets/recommended.json", "presets/punchy.json", "presets/sub_safe.json",
                   "presets/classic.json", "presets/al1_style.json", "--iso"],
    "ofat": ["ofat", "--only", "mix_edm,src_kick,src_bass,probe_sub41"],
}


def expected():
    for tag, args in EXPECTED_RUNS.items():
        d = os.path.join(ROOT, "fixtures", "expected", tag)
        shutil.rmtree(d, ignore_errors=True)
        subprocess.check_call([os.path.join(BUILD, "osl_bench"), *args, "--fixtures", "fixtures/corpus", "--out", d],
                              cwd=ROOT)
        for f in os.listdir(d):
            if not re.match(r"(results|leaderboard)_", f):
                p = os.path.join(d, f)
                shutil.rmtree(p) if os.path.isdir(p) else os.remove(p)
        print("expected outputs in", d)


def analysis():
    d = os.path.join(ROOT, "fixtures", "analysis")
    p = os.path.join(d, "expected.json")
    man = json.load(open(p))
    out = subprocess.check_output([os.path.join(BUILD, "osl_analyze"), "--dump", d], text=True)
    vals = {}
    for line in out.splitlines():
        case, key, v = line.split()
        vals.setdefault(case, {})[key] = None if v.lower() == "nan" else float(v)
    for case, c in man["cases"].items():
        c["expected"] = {k: vals[case][k] for k in c["expected"]}
    man["_doc"] = "inputs frozen; values from python tools/regen_fixtures.py analysis; checked by osl_analyze --check"
    json.dump(man, open(p, "w"), indent=1)
    print("wrote", p)


def cpu():
    subprocess.check_call([os.path.join(BUILD, "osl_cpubench"), "--write", "fixtures/expected/cpu.json"], cwd=ROOT)


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("what", choices=["references", "expected", "analysis", "cpu"])
    {"references": references, "expected": expected, "analysis": analysis, "cpu": cpu}[ap.parse_args().what]()
