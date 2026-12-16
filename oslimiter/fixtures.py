"""Fixed test fixtures exported from the Python reference, so the C++ tools can be checked
without Python (and without reproducing numpy's random generator).

  python -m oslimiter.fixtures corpus     # fixtures/corpus: synth_items() as 24-bit WAV + manifest.json
  python -m oslimiter.fixtures expected   # fixtures/expected: Python bench results on that corpus
                                         # (--f32: float32 audio I/O like the C++ engine)
  python -m oslimiter.fixtures analysis   # fixtures/analysis: limiter in/out/GR clips (24-bit FLAC) and
                                         # Python's analysis metrics on them, for `osl_analyze --check`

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


ANALYSIS = os.path.join(ROOT, "fixtures", "analysis")
# (case, corpus item, chain config): each exercises a different part of oslimiter.analysis.measure
ANALYSIS_CASES = [
    ("mix_edm", "mix_edm", {}),                                              # loudness, TP, gain modulation
    ("kick_char0", "src_kick", {"character": 0.0}),                          # punch at given onsets
    ("hats_dual_mono", "src_hats", {"linker": {"type": "dual_mono"}}),       # image wander, HF
    ("sub41", "probe_sub41", {}),                                            # sub_h3 probe
    ("smpte_softclip", "probe_smpte", {"tp": {"type": "softclip_os"}}),      # smpte_imd probe, TP-stage GR
]
ANALYSIS_SECONDS = 3.0
GR_SCALE = 64.0     # GR traces are dB; stored as dB / GR_SCALE so they fit 24-bit PCM


def export_analysis(out=ANALYSIS):
    """Inputs and expected outputs of oslimiter.analysis.measure, independent of the limiter engine:
    the C++ side only reads the files and measures. Values are computed on the data as decoded from
    the FLAC files, so both sides measure identical samples."""
    from types import SimpleNamespace

    from .analysis import measure
    from .core import Chain
    os.makedirs(out, exist_ok=True)
    items = C.normalise(C.load_fixtures(CORPUS))
    n = int(ANALYSIS_SECONDS * C.FS)
    man = {"_doc": "python -m oslimiter.fixtures analysis; checked by osl_analyze --check fixtures/analysis",
           "fs": C.FS, "gr_scale": GR_SCALE, "cases": {}}
    for case, item, cfg in ANALYSIS_CASES:
        x, meta = items[item]
        y, ctx = Chain(cfg).process(x[:n], C.FS, return_ctx=True)
        d = os.path.join(out, case)
        os.makedirs(d, exist_ok=True)
        files = {"x": ctx.x, "y": y, "gr": ctx.sig["gr"].T / GR_SCALE, "tpgr": ctx.sig["tp_gr"] / GR_SCALE}
        rd = {}
        for k, v in files.items():
            p = os.path.join(d, k + ".flac")
            sf.write(p, np.clip(v, -1, 1 - 2 ** -23), C.FS, subtype="PCM_24", format="FLAC")
            rd[k] = sf.read(p, always_2d=True)[0]
        args = {"latency": int(ctx.latency)}
        m = {}
        if meta.get("onsets") is not None:
            m["onsets"] = [int(o) for o in meta["onsets"] if o < n]
            args["onsets"] = m["onsets"]
        if meta.get("probes"):
            m["probes"] = meta["probes"]
            args["probes"] = {k: [float(f), float(r)] for k, (f, r) in meta["probes"].items()}
        pctx = SimpleNamespace(sig={"gr": rd["gr"].T * GR_SCALE, "tp_gr": rd["tpgr"][:, 0] * GR_SCALE, "cpu_s": 1.0},
                               latency=ctx.latency)
        res = measure(rd["x"], rd["y"], pctx, C.FS, m)
        # NaN (e.g. punch with no onsets in the clip) is stored as null: JSON has no NaN
        res = {k: (None if np.isnan(v) else float(v)) for k, v in res.items() if k != "rt_factor"}
        man["cases"][case] = {"item": item, "config": cfg, "args": args, "expected": res}
    with open(os.path.join(out, "expected.json"), "w") as f:
        json.dump(man, f, indent=1)
    size = sum(os.path.getsize(os.path.join(dp, fn)) for dp, _, fs in os.walk(out) for fn in fs)
    print(f"wrote {len(ANALYSIS_CASES)} cases to {out} ({size / 1e6:.1f} MB)")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("what", choices=["corpus", "expected", "analysis"])
    a = ap.parse_args()
    {"corpus": export_corpus, "expected": export_expected, "analysis": export_analysis}[a.what]()


if __name__ == "__main__":
    main()
