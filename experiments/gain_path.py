"""Gain-path audit: how much of each transient the TP stage has to catch, and whether giving the main
stage a little lookahead would help.

The main stage (detector -> linker -> window -> release -> smoother) has no lookahead: its attack is
instant, but the 3-pole smoother delays it by about order x tau (1.3 ms at Character 50), so the first
millisecond of every transient over threshold is left to the TP stage, which pulls gain down within its
0.5 ms Hann window. `cascade_lookahead` advances the smoothed gain by lead_ms (in a streaming engine:
delay the audio by the same amount; +lead_ms of latency). lead_ms < 0 means order x tau.

  python experiments/gain_path.py           # Character 50 and 0, equal output loudness
"""
import os
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from issue21 import bench, K, ms_coef, register                    # noqa: E402
from oslimiter.components import CascadeSmoother                     # noqa: E402


@register("smoother", "cascade_lookahead")
class CascadeLookahead(CascadeSmoother):
    DOC = "EXPERIMENT (gain-path audit): cascade smoother whose output is advanced by lead_ms."
    DEFAULTS = {**CascadeSmoother.DEFAULTS, "lead_ms": -1.0}

    def process(self, ctx):
        a = ms_coef(self.p["tau_ms"], ctx.fs)
        order = int(self.p["order"])
        lead = self.p["lead_ms"] if self.p["lead_ms"] >= 0 else order * self.p["tau_ms"]
        D = int(round(lead * 1e-3 * ctx.fs))
        out = []
        for e in ctx.sig["env"]:
            g = K.smooth_cascade(np.ascontiguousarray(e), a, order)
            out.append(np.concatenate([g[D:], np.full(D, g[-1])]) if D else g)
        ctx.sig["gr"] = np.stack(out)


VARIANTS = [("default", {}),
            ("lookahead = smoother delay", {"smoother": {"type": "cascade_lookahead", "order": 3}}),
            ("lookahead 2x", {"smoother": {"type": "cascade_lookahead", "order": 3, "lead_ms": 2.6}}),
            ("no smoother (instant attack)", {"smoother": {"type": "none"}})]
COLS = ["drive", "punch", "gmod_lf", "gmod_hf", "sub_h3", "smpte_imd", "image_wander", "tp_active", "tp_gr_max", "tp16_worst"]

if __name__ == "__main__":
    import pandas as pd
    pd.set_option("display.width", 250)
    for ch in (0.5, 0.0):
        df, agg = bench(VARIANTS, character=ch)
        cols = [c for c in COLS if c in agg]
        print(f"\n## Character {int(ch * 100)}, equal output loudness (drive: dB more input needed; lower is better)")
        print(agg[cols].round(3).to_markdown())
        if "tp_gr_max" in df:
            print("\nTP-stage GR max per signal (dB):")
            print(df.pivot_table(index="signal", columns="combo", values="tp_gr_max").round(2)[[v for v, _ in VARIANTS]].to_markdown())
