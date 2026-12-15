"""Loudness-matched shootout between limiter plugins (ours, Pro-L 2, anything VST3/AU).

Every contender is driven, per file, to the same integrated loudness by bisecting its own gain
parameter, rendered through the real plugin binary (plugin/tools/HostRender.cpp), then measured
black-box from input/output only. Renders land in the layout listening/blind_test.html reads.

    python -m oslimiter.shootout shootout.json --corpus '~/mixes/*.wav' --target -9 --out shootout_out

Windows: build osl_host_render natively (Visual Studio) so it can load Windows VST3s; run this script
from Windows Python or from WSL (a Windows .exe host gets its paths translated automatically).
Plugin paths in the config may be Windows ("C:\\Program Files\\Common Files\\VST3\\...") or /mnt/c/....

shootout.json (run `osl_host_render <plugin> --list-params` to find parameter names):
{
  "host": "plugin/build/osl_host_render_artefacts/Release/osl_host_render",
  "contenders": {
    "os.limiter": {"plugin": "plugin/build/OsLimiter_artefacts/Release/VST3/os-limiter.vst3",
                   "drive": "Input", "drive_fmt": "{:.2f}", "params": {"Character": "50"}},
    "prol2": {"plugin": "/Library/Audio/Plug-Ins/VST3/FabFilter Pro-L 2.vst3",
              "drive": "Gain", "drive_fmt": "#{:+.2f} dB",
              "params": {"Output Level": "#-0.6 dB", "True Peak Limiting": "#On", "Style": "#Modern"}}
  }
}
A contender may add "sweep": {"Style": ["Transparent", "Punchy", "Modern"]}: it expands into one
contender per combination (e.g. "prol2[Style=Punchy]"), so algorithms of one plugin can be compared
against each other and against ours. See shootouts/*.json.
"drive_scale": -1 drives a threshold-style control (e.g. Ozone's Threshold goes down as drive goes up).
"drive_offset" is added after scaling, so a "@..." (normalised) control can be driven in dB, and a fixed
output trim can be cancelled: the drive should equal the plugin's small-signal gain in dB, because the
gain-reduction metrics assume it.
Every render is also written to prints/<mix>__<contender>.wav for dragging into a session.
`drive_fmt` "#..." passes display text for the plugin to parse; plain numbers are plugin units for
our own plugin. Check the first render of each contender by ear and with --list-params: text parsing
is plugin-specific.
"""
import argparse
import glob
import json
import os
import subprocess
import sys
import tempfile

import numpy as np
import pandas as pd
import soundfile as sf
from scipy import signal

from . import corpus as C
from .analysis import db, gain_modulation, lufs_i, onsets, punch, true_peak_db, true_peak_ref_db


def expand(contenders):
    """Expand "sweep" entries into one contender per parameter combination."""
    import itertools
    out = {}
    for name, c in contenders.items():
        sw = c.get("sweep")
        if not sw:
            out[name] = c
            continue
        keys = list(sw)
        for combo in itertools.product(*(sw[k] for k in keys)):
            cc = {k: v for k, v in c.items() if k != "sweep"}
            cc["params"] = dict(c.get("params", {}))
            for k, v in zip(keys, combo):
                cc["params"][k] = v if str(v).startswith(("#", "@")) or isinstance(v, (int, float)) else "#" + str(v)
            label = ",".join(f"{k}={v}" for k, v in zip(keys, combo))
            out[f"{name}[{label}]"] = cc
    return out


def safe_dir(name):
    return "".join(ch if ch.isalnum() or ch in "-_.=," else "_" for ch in name)


IN_WSL = "microsoft" in open("/proc/version").read().lower() if os.path.exists("/proc/version") else False


def _wslpath(p, flag):
    return subprocess.run(["wslpath", flag, p], capture_output=True, text=True, check=True).stdout.strip()


def resolve_host(host):
    """Find the host binary: as given, with .exe (Windows build), or a Windows path from WSL."""
    if IN_WSL and len(host) > 2 and host[1] == ":":
        host = _wslpath(host, "-u")
    for h in (host, host + ".exe"):
        if os.path.isfile(h):
            return os.path.abspath(h)
    raise FileNotFoundError(f"host not found: {host} (build osl_host_render, see README)")


def host_path(host, p):
    """Under WSL a Windows .exe host needs Windows paths: /mnt/c/x -> C:\\x, /tmp/x -> \\\\wsl.localhost\\..."""
    if IN_WSL and host.lower().endswith(".exe") and not (len(p) > 1 and p[1] == ":"):
        return _wslpath(os.path.abspath(p), "-w")   # absolute: a UNC cwd is not inherited by .exe
    return p


def render(host, plugin, x, fs, params):
    with tempfile.TemporaryDirectory() as d:
        i, o = os.path.join(d, "in.wav"), os.path.join(d, "out.wav")
        sf.write(i, x.astype(np.float32), fs, subtype="FLOAT")
        args = [host, host_path(host, plugin), host_path(host, i), host_path(host, o)] + \
               [f"{k}={v}" for k, v in params.items()]
        r = subprocess.run(args, capture_output=True, text=True)
        if r.returncode:
            raise RuntimeError(f"{' '.join(args)}\n{r.stderr}")
        y, _ = sf.read(o, always_2d=True)
    return y


def render_aligned(host, plugin, x, fs, params, pad_s=0.25):
    """render(), then remove any latency the host missed. Some plugins (Ozone) only report a mode's
    latency once audio is running, so their output comes back early or late by thousands of samples.
    Silence on both sides means the shift never cuts into the signal."""
    pad = int(pad_s * fs)
    xp = np.pad(x, ((pad, pad), (0, 0)))
    y = render(host, plugin, xp, fs, params)
    c = sum(signal.correlate(y[:, k], xp[:, k], mode="full", method="fft") for k in range(2))
    mid = len(xp) - 1                                          # index of zero lag
    lag = int(np.argmax(c[mid - pad:mid + pad + 1])) - pad
    return y[pad + lag:pad + lag + len(x)] if abs(lag) < pad else y[pad:pad + len(x)]


def match(host, c, x, fs, target, lo=-6.0, hi=24.0, tol=0.05, iters=9):
    """Bisect the contender's drive so the output hits `target` LUFS-I."""
    best = None
    for _ in range(iters):
        mid = 0.5 * (lo + hi)
        p = dict(c.get("params", {})); p[c["drive"]] = c.get("drive_fmt", "{:.2f}").format(c.get("drive_offset", 0.0) + mid * c.get("drive_scale", 1.0))
        y = render_aligned(host, c["plugin"], x, fs, p)
        L = lufs_i(y, fs)
        best = (mid, y, L)
        if abs(L - target) < tol:
            break
        lo, hi = (mid, hi) if L < target else (lo, mid)
    return best


def gr_estimate(x, y, fs, ms=1.0):
    """Black-box gain reduction per channel (dB) from short-window RMS ratios."""
    n = max(1, int(ms * 1e-3 * fs))
    k = np.ones(n) / n
    rx = np.sqrt(signal.fftconvolve(x ** 2, k[:, None], mode="same", axes=0)) + 1e-9
    ry = np.sqrt(signal.fftconvolve(y ** 2, k[:, None], mode="same", axes=0)) + 1e-9
    gr = np.clip(db(rx) - db(ry), 0, 40)
    gr[(rx < 1e-4)] = 0
    return gr.T


def metrics(x, y, fs, drive_db, meta):
    xg = x * 10 ** (drive_db / 20)
    gr = gr_estimate(xg, y, fs)
    act = gr.max(0) > 0.05
    m = {"drive_db": drive_db, "lufs_out": lufs_i(y, fs), "tp4": true_peak_db(y), "tp16": true_peak_ref_db(y),
         "plr": true_peak_db(y) - lufs_i(y, fs),
         "punch": punch(xg, y, fs, meta.get("onsets") if meta.get("onsets") is not None else onsets(xg, fs)),
         "image_wander_est": float(np.mean(np.abs(gr[0] - gr[1])[act])) if act.any() else 0.0}
    gm = gain_modulation(gr.max(0), fs)
    m.update({k + "_est": v for k, v in gm.items()})
    return m


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("config")
    ap.add_argument("--corpus", nargs="*", default=[], help="wav globs (mixes); default: synthetic mixes")
    ap.add_argument("--target", type=float, default=-9.0, help="integrated LUFS every contender is matched to")
    ap.add_argument("--out", default="shootout_out")
    ap.add_argument("--subtype", default="PCM_24", help="prints/ file format (FLOAT, PCM_24, ...)")
    ap.add_argument("--only", nargs="*", help="run only contenders whose name contains one of these")
    ap.add_argument("--fixtures", help="take the synthetic mixes from this corpus fixture dir (fixtures/corpus)")
    a = ap.parse_args()
    cfg = json.load(open(a.config))
    if a.only:
        cfg["contenders"] = {k: v for k, v in expand(cfg["contenders"]).items() if any(o in k for o in a.only)}
    host = resolve_host(cfg.get("host", "plugin/build/osl_host_render_artefacts/Release/osl_host_render"))

    if a.corpus:
        items = C.load_files([os.path.expanduser(p) for p in a.corpus], kind="real")
    else:
        synth = C.load_fixtures(a.fixtures) if a.fixtures else C.synth_items()
        items = {k: v for k, v in synth.items() if k.startswith("mix_")}
    items = C.normalise(items)
    fs = C.FS

    rows = []
    ref_dir, in_dir = os.path.join(a.out, "renders", "_reference"), os.path.join(a.out, "inputs")
    os.makedirs(ref_dir, exist_ok=True); os.makedirs(in_dir, exist_ok=True)
    for name, (x, meta) in items.items():
        sf.write(os.path.join(in_dir, name + ".wav"), x.astype(np.float32), fs, subtype="FLOAT")
        g = 10 ** ((a.target - lufs_i(x, fs)) / 20)     # unlimited, loudness-matched reference
        sf.write(os.path.join(ref_dir, name + ".wav"), (x * g).astype(np.float32), fs, subtype="FLOAT")
        for cname, c in expand(cfg["contenders"]).items():
            drive, y, L = match(host, c, x, fs, a.target)
            d = os.path.join(a.out, "renders", safe_dir(cname)); os.makedirs(d, exist_ok=True)
            sf.write(os.path.join(d, name + ".wav"), y.astype(np.float32), fs, subtype="FLOAT")
            pd_ = os.path.join(a.out, "prints"); os.makedirs(pd_, exist_ok=True)   # flat, DAW-friendly
            sf.write(os.path.join(pd_, f"{name}__{safe_dir(cname)}.wav"), y.astype(np.float32), fs, subtype=a.subtype)
            m = metrics(x, y, fs, drive, meta); m.update(contender=cname, signal=name)
            m["matched"] = abs(L - a.target) < 0.25
            if not m["matched"]:
                print(f"  WARNING {cname} on {name}: reached {L:.2f} LUFS, not {a.target} (drive range exhausted). "
                      "Not a fair loudness match: compare it separately.", flush=True)
            rows.append(m)
            print(f"  {name:24s} {cname:14s} drive {drive:+6.2f} dB  LUFS {L:6.2f}  TP {m['tp4']:+.2f}/{m['tp16']:+.2f}", flush=True)

    df = pd.DataFrame(rows)
    df.to_csv(os.path.join(a.out, "shootout.csv"), index=False)
    agg = df.drop(columns=["signal"]).groupby("contender").mean(numeric_only=True)
    agg["tp16_worst"] = df.groupby("contender").tp16.max()
    agg["matched_pct"] = 100 * df.groupby("contender").matched.mean()
    print(agg.round(2).to_string())
    with open(os.path.join(a.out, "shootout.md"), "w") as f:
        f.write(f"Matched to {a.target} LUFS-I. *_est metrics are black-box estimates from input/output.\n\n")
        f.write(agg.round(2).to_markdown())
    print(f"\nrenders: {os.path.join(a.out, 'renders')}  (open listening/blind_test.html and pick that folder)")


if __name__ == "__main__":
    sys.exit(main())
