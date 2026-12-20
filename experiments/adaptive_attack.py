"""Adaptive attack: the AL-1 developer's "we might speed it up ... to make sure ... no overs", within the
zero-lookahead rule (DESIGN.md §5.1, §5.2 candidate 1).

The default main stage has an instant attack, but its 3-pole cascade smoother lags the required GR by
about order x tau (1.3 ms at Character 50), and the TP stage catches what that lag lets through
(EXPERIMENTS.md §6). `cascade_adaptive` keeps the cascade but shortens its time constant while its
output lags the target it is following:

    lag  = target GR - smoothed GR   (dB; > 0 while the smoother is behind a rising GR)
    tau' = tau / (1 + max(0, lag - margin_db) / scale_db)

Continuous in the lag (no switch), causal, no added latency. Releases and small attacks (lag < margin)
are exactly the default cascade.

  python experiments/adaptive_attack.py     # Character 50, 0, 100, then the raise_db decomposition;
                                            # equal output loudness (--iso). About 25 minutes
"""
import os
import sys

import numpy as np
from numba import njit

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from issue21 import bench, ms_coef, register                         # noqa: E402
from oslimiter.components import CascadeSmoother                     # noqa: E402


@njit(cache=True)
def smooth_cascade_adaptive(e, a, order, margin, scale):
    n = e.shape[0]
    out = np.empty(n)
    st = np.zeros(8)
    y = 0.0
    for i in range(n):
        lag = e[i] - y
        k = 1.0
        if lag > margin:
            k = 1.0 + (lag - margin) / scale
        ak = a ** k                                   # exp(-k / (tau fs)): tau / k
        u = e[i]
        for j in range(order):
            st[j] = u + (st[j] - u) * ak
            u = st[j]
        y = u
        out[i] = y
    return out


@register("smoother", "cascade_adaptive")
class CascadeAdaptive(CascadeSmoother):
    DOC = "EXPERIMENT: cascade smoother whose tau shortens while it lags a rising GR target."
    DEFAULTS = {**CascadeSmoother.DEFAULTS, "margin_db": 0.5, "scale_db": 0.5}

    def process(self, ctx):
        a = ms_coef(self.p["tau_ms"], ctx.fs)
        ctx.sig["gr"] = np.stack([smooth_cascade_adaptive(np.ascontiguousarray(e), a, int(self.p["order"]),
                                                          float(self.p["margin_db"]), float(self.p["scale_db"]))
                                  for e in ctx.sig["env"]])


def _v(m, s):
    return {"smoother": {"type": "cascade_adaptive", "order": 3, "margin_db": m, "scale_db": s}}


VARIANTS = [("default", {}),
            ("adaptive, margin 1, scale 1", _v(1.0, 1.0)),
            ("adaptive, margin 0.5, scale 0.5", _v(0.5, 0.5)),
            ("adaptive, margin 0.25, scale 0.25", _v(0.25, 0.25)),
            ("adaptive, margin 0, scale 2", _v(0.0, 2.0)),
            ("no smoother (instant attack)", {"smoother": {"type": "none"}})]
# Where the TP stage's work comes from: bass_aware's raise_db (by design) vs the smoother's lag
DECOMP = [("default", {}),
          ("raise 0", {"detector": {"raise_db": 0.0}}),
          ("raise 0 + adaptive 0.25", {"detector": {"raise_db": 0.0}, **_v(0.25, 0.25)}),
          ("raise 0 + instant attack", {"detector": {"raise_db": 0.0}, "smoother": {"type": "none"}}),
          ("adaptive 0.25", _v(0.25, 0.25))]
COLS = ["drive", "punch", "gmod_lf", "gmod_hf", "sub_h3", "smpte_imd", "image_wander", "tp_active", "tp_gr_max", "tp16_worst"]

if __name__ == "__main__":
    import pandas as pd
    pd.set_option("display.width", 250)
    for vs, ch in ((VARIANTS, 0.5), (VARIANTS, 0.0), (VARIANTS, 1.0), (DECOMP, 0.5)):
        df, agg = bench(vs, character=ch)
        cols = [c for c in COLS if c in agg]
        print(f"\n## Character {int(ch * 100)}, equal output loudness (drive: dB more input needed; lower is better)")
        print(agg[cols].round(3).to_markdown())
        if "tp_gr_max" in df:
            print("\nTP-stage GR max per signal (dB):")
            print(df.pivot_table(index="signal", columns="combo", values="tp_gr_max").round(2)[[v for v, _ in vs]].to_markdown())
        sys.stdout.flush()
