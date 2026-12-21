"""bass_aware's raise_db: how much of the top of non-bass peaks the main stage leaves to the 0.5 ms TP stage
(EXPERIMENTS.md §7: that, not smoother lag, is most of the TP stage's work). Lower raise_db = the main stage
limits more of each peak itself: more punch, less loudness, more LF gain modulation.

  python experiments/raise_db.py            # Character 50, 0, 100; equal output loudness (--iso)
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from issue21 import bench                                            # noqa: E402

COLS = ["drive", "punch", "gmod_lf", "gmod_hf", "sub_h3", "smpte_imd", "image_wander", "tp_active", "tp_gr_max", "tp16_worst"]
SWEEP = {0.5: [1.3, 1.0, 0.75, 0.5, 0.25, 0.0], 0.0: [2.5, 2.0, 1.5, 1.0, 0.5, 0.0], 1.0: [1.3, 1.0, 0.5, 0.0]}

if __name__ == "__main__":
    import pandas as pd
    pd.set_option("display.width", 250)
    for ch, vals in SWEEP.items():
        variants = [("default", {})] + [(f"raise_db {v:g}", {"detector": {"raise_db": v}}) for v in vals[1:]]
        df, agg = bench(variants, character=ch)
        print(f"\n## Character {int(ch * 100)} (default raise_db {vals[0]:g}), equal output loudness")
        print(agg[[c for c in COLS if c in agg]].round(3).to_markdown())
        for m in ("punch", "drive"):
            if m in df:
                print(f"\n{m} per signal:")
                print(df.pivot_table(index="signal", columns="combo", values=m).round(3)[[v for v, _ in variants]].to_markdown())
        sys.stdout.flush()
