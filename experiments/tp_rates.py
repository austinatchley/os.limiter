"""Issue #21: TP detector oversampling chosen by sample rate (4x / 2x / none), in the Python reference.

Renders the plugin default chain with the shipped lookahead_hann stage and with lookahead_hann_rate
(experiments/issue21.py) on the normalised corpus resampled to each rate, over Input x Character,
and reports the worst 16x true peak and the detector's multiply-accumulates per input sample.
  python experiments/tp_rates.py [--rates 88200,96000,176400,192000] [--gains 0,12,24] [--chars 0,0.5,1]
"""
import argparse
import json
import os
import sys
from concurrent.futures import ProcessPoolExecutor
from fractions import Fraction

import numpy as np
from scipy import signal

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import issue21 as E                                       # noqa: E402  (registers the variant)
from oslimiter import corpus as C                         # noqa: E402
from oslimiter.analysis import lufs_i, true_peak_ref_db   # noqa: E402
from oslimiter.core import Chain, merge_config            # noqa: E402

ITEMS = None


def job(a):
    name, fs, g, ch, tp = a
    x = ITEMS[(name, fs)]
    cfg = merge_config(E.DEFAULT, {"character": ch, "input_gain_db": g, "tp": {"type": tp}})
    y = Chain(cfg).process(x, fs).astype(np.float32).astype(np.float64)
    return dict(signal=name, fs=fs, gain=g, character=ch, tp=tp, tp16=true_peak_ref_db(y), lufs=lufs_i(y, fs))


def init(items):
    global ITEMS
    ITEMS = items


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--rates", default="88200,96000,176400,192000")
    ap.add_argument("--gains", default="0,12,24")
    ap.add_argument("--chars", default="0,0.5,1")
    ap.add_argument("--out", default="tp_rates.json")
    a = ap.parse_args()
    base = C.normalise(C.load_fixtures(os.path.join(E.ROOT, "fixtures", "corpus")))
    rates = [int(r) for r in a.rates.split(",")]
    items = {}
    for n, (x, m) in base.items():
        for fs in rates:
            fr = Fraction(fs, C.FS)
            items[(n, fs)] = signal.resample_poly(x, fr.numerator, fr.denominator, axis=0)
    jobs = [(n, fs, float(g), float(c), tp) for n in base for fs in rates for g in a.gains.split(",")
            for c in a.chars.split(",") for tp in ("lookahead_hann", "lookahead_hann_rate")]
    with ProcessPoolExecutor(4, initializer=init, initargs=(items,)) as ex:
        res = list(ex.map(job, jobs, chunksize=2))
    json.dump(res, open(a.out, "w"))
    print("| rate | detector | MACs per sample | worst 16x TP | over -0.6 | LUFS vs 4x: mean / worst |")
    print("|---|---|---|---|---|---|")
    key = lambda t: (t["signal"], t["fs"], t["gain"], t["character"])  # noqa: E731
    ref = {key(t): t["lufs"] for t in res if t["tp"] == "lookahead_hann"}
    for fs in rates:
        for tp in ("lookahead_hann", "lookahead_hann_rate"):
            r = [t for t in res if t["fs"] == fs and t["tp"] == tp]
            h, os_, _ = E.rate_fir(fs) if tp.endswith("rate") else E.rate_fir(48000)
            d = np.array([t["lufs"] - ref[key(t)] for t in r])
            print(f"| {fs} | {os_}x, {len(h)} taps | {2 * len(h)} | {max(t['tp16'] for t in r):+.3f} | "
                  f"{sum(t['tp16'] > -0.6 for t in r)}/{len(r)} | {d.mean():+.3f} / {d.min():+.3f} LU |")


if __name__ == "__main__":
    main()
