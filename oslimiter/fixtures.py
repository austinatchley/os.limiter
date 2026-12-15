"""Fixed test fixtures exported from the Python reference, so the C++ tools can be checked
without Python (and without reproducing numpy's random generator).

  python -m oslimiter.fixtures corpus     # fixtures/corpus: synth_items() as 24-bit WAV + manifest.json
  python -m oslimiter.fixtures expected   # fixtures/expected: Python bench results on that corpus
                                         # (--f32: float32 audio I/O like the C++ engine)

Corpus WAVs are peak-normalised to -1 dBFS (bench.normalise rescales anyway, so the scale is
irrelevant); 24-bit keeps quantisation below the probe metrics' range.
"""
import argparse
import json
import os
import subprocess
import sys

import numpy as np
import soundfile as sf

from . import corpus as C

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CORPUS = os.path.join(ROOT, "fixtures", "corpus")
EXPECTED = os.path.join(ROOT, "fixtures", "expected")


def export_corpus(out=CORPUS, dur=8.0, seed=7):
    os.makedirs(out, exist_ok=True)
    items = C.synth_items(dur=dur, seed=seed)
    man = {"fs": C.FS, "dur": dur, "seed": seed, "source": "oslimiter.corpus.synth_items", "items": {}}
    for name, (x, meta) in items.items():
        x = x * (10 ** (-1 / 20) / np.abs(x).max())
        sf.write(os.path.join(out, name + ".wav"), x, C.FS, subtype="PCM_24")
        m = {"kind": meta["kind"], "file": name + ".wav"}
        if meta.get("onsets") is not None:
            m["onsets"] = [int(v) for v in meta["onsets"]]
        if meta.get("probes"):
            m["probes"] = {k: [float(f), float(r)] for k, (f, r) in meta["probes"].items()}
        man["items"][name] = m
    with open(os.path.join(out, "manifest.json"), "w") as f:
        json.dump(man, f, indent=1)
    print(f"wrote {len(items)} items to {out}")


# Python bench runs whose outputs the C++ bench must reproduce (tests/test_bench.py)
EXPECTED_RUNS = {
    "preset_iso": ["preset", "presets/recommended.json", "presets/punchy.json", "presets/sub_safe.json",
                   "presets/classic.json", "presets/al1_style.json", "--iso"],
    "ofat": ["ofat", "--only", "mix_edm,src_kick,src_bass,probe_sub41"],
}


def export_expected(out=EXPECTED):
    os.makedirs(out, exist_ok=True)
    for tag, args in EXPECTED_RUNS.items():
        d = os.path.join(out, tag)
        subprocess.check_call([sys.executable, "-m", "oslimiter.bench", *args, "--fixtures", CORPUS, "--f32", "--out", d], cwd=ROOT)
        print("expected outputs in", d)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("what", choices=["corpus", "expected"])
    a = ap.parse_args()
    export_corpus() if a.what == "corpus" else export_expected()


if __name__ == "__main__":
    main()
