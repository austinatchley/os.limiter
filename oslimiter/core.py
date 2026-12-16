"""Component framework: slots, registry, Character macro mapping, and the Chain."""
import copy
import json
import time
from dataclasses import dataclass, field

import numpy as np

SLOTS = ["detector", "linker", "window", "release", "smoother", "tp"]
REGISTRY = {s: {} for s in SLOTS}


def register(slot, name):
    def deco(cls):
        cls.slot = slot
        cls.name = name
        REGISTRY[slot][name] = cls
        return cls
    return deco


def ms_coef(ms, fs):
    return float(np.exp(-1.0 / (ms * 1e-3 * fs))) if ms > 0 else 0.0


def _macro(lo, hi, mode, c):
    if mode == "geo":
        return lo * (hi / lo) ** c
    return lo + (hi - lo) * c


def _macro3(lo, mid, hi, mode, c):
    """Macro with its own value at 50 %, so each half of the knob has its own range."""
    return _macro(lo, mid, mode, 2 * c) if c < 0.5 else _macro(mid, hi, mode, 2 * c - 1)


class Component:
    """Base class. Subclasses declare:
         DEFAULTS  : {param: value}
         CHARACTER : {param: (value_at_0, [value_at_50,] value_at_100, 'lin'|'geo')}  - macro mapping
         DOC       : one-line description
       Explicit params always override the Character mapping."""
    DEFAULTS = {}
    CHARACTER = {}
    DOC = ""
    slot = None
    name = None

    def __init__(self, character=0.5, **params):
        p = dict(self.DEFAULTS)
        for k, m in self.CHARACTER.items():
            p[k] = (_macro3 if len(m) == 4 else _macro)(*m, character)
        bad = set(params) - set(p) - {"type"}
        if bad:
            raise ValueError(f"{self.slot}.{self.name}: unknown params {sorted(bad)}; known {sorted(p)}")
        p.update({k: v for k, v in params.items() if k != "type"})
        self.p = p
        self.latency = 0

    def input_delay(self):
        """Samples by which this stage delays the audio seen by the stages after it. A streaming
        engine must do that for a stage that reads ahead of the audio (true_peak, align=True); the
        Chain models it by padding the input, letting the stage shift ctx.x, then trimming."""
        return 0

    def process(self, ctx):  # pragma: no cover
        raise NotImplementedError

    def describe(self):
        return {"type": self.name, **self.p}


@dataclass
class Ctx:
    fs: float
    x: np.ndarray            # (n, 2) gained input
    thr_db: float            # stage-1 threshold
    ceiling_db: float
    sig: dict = field(default_factory=dict)   # named (2, n) or (n,) arrays
    latency: int = 0


DEFAULT_CONFIG = {
    "input_gain_db": 0.0,
    "ceiling_db": -0.6,
    "headroom_db": 0.3,          # stage-1 threshold = ceiling - headroom
    "character": 0.5,
    "detector": {"type": "peak"},
    "linker": {"type": "correlation"},
    "window": {"type": "lf_tracked"},
    "release": {"type": "dual"},
    "smoother": {"type": "cascade"},
    "tp": {"type": "lookahead_hann"},
}


def merge_config(base, override):
    out = copy.deepcopy(base)
    for k, v in (override or {}).items():
        if k.startswith("_"):
            continue
        if isinstance(v, dict) and isinstance(out.get(k), dict):
            # changing a slot's type resets that slot's params
            if "type" in v and v["type"] != out[k].get("type"):
                out[k] = dict(v)
            else:
                out[k].update(v)
        else:
            out[k] = v
    return out


def parse_set(expr):
    """'smoother.type=raised_cosine' or 'character=0.7' -> nested dict."""
    key, val = expr.split("=", 1)
    try:
        val = json.loads(val)
    except json.JSONDecodeError:
        pass
    d = cur = {}
    parts = key.split(".")
    for p in parts[:-1]:
        cur[p] = {}
        cur = cur[p]
    cur[parts[-1]] = val
    return d


class Chain:
    def __init__(self, config=None):
        from . import components  # noqa: F401  (registers everything)
        self.config = merge_config(DEFAULT_CONFIG, config)
        c = float(np.clip(self.config["character"], 0, 1))
        self.stages = []
        for slot in SLOTS:
            sc = dict(self.config[slot])
            t = sc.get("type")
            if t not in REGISTRY[slot]:
                raise ValueError(f"unknown {slot} '{t}'. options: {sorted(REGISTRY[slot])}")
            self.stages.append(REGISTRY[slot][t](character=c, **sc))

    def label(self):
        return " | ".join(f"{s.slot}:{s.name}" for s in self.stages)

    def describe(self):
        d = {k: v for k, v in self.config.items() if k not in SLOTS}
        for s in self.stages:
            d[s.slot] = s.describe()
        return d

    def process(self, x, fs, return_ctx=False):
        if x.ndim == 1:
            x = np.stack([x, x], axis=1)
        x = x[:, :2].astype(np.float64)
        x = np.where(np.isfinite(x), x, 0.0) * 10 ** (self.config["input_gain_db"] / 20)   # as the C++ engine
        n, pre = len(x), sum(s.input_delay() for s in self.stages)
        x_in = x
        if pre:
            x = np.vstack([x, np.zeros((pre, 2))])   # flush, as a streaming engine does
        cfg = self.config
        ctx = Ctx(fs=float(fs), x=x, thr_db=cfg["ceiling_db"] - cfg["headroom_db"],
                  ceiling_db=cfg["ceiling_db"])
        t0 = time.perf_counter()
        for s in self.stages:
            if s.slot == "tp":
                gr = ctx.sig["gr"]
                ctx.sig["y"] = ctx.x * 10 ** (-gr.T / 20)
            s.process(ctx)
            ctx.latency += s.latency
        ctx.sig["cpu_s"] = time.perf_counter() - t0
        if pre:   # back to the input's timeline
            for k, v in ctx.sig.items():
                if isinstance(v, np.ndarray) and v.ndim and v.shape[-1] == n + pre:
                    ctx.sig[k] = v[..., pre:pre + n]
                elif isinstance(v, np.ndarray) and v.ndim and v.shape[0] == n + pre:
                    ctx.sig[k] = v[pre:pre + n]
            ctx.x = x_in
        out = ctx.sig["out"]
        return (out, ctx) if return_ctx else out
