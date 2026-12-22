"""Ceiling and loudness of the plugin default chain at every sample rate, on the C++ engine (osl_render).

The normalised corpus is resampled to each rate and rendered over Input x Character for each variant;
reports the worst 16x true peak, points over the ceiling, loudness against the first variant, and the
realtime factor on mix_edm at +12 dB.
  python tools/rates_grid.py [--rates 44100,48000] [--variant name=k=v,k=v ...]
  e.g. python tools/rates_grid.py --variant shipped= --variant per_rate=tp.fir=1
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from fractions import Fraction

import numpy as np
import soundfile as sf
from scipy import signal

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tests"))
import measure as M  # noqa: E402

PLUGIN_DEFAULT = ["detector.type=bass_aware", "linker.type=correlation", "linker.min=0.5", "linker.max=1.0",
                  "smoother.type=cascade", "smoother.order=3", "release.type=one_pole",
                  "window.type=lf_tracked"]   # PluginProcessor::buildConfig
CEILING = -0.6


def render(src, sets):
    with tempfile.TemporaryDirectory() as d:
        out = os.path.join(d, "y.wav")
        r = subprocess.run([M.RENDER, src, out, *PLUGIN_DEFAULT, *sets], check=True, capture_output=True, text=True)
        y, fs = sf.read(out, always_2d=True)
    rt = float(re.search(r"realtime x(\d+)", r.stderr).group(1))
    return y, fs, rt


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--rates", default="44100,48000,88200,96000,176400,192000")
    ap.add_argument("--gains", default="0,6,12,18,24")
    ap.add_argument("--chars", default="0,0.5,1")
    ap.add_argument("--variant", action="append", default=[])
    a = ap.parse_args()
    variants = [(v.split("=", 1)[0], [s for s in v.split("=", 1)[1].split(",") if s]) for v in a.variant] or [("default", [])]
    items = M.normalise(M.load_fixtures())
    with tempfile.TemporaryDirectory() as d:
        print("| rate | variant | worst 16x TP | over | loudness vs first: mean / worst | realtime (mix_edm +12) |")
        print("|---|---|---|---|---|---|")
        for fs in [int(r) for r in a.rates.split(",")]:
            fr = Fraction(fs, M.FS)
            srcs = {}
            for name, (x, _) in items.items():
                y = x if fs == M.FS else signal.resample_poly(x, fr.numerator, fr.denominator, axis=0)
                srcs[name] = os.path.join(d, f"{name}_{fs}.wav")
                sf.write(srcs[name], y.astype(np.float32), fs, subtype="FLOAT")
            jobs = [(n, g, c) for n in srcs for g in a.gains.split(",") for c in a.chars.split(",")]
            first = None
            for vname, sets in variants:
                def one(j):
                    n, g, c = j
                    y, _, _ = render(srcs[n], [*sets, f"input_gain_db={g}", f"character={c}"])
                    return M.true_peak_ref_db(y), M.lufs_i(y, fs)
                with ThreadPoolExecutor(os.cpu_count()) as ex:
                    res = list(ex.map(one, jobs))
                tp = np.array([r[0] for r in res]); lu = np.array([r[1] for r in res])
                rt = max(render(srcs["mix_edm"], [*sets, "input_gain_db=12"])[2] for _ in range(3))
                if first is None:
                    first, dl = lu, ""
                else:
                    dd = lu - first
                    dl = f"{dd.mean():+.4f} / {dd[np.argmax(np.abs(dd))]:+.4f} LU"
                print(f"| {fs} | {vname} | {tp.max():+.3f} | {int((tp > CEILING).sum())}/{len(tp)} | {dl} | x{rt:.0f} |",
                      flush=True)


if __name__ == "__main__":
    main()
