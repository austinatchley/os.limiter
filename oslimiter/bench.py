"""Benchmark: run component combinations over the corpus, score, rank, render.

  python -m oslimiter.bench ofat                      # swap one slot at a time vs baseline
  python -m oslimiter.bench grid --grid grids/x.json  # full product of listed variants
  python -m oslimiter.bench preset presets/a.json presets/b.json   # compare named presets
  common: --corpus 'mixes/*.wav' --stems 'stems/**/*.wav' --character 0.5 --render 3 --out bench_out
"""
import argparse
import itertools
import json
import os

import numpy as np
import pandas as pd
import soundfile as sf

from . import corpus as C
from .analysis import measure
from .core import DEFAULT_CONFIG, REGISTRY, SLOTS, Chain, merge_config

# metric -> (direction, weight).  +1 higher is better, -1 lower is better.
SCORING = {
    "lufs_out":     (+1, 1.0),
    "drive":        (-1, 1.0),   # iso mode: extra input gain needed for equal loudness = GR cost
    "punch":        (+1, 1.0),
    "gmod_lf":      (-1, 1.0),
    "gmod_hf":      (-1, 0.5),
    "sub_h3":       (-1, 1.0),
    "sub_imd":      (-1, 0.5),
    "smpte_imd":    (-1, 0.5),
    "image_wander": (-1, 0.5),
    "latency":      (-1, 0.25),
}


def load_corpus(args):
    items = C.load_fixtures(args.fixtures) if args.fixtures else C.synth_items(dur=args.dur)
    if args.corpus:
        items.update(C.load_files(args.corpus, "mix"))
    if args.stems:
        items.update(C.load_files(args.stems, "stem"))
    if args.only:
        items = {k: v for k, v in items.items() if any(s in k for s in args.only.split(","))}
    items = C.normalise(items, DEFAULT_CONFIG["ceiling_db"], args.over)
    if F32:
        items = {k: (_f32(x), m) for k, (x, m) in items.items()}
    return items


# --f32: model an engine with float32 audio I/O (the C++ engine and the plugin) so their results
# can be compared with this reference exactly. Off by default.
F32 = False


def _f32(x):
    return x.astype(np.float32).astype(np.float64)


def _process(chain, x, return_ctx=False):
    r = chain.process(x, C.FS, return_ctx=return_ctx)
    if not F32:
        return r
    return (_f32(r[0]), r[1]) if return_ctx else _f32(r)


def _iso_process(cfg, x, target, iters=4):
    """Adjust input gain until integrated loudness == target (secant on dB)."""
    from .analysis import lufs_i
    g = cfg.get("input_gain_db", 0.0)
    hist = []
    for _ in range(iters):
        rendered = g
        chain = Chain(merge_config(cfg, {"input_gain_db": g}))
        out, ctx = _process(chain, x, return_ctx=True)
        err = target - lufs_i(out, C.FS)
        hist.append((g, err))
        if abs(err) < 0.02:
            break
        if len(hist) >= 2 and hist[-1][1] != hist[-2][1]:
            (g0, e0), (g1, e1) = hist[-2], hist[-1]
            g = g1 - e1 * (g1 - g0) / (e1 - e0)
        else:
            g = g + err * 1.2
        g = float(np.clip(g, -6, 12))
    ctx.sig["drive_db"] = rendered   # the gain `out` was rendered with, even if not converged
    return out, ctx


def run(configs, items, render_dir=None, iso_targets=None):
    rows = []
    for label, cfg in configs:
        chain = Chain(cfg)
        for name, (x, meta) in items.items():
            if iso_targets is not None and meta["kind"] != "probe":
                out, ctx = _iso_process(cfg, x, iso_targets[name])
            else:
                out, ctx = _process(chain, x, return_ctx=True)
            m = measure(ctx.x, out, ctx, C.FS, meta)
            m["drive_db"] = ctx.sig.get("drive_db", cfg.get("input_gain_db", 0.0))
            m.update({"combo": label, "signal": name, "kind": meta["kind"],
                      "tp_ok": m["tp_out"] <= chain.config["ceiling_db"] + 0.01})
            rows.append(m)
            if render_dir:
                d = os.path.join(render_dir, label.replace("|", "_").replace(" ", "").replace(":", "-"))
                os.makedirs(d, exist_ok=True)
                sf.write(os.path.join(d, name + ".wav"), out.astype(np.float32), C.FS, subtype="FLOAT")
        print(f"  done {label}", flush=True)
    return pd.DataFrame(rows)


def leaderboard(df):
    """Aggregate per combo; probe metrics come from probe signals, the rest is a mean over
    musical signals (isolated + mixes + real)."""
    mus = df[df.kind != "probe"]
    agg = mus.groupby("combo").agg(
        lufs_out=("lufs_out", "mean"), punch=("punch", "mean"), gmod_lf=("gmod_lf", "mean"),
        gmod_hf=("gmod_hf", "mean"), image_wander=("image_wander", "mean"),
        latency=("latency", "max"), drive=("drive_db", "mean"), tp_worst=("tp_out", "max"), tp16_worst=("tp_ref16", "max"), tp_ok=("tp_ok", "all"),
        tp_active=("tp_active_pct", "mean"), rt=("rt_factor", "min"))
    probes = df[df.kind == "probe"]
    for p in ("sub_h3", "sub_imd", "smpte_imd"):
        if p in probes:
            agg[p] = probes.groupby("combo")[p].max()
    score = np.zeros(len(agg))
    for k, (d, w) in SCORING.items():
        if k in agg and agg[k].notna().any():
            r = agg[k].rank(pct=True) if d > 0 else (-agg[k]).rank(pct=True)
            score += w * r.fillna(0.5).values
    agg["score"] = score / sum(w for k, (d, w) in SCORING.items() if k in agg)
    agg.loc[~agg.tp_ok, "score"] -= 1.0           # hard constraint
    # groupby leaves the index in name order; a stable sort keeps that order for exact ties
    return agg.sort_values("score", ascending=False, kind="stable")


def pareto(agg, cols=("lufs_out", "punch", "sub_h3", "gmod_lf")):
    cols = [c for c in cols if c in agg]
    signs = {c: SCORING[c][0] for c in cols}
    v = np.stack([agg[c].values * signs[c] for c in cols], 1)
    keep = []
    for i in range(len(v)):
        dom = np.any(np.all(v >= v[i], 1) & np.any(v > v[i], 1))
        keep.append(not dom)
    return agg[np.array(keep) & agg.tp_ok.values]


def ofat_configs(base, character):
    base = merge_config(base, {"character": character})
    out = [("BASE", base)]
    for slot in SLOTS:
        for name in REGISTRY[slot]:
            if name == base[slot]["type"]:
                continue
            out.append((f"{slot}={name}", merge_config(base, {slot: {"type": name}})))
    return out


def grid_configs(base, grid, character):
    base = merge_config(base, {"character": character})
    slots = [s for s in SLOTS if s in grid]
    out = []
    for combo in itertools.product(*[grid[s] for s in slots]):
        over = {s: (c if isinstance(c, dict) else {"type": c}) for s, c in zip(slots, combo)}
        label = " ".join(f"{s[:3]}={o['type']}" + ("" if len(o) == 1 else
                         "(" + ",".join(f"{k}={v}" for k, v in o.items() if k != "type") + ")")
                         for s, o in over.items())
        out.append((label, merge_config(base, over)))
    return out


def preset_config(base, preset, character, explicit):
    """A preset's config at `character`. Without an explicit --character the preset's own character
    (if any) is kept; with one, --character wins, so `--character 0` really runs at Character 0."""
    cfg = merge_config(merge_config(base, {"character": character}), preset)
    return merge_config(cfg, {"character": character}) if explicit is not None else cfg


def main():
    from . import components  # noqa: F401
    ap = argparse.ArgumentParser()
    ap.add_argument("mode", choices=["ofat", "grid", "preset", "list"])
    ap.add_argument("presets", nargs="*")
    ap.add_argument("--grid")
    ap.add_argument("--base", help="base preset json")
    ap.add_argument("--character", type=str, default=None,
                    help="comma list, e.g. 0,0.5,1 (default 0.5). Overrides a preset's own character when given")
    ap.add_argument("--corpus", nargs="*", help="glob(s) of real mixes")
    ap.add_argument("--stems", nargs="*", help="glob(s) of isolated real stems")
    ap.add_argument("--only", help="comma list of substrings to select signals")
    ap.add_argument("--dur", type=float, default=8.0)
    ap.add_argument("--fixtures", help="corpus fixture dir (fixtures/corpus) instead of synthesising")
    ap.add_argument("--over", type=float, default=2.0, help="peak dB over ceiling (drive)")
    ap.add_argument("--iso", action="store_true",
                    help="equal-loudness: drive every combo to the BASE combo's output LUFS per signal")
    ap.add_argument("--render", type=int, default=0, help="render audio for top-N combos")
    ap.add_argument("--out", default="bench_out")
    ap.add_argument("--f32", action="store_true",
                    help="float32 audio in/out, like the C++ engine (for comparing with osl_bench)")
    a = ap.parse_args()
    global F32
    F32 = a.f32

    if a.mode == "list":
        for s in SLOTS:
            print(f"[{s}]")
            for n, cls in REGISTRY[s].items():
                print(f"  {n:<16} {cls.DOC}")
        return

    base = DEFAULT_CONFIG
    if a.base:
        base = merge_config(base, json.load(open(a.base)))
    chars = [float(c) for c in (a.character or "0.5").split(",")]
    cfgs = []
    for ch in chars:
        tag = f" @c{int(ch * 100)}" if len(chars) > 1 else ""
        if a.mode == "ofat":
            cs = ofat_configs(base, ch)
        elif a.mode == "grid":
            cs = grid_configs(base, json.load(open(a.grid)), ch)
        else:
            cs = [(os.path.splitext(os.path.basename(p))[0], preset_config(base, json.load(open(p)), ch, a.character))
                  for p in a.presets]
        cfgs += [(lbl + tag, c) for lbl, c in cs]

    os.makedirs(a.out, exist_ok=True)
    items = load_corpus(a)
    print(f"{len(cfgs)} combos x {len(items)} signals")
    iso = None
    if a.iso:
        from .analysis import lufs_i
        ref = Chain(merge_config(cfgs[0][1], {"character": 0.5}))
        iso = {k: lufs_i(_process(ref, x), C.FS) for k, (x, m) in items.items()}
        print("iso-loudness targets from", cfgs[0][0])
    df = run(cfgs, items, iso_targets=iso)
    df.to_csv(os.path.join(a.out, f"results_{a.mode}.csv"), index=False)
    agg = leaderboard(df)
    pd.set_option("display.width", 250)
    pd.set_option("display.max_columns", 30)
    cols = ["score", "drive", "lufs_out", "punch", "gmod_lf", "gmod_hf", "sub_h3", "sub_imd", "smpte_imd",
            "image_wander", "tp_worst", "tp16_worst", "tp_active", "latency", "rt"]
    cols = [c for c in cols if c in agg]
    # + 0.0 turns -0.0 into 0, as osl_bench prints it
    print(agg[cols].round(2).add(0.0).to_string())
    with open(os.path.join(a.out, f"leaderboard_{a.mode}.md"), "w") as f:
        f.write(agg[cols].round(2).add(0.0).to_markdown())
        f.write("\n\nPareto front (lufs_out, punch, sub_h3, gmod_lf):\n\n")
        f.write(pareto(agg)[cols].round(2).add(0.0).to_markdown())
    print("\nPareto:", list(pareto(agg).index))
    if a.render:
        from .analysis import lufs_i
        ref_dir = os.path.join(a.out, "renders", "_reference")
        in_dir = os.path.join(a.out, "inputs")           # normalised source: feed this to Pro-L 2 etc.
        os.makedirs(ref_dir, exist_ok=True)
        os.makedirs(in_dir, exist_ok=True)
        for name, (x, meta) in items.items():
            sf.write(os.path.join(in_dir, name + ".wav"), x.astype(np.float32), C.FS, subtype="FLOAT")
        ref_chain = Chain(cfgs[0][1])
        for name, (x, meta) in items.items():       # unlimited input at the outputs' loudness
            tgt = iso[name] if iso and meta["kind"] != "probe" else lufs_i(_process(ref_chain, x), C.FS)
            g = 10 ** ((tgt - lufs_i(x, C.FS)) / 20)
            sf.write(os.path.join(ref_dir, name + ".wav"), (x * g).astype(np.float32), C.FS, subtype="FLOAT")
        top = list(agg.index[: a.render])
        run([c for c in cfgs if c[0] in top], items, render_dir=os.path.join(a.out, "renders"),
            iso_targets=iso)


if __name__ == "__main__":
    main()
