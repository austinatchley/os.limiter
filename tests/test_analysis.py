"""C++ analysis (cpp/include/osl/Analysis.h, osl_analyze) vs oslimiter.analysis on identical audio."""
import math
import os
import subprocess
import sys
import tempfile
from types import SimpleNamespace

import numpy as np
import pytest
import soundfile as sf

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)
from oslimiter import corpus as C  # noqa: E402
from oslimiter.analysis import measure  # noqa: E402
from oslimiter.core import Chain  # noqa: E402

BIN = os.path.join(ROOT, "cpp", "build", "osl_analyze")
TOL = 1e-6          # every metric is deterministic; differences are float rounding only
SKIP = {"rt_factor"}   # wall-clock


def build():
    srcs = [os.path.join(dp, f) for dp, _, fs in os.walk(os.path.join(ROOT, "cpp")) for f in fs
            if f.endswith((".h", ".cpp")) and "build" not in dp]
    if not os.path.exists(BIN) or max(map(os.path.getmtime, srcs)) > os.path.getmtime(BIN):
        os.makedirs(os.path.dirname(BIN), exist_ok=True)
        subprocess.check_call(["g++", "-std=c++17", "-O2", "-I", os.path.join(ROOT, "cpp", "include"),
                               os.path.join(ROOT, "cpp", "tools", "osl_analyze.cpp"), "-o", BIN])


@pytest.fixture(scope="module")
def items():
    build()
    return C.normalise(C.synth_items(dur=4.0), -0.6, 3.0)


CASES = [("mix_edm", {}), ("src_kick", {"character": 0.0}), ("src_hats", {"linker": {"type": "dual_mono"}}),
         ("probe_sub41", {}), ("probe_smpte", {"tp": {"type": "softclip_os"}}), ("mix_acoustic", {"input_gain_db": 4.0}),
         ("src_pad_wide", {"input_gain_db": -12.0})]   # last one: never limits (all-zero GR)


@pytest.mark.parametrize("name,cfg", CASES, ids=[c[0] + ("+" + ",".join(c[1]) if c[1] else "") for c in CASES])
def test_measure_matches_python(items, name, cfg):
    x, meta = items[name]
    y, ctx = Chain(cfg).process(x, C.FS, return_ctx=True)
    with tempfile.TemporaryDirectory() as d:
        f = lambda n: os.path.join(d, n)  # noqa: E731
        sf.write(f("x.wav"), ctx.x.astype(np.float32), C.FS, subtype="FLOAT")
        sf.write(f("y.wav"), y.astype(np.float32), C.FS, subtype="FLOAT")
        sf.write(f("gr.wav"), ctx.sig["gr"].T.astype(np.float32), C.FS, subtype="FLOAT")
        sf.write(f("tp.wav"), ctx.sig["tp_gr"].astype(np.float32), C.FS, subtype="FLOAT")
        # Python on exactly the float32 data the C++ reads
        rd = lambda n: sf.read(f(n), always_2d=True)[0]  # noqa: E731
        xs, ys, gr, tp = rd("x.wav"), rd("y.wav"), rd("gr.wav").T, rd("tp.wav")[:, 0]
        pctx = SimpleNamespace(sig={"gr": gr, "tp_gr": tp, "cpu_s": 1.0}, latency=ctx.latency)
        py = measure(xs, ys, pctx, C.FS, meta)
        args = [BIN, f("x.wav"), f("y.wav"), "--gr", f("gr.wav"), "--tpgr", f("tp.wav"),
                "--latency", str(ctx.latency), "--cpu", "1.0"]
        if meta.get("onsets") is not None:
            args += ["--onsets", ",".join(map(str, meta["onsets"])) or "none"]
        for pn, (pf, pr) in meta.get("probes", {}).items():
            args += ["--probe", f"{pn}:{pf}:{pr}"]
        out = subprocess.run(args, check=True, capture_output=True, text=True).stdout
    cpp = {k: float(v) for k, v in (ln.split() for ln in out.splitlines())}
    assert set(cpp) == set(py), set(cpp) ^ set(py)
    for k, v in py.items():
        if k in SKIP:
            continue
        c = cpp[k]
        if isinstance(v, float) and math.isnan(v):
            assert math.isnan(c), k
        else:
            assert abs(c - v) <= TOL * max(1.0, abs(v)), f"{k}: C++ {c!r} vs Python {v!r}"


def test_stored_analysis_fixtures_are_current():
    """fixtures/analysis/expected.json (checked by `osl_analyze --check` in CTest, without Python) must
    still be what oslimiter.analysis.measure gives on the stored clips. If this fails after an intended
    change to the analysis, regenerate: python -m oslimiter.fixtures analysis"""
    import json
    from oslimiter.fixtures import ANALYSIS
    man = json.load(open(os.path.join(ANALYSIS, "expected.json")))
    s = man["gr_scale"]
    for case, c in man["cases"].items():
        rd = lambda n: sf.read(os.path.join(ANALYSIS, case, n + ".flac"), always_2d=True)[0]  # noqa: E731
        a = c["args"]
        meta = {}
        if "onsets" in a:
            meta["onsets"] = a["onsets"]
        if "probes" in a:
            meta["probes"] = {k: tuple(v) for k, v in a["probes"].items()}
        ctx = SimpleNamespace(sig={"gr": rd("gr").T * s, "tp_gr": rd("tpgr")[:, 0] * s, "cpu_s": 1.0},
                              latency=a["latency"])
        py = measure(rd("x"), rd("y"), ctx, man["fs"], meta)
        for k, v in c["expected"].items():
            if v is None:
                assert math.isnan(py[k]), (case, k)
            else:
                assert abs(py[k] - v) <= 1e-9 * max(1.0, abs(v)), (case, k, py[k], v)
