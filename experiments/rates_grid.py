"""Issue #21: the plugin's default chain (C++ engine, osl_render) at several sample rates.

For each rate, the normalised fixture corpus is resampled from 48 kHz and rendered over Input x
Character. Reports per rate: the worst 16x true peak, the worst *sample* peak (would a sample-peak
backstop clip after the TP stage ever engage?), and the realtime factor of the default chain and of
the chain without a TP stage (the TP stage's CPU share).

  python experiments/rates_grid.py [--rates 44100,48000,88200,96000,176400,192000] [--gains 0,6,12,18,24]
                                   [--set tp.type=... ...] [--out rates.json]
Build cpp/ first.
"""
import argparse
import json
import os
import re
import subprocess
import sys
import tempfile
from concurrent.futures import ProcessPoolExecutor
from fractions import Fraction

import numpy as np
import soundfile as sf
from scipy import signal

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)
from oslimiter import corpus as C                        # noqa: E402
from oslimiter.analysis import true_peak_ref_db, lufs_i  # noqa: E402

RENDER = os.path.join(ROOT, "cpp", "build", "osl_render")
DEFAULT = ["detector.type=bass_aware", "linker.type=correlation", "linker.min=0.5", "linker.max=1.0",
           "smoother.type=cascade", "smoother.order=3", "release.type=one_pole", "window.type=lf_tracked",
           "tp.type=lookahead_hann"]
CEIL = -0.6


def render(src, dst, args):
    r = subprocess.run([RENDER, src, dst, *args], check=True, capture_output=True, text=True)
    m = re.search(r"realtime x([0-9.]+)", r.stdout + r.stderr)
    return float(m.group(1)) if m else float("nan")


def job(a):
    tmp, name, fs, g, ch, extra = a
    src = os.path.join(tmp, f"{name}_{fs}.wav")
    dst = os.path.join(tmp, f"{name}_{fs}_{g}_{ch}_out.wav")
    rt = render(src, dst, [f"input_gain_db={g}", f"character={ch}", *DEFAULT, *extra])
    y, _ = sf.read(dst)
    os.remove(dst)
    return dict(signal=name, fs=fs, gain=g, character=ch, tp16=true_peak_ref_db(y),
                sample_peak=float(20 * np.log10(max(np.abs(y).max(), 1e-12))), lufs=lufs_i(y, fs), rt=rt)


def cpu(tmp, fs, extra, reps=3):
    """Realtime factor on the longest mix, best of reps."""
    src = os.path.join(tmp, f"mix_edm_{fs}.wav")
    out = {}
    for lbl, e in (("default", extra), ("tp_none", [*extra, "tp.type=none"])):
        out[lbl] = max(render(src, os.path.join(tmp, f"cpu_{fs}.wav"), ["input_gain_db=12", *DEFAULT, *e])
                       for _ in range(reps))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--rates", default="44100,48000,88200,96000,176400,192000")
    ap.add_argument("--gains", default="0,6,12,18,24")
    ap.add_argument("--chars", default="0,0.5,1")
    ap.add_argument("--set", action="append", default=[])
    ap.add_argument("--out", default="rates.json")
    ap.add_argument("--jobs", type=int, default=4)
    ap.add_argument("--no-cpu", action="store_true", help="skip the CPU timing (use when the machine is busy)")
    a = ap.parse_args()
    tmp = tempfile.mkdtemp()
    items = C.normalise(C.load_fixtures(os.path.join(ROOT, "fixtures", "corpus")))
    rates = [int(r) for r in a.rates.split(",")]
    for n, (x, m) in items.items():
        for fs in rates:
            fr = Fraction(fs, C.FS)
            y = x if fs == C.FS else signal.resample_poly(x, fr.numerator, fr.denominator, axis=0)
            sf.write(os.path.join(tmp, f"{n}_{fs}.wav"), y.astype(np.float32), fs, subtype="FLOAT")
    jobs = [(tmp, n, fs, float(g), float(c), a.set) for n in items for fs in rates
            for g in a.gains.split(",") for c in a.chars.split(",")]
    with ProcessPoolExecutor(a.jobs) as ex:
        res = list(ex.map(job, jobs, chunksize=4))
    nan = {"default": float("nan"), "tp_none": float("nan")}
    cpus = {fs: (nan if a.no_cpu else cpu(tmp, fs, a.set)) for fs in rates}
    json.dump({"rows": res, "cpu": cpus}, open(a.out, "w"), indent=0)
    print("| rate | worst 16x TP | margin to ceiling | worst sample peak | sample peaks over ceiling "
          "| rt default | rt without TP | TP share of CPU |")
    print("|---|---|---|---|---|---|---|---|")
    for fs in rates:
        r = [t for t in res if t["fs"] == fs]
        tp = max(t["tp16"] for t in r)
        sp = max(t["sample_peak"] for t in r)
        over = sum(t["sample_peak"] > CEIL for t in r)
        c = cpus[fs]
        share = 1 - c["default"] / c["tp_none"]
        print(f"| {fs} | {tp:+.3f} | {CEIL - tp:.3f} dB | {sp:+.3f} | {over}/{len(r)} | x{c['default']:.0f} "
              f"| x{c['tp_none']:.0f} | {share:.0%} |")


if __name__ == "__main__":
    main()
