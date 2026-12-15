"""Process a file with a preset and overrides.

  python -m oslimiter in.wav out.wav --preset presets/recommended.json --gain 2 \
      --set smoother.type=raised_cosine --set character=0.7 --null removed.wav --gr gr.wav
"""
import argparse
import json

import numpy as np
import soundfile as sf

from .analysis import lufs_i, sample_peak_db, true_peak_db
from .core import Chain, merge_config, parse_set


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("input")
    ap.add_argument("output")
    ap.add_argument("--preset")
    ap.add_argument("--gain", type=float)
    ap.add_argument("--ceiling", type=float)
    ap.add_argument("--character", type=float, help="0..100")
    ap.add_argument("--set", action="append", default=[], help="slot.param=value")
    ap.add_argument("--null", help="write output - gained input (the limiter's delta)")
    ap.add_argument("--gr", help="write GR trace: L, R, TP (dB, negative)")
    ap.add_argument("--bits", type=int, default=24, choices=[16, 24, 32])
    a = ap.parse_args()

    cfg = json.load(open(a.preset)) if a.preset else {}
    for k, v in (("input_gain_db", a.gain), ("ceiling_db", a.ceiling)):
        if v is not None:
            cfg[k] = v
    if a.character is not None:
        cfg["character"] = a.character / 100
    for s in a.set:
        cfg = merge_config(cfg, parse_set(s))
    chain = Chain(cfg)
    x, fs = sf.read(a.input, always_2d=True)
    out, ctx = chain.process(x, fs, return_ctx=True)
    print(chain.label())
    print(json.dumps(chain.describe(), indent=1, default=float))
    for name, z in (("in(gained)", ctx.x), ("out", out)):
        print(f"{name:<11} LUFS-I {lufs_i(z, fs):7.2f}  SP {sample_peak_db(z):6.2f}  TP {true_peak_db(z):6.2f}")
    print(f"latency {ctx.latency} samples ({1000 * ctx.latency / fs:.2f} ms), GR max {ctx.sig['gr'].max():.2f} dB")
    sub = {16: "PCM_16", 24: "PCM_24", 32: "FLOAT"}[a.bits]
    sf.write(a.output, out.astype(np.float32), fs, subtype=sub)
    if a.null:
        sf.write(a.null, (out - ctx.x).astype(np.float32), fs, subtype="FLOAT")
    if a.gr:
        sf.write(a.gr, np.column_stack([-ctx.sig["gr"].T, -ctx.sig["tp_gr"]]).astype(np.float32), fs,
                 subtype="FLOAT")


if __name__ == "__main__":
    main()
