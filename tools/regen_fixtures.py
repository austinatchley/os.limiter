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
import json
import os
import shutil
import sys
import tempfile

import soundfile as sf

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tests"))
import measure as M  # noqa: E402
import references as R  # noqa: E402
from binaries import engine_tool  # noqa: E402


def write_json(path, data, **options):
    with open(path, "w") as file:
        json.dump(data, file, **options)
    print("wrote", path)


def parity():
    items = R.parity_items()
    cases = {R.combo_id(sets): {name: M.fingerprint(R.parity_render(items[name][0], sets)) for name in R.SIGNALS}
             for sets in R.COMBOS}
    tones = {str(interp): {name: M.fingerprint(R.parity_render(x, R.tone_sets(interp)))
                           for name, x in R.tones().items()} for interp in (1, 0)}
    write_json(os.path.join(R.REF, "parity.json"),
               {"_doc": __doc__.splitlines()[0], "signals": R.SIGNALS, "cases": cases, "tones": tones})


def cli():
    cases = {}
    for args in R.CLI_CASES:
        with tempfile.TemporaryDirectory() as folder:
            printed, files = R.run_cli(args, folder)
            cases[" ".join(args)] = {"stdout": printed, "subtype": sf.info(files["out"]).subtype,
                                     **{name: M.fingerprint(M.read_audio(path)) for name, path in files.items()}}
    write_json(os.path.join(R.REF, "cli.json"), cases)


def shootout():
    for only in R.SHOOTOUT_ONLY:
        stored = R.shootout_folder(only)
        with tempfile.TemporaryDirectory() as folder:
            R.run_shootout(only, folder)
            os.makedirs(stored, exist_ok=True)
            for report in ("shootout.md", "shootout.csv"):
                shutil.copy(os.path.join(folder, report), stored)
            wavs = {name: R.describe_wav(os.path.join(folder, name)) for name in R.wav_files(folder)}
            write_json(os.path.join(stored, "wavs.json"), wavs)


def references():
    os.makedirs(R.REF, exist_ok=True)
    parity()
    cli()
    shootout()


def expected():
    for name, args in R.bench_runs().items():
        stored = os.path.join(R.EXPECTED, name)
        with tempfile.TemporaryDirectory() as folder:
            R.run_bench(args, folder)
            os.makedirs(stored, exist_ok=True)
            for file in (f"results_{args[0]}.csv", f"leaderboard_{args[0]}.md"):
                shutil.copy(os.path.join(folder, file), stored)
        print("wrote", stored)


def analysis():
    folder = os.path.join(ROOT, "fixtures", "analysis")
    path = os.path.join(folder, "expected.json")
    with open(path) as file:
        manifest = json.load(file)
    values = {}
    for line in M.run(engine_tool("osl_analyze"), "--dump", folder).stdout.splitlines():
        case, metric, value = line.split()
        values[case, metric] = None if value.lower() == "nan" else float(value)
    for case, entry in manifest["cases"].items():
        entry["expected"] = {metric: values[case, metric] for metric in entry["expected"]}
    manifest["_doc"] = "inputs frozen; values from python tools/regen_fixtures.py analysis; " \
                       "checked by osl_analyze --check"
    write_json(path, manifest, indent=1)


def cpu():
    print(M.run(engine_tool("osl_cpubench"), "--write", "fixtures/expected/cpu.json").stdout)


if __name__ == "__main__":
    commands = {"references": references, "expected": expected, "analysis": analysis, "cpu": cpu}
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("what", choices=commands)
    commands[parser.parse_args().what]()
