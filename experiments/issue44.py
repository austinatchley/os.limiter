"""Issue #44: the 4x TP detector under-reads between its points (up to 20 log10 cos(pi f / 4 fs): 0.17 dB
at fs/4), so steady tones locked to fs/4 or fs/6 go up to 0.09 dB over the ceiling. Three candidate
fixes, measured on the Python reference (strategy first, as TESTING.md A4 says):

  guard   tp.guard_db 0.05 -> 0.2: a fixed extra margin (existing parameter, no new code)
  interp  parabolic peak interpolation between the 4x detector points (new: lookahead_hann_interp)
  os8     an 8x detector, 192 taps, same band edges (new: lookahead_hann_os8)

  python experiments/issue44.py            # all measurements below; about 10 minutes

Measures: the #44 tone grid; the corpus ceiling grid (11 signals x Input 0..24 dB x Character
0/50/100) at 48 and 44.1 kHz; loudness and the null against the default on the same renders; the
detector's arithmetic per sample.
"""
import json
import os
import sys
from fractions import Fraction

import numpy as np
from scipy import signal

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)

from oslimiter import corpus as C                                        # noqa: E402
from oslimiter import kernels as K                                       # noqa: E402
from oslimiter.analysis import lufs_i, true_peak_ref_db                  # noqa: E402
from oslimiter.components import LookaheadHannTP, _rbj_hp, hf_corner_hz  # noqa: E402
from oslimiter.core import DEFAULT_CONFIG, Chain, merge_config, ms_coef, register  # noqa: E402
from oslimiter.tpfir import DELAY, OS, tp_fir                            # noqa: E402

DEFAULT = merge_config(DEFAULT_CONFIG, json.load(open(os.path.join(ROOT, "presets", "recommended.json"))))


def detect_interp(yl, yr, h, os_, delay):
    """tp_detect_causal, but every local maximum of |4x stream| is replaced by the peak of the parabola
    through it and its two neighbours. Never reads lower than the plain detector. Offline here; a
    streaming version needs one more 4x point of lookahead (inside the detector's existing +-1 sample)."""
    n = len(yl)
    raw = np.zeros(n)
    for y in (yl, yr):
        ph = np.stack([signal.lfilter(h[k::os_], [1.0], y) for k in range(os_)], axis=1)  # u[os*i+k]
        a = np.abs(ph.reshape(-1))
        pk = a.copy()
        y0, y1, y2 = a[:-2], a[1:-1], a[2:]
        m = (y1 >= y0) & (y1 >= y2) & (y1 > 0)
        d = y0 - 2 * y1 + y2
        ok = m & (d < 0)
        pk[1:-1][ok] = y1[ok] - 0.125 * (y0[ok] - y2[ok]) ** 2 / d[ok]
        raw = np.maximum(raw, pk.reshape(n, os_).max(axis=1))
    prev = np.concatenate([[0.0], raw[:-1]])
    v = np.maximum(raw, prev)
    late = np.zeros(n)
    late[delay:] = np.maximum(np.abs(yl[:-delay]), np.abs(yr[:-delay]))
    return np.maximum(v, late)


class _DetectorTP(LookaheadHannTP):
    """lookahead_hann with a replaceable detector; everything after the detector is unchanged."""
    def detect(self, yl, yr):
        raise NotImplementedError

    def gain(self, y, ceiling_db, fs):
        from scipy.ndimage import minimum_filter1d
        n = len(y)
        c = 10 ** ((ceiling_db - self.p["guard_db"]) / 20)
        yp = np.vstack([y, np.zeros((DELAY + 2, 2))])
        tpc = self.detect(np.ascontiguousarray(yp[:, 0]), np.ascontiguousarray(yp[:, 1]))
        hz = hf_corner_hz(self.p["hf_hz"], fs)
        b1, a1 = _rbj_hp(hz, fs, 0.5411961001461969)
        b2, a2 = _rbj_hp(hz, fs, 1.3065629648763766)
        frac = K.hf_fraction(np.ascontiguousarray(yp[:, 0]), np.ascontiguousarray(yp[:, 1]),
                             np.array([b1, b2]), np.array([a1, a2]), ms_coef(self.p["hf_ms"], fs))
        cg = c * 10 ** (-self.p["hf_guard_db"] * np.minimum(1.0, frac) / 20)
        g_req = np.minimum(1.0, cg[DELAY:DELAY + n] / np.maximum(tpc[DELAY:DELAY + n], 1e-12))
        La = max(2, int(round(self.p["la_ms"] * 1e-3 * fs)))
        gmin = minimum_filter1d(g_req, La, origin=(La - 1) // 2, mode="nearest")
        w = np.hanning(La + 2)[1:-1]
        w /= w.sum()
        g = signal.lfilter(w, [1.0], np.concatenate([gmin, np.ones(La)]))[La - 1:La - 1 + n]
        return g, La - 1 + DELAY


@register("tp", "lookahead_hann_interp")
class InterpTP(_DetectorTP):
    DOC = "EXPERIMENT (#44): lookahead_hann with parabolic peak interpolation between 4x detector points."

    def detect(self, yl, yr):
        return detect_interp(yl, yr, tp_fir(), OS, DELAY)


H8 = tp_fir(os_=8, taps=192)


@register("tp", "lookahead_hann_os8")
class OS8TP(_DetectorTP):
    DOC = "EXPERIMENT (#44): lookahead_hann with an 8x detector (192 taps, same band edges)."

    def detect(self, yl, yr):
        return K.tp_detect_causal(yl, yr, H8, 8, DELAY)


VARIANTS = {"default": {}, "guard 0.2": {"tp": {"guard_db": 0.2}},
            "interp": {"tp": {"type": "lookahead_hann_interp"}}, "os8": {"tp": {"type": "lookahead_hann_os8"}}}


def render(x, fs, var, gain_db, character=0.5):
    cfg = merge_config(DEFAULT, {"input_gain_db": gain_db, "character": character})
    cfg = merge_config(cfg, VARIANTS[var])
    return Chain(cfg).process(x, fs)


def tones():
    print("\n## #44 tone grid: 16x TP of the output (ceiling -0.6)")
    print("| variant | 44.1 kHz worst / over | 48 kHz worst / over | 96 kHz worst / over |\n|---|---|---|---|")
    for var in VARIANTS:
        cells = []
        for fs in (44100, 48000, 96000):
            t = np.arange(3 * fs) / fs
            res = []
            for f in (fs / 4, fs / 4 * 0.99, fs / 6, fs / 8, 9000, 15000):
                for ph in np.linspace(0, np.pi / 2, 7):
                    x = np.stack([np.sin(2 * np.pi * f * t + ph)] * 2, 1) * 0.5
                    n = int(0.3 * fs)
                    w = 0.5 - 0.5 * np.cos(np.pi * np.arange(n) / n)
                    x[:n] *= w[:, None]
                    x[-n:] *= w[::-1, None]
                    for g in (6, 12):
                        res.append(true_peak_ref_db(render(x, fs, var, g)))
            res = np.array(res)
            cells.append(f"{res.max():.3f} / {int((res > -0.6).sum())} of {len(res)}")
        print(f"| {var} | " + " | ".join(cells) + " |", flush=True)


def corpus():
    items = C.normalise(C.load_fixtures(os.path.join(ROOT, "fixtures", "corpus")))
    for fs in (48000, 44100):
        print(f"\n## Corpus grid at {fs} Hz: 11 signals x Input 0/6/12/18/24 x Character 0/50/100")
        print("| variant | worst 16x TP | over | loudness vs default: mixes mean / worst, all mean | null vs default, mixes (dB) |")
        print("|---|---|---|---|---|")
        sig = {}
        for name, (x, _) in items.items():
            if fs != 48000:
                r = Fraction(fs, 48000)
                x = signal.resample_poly(x, r.numerator, r.denominator, axis=0)
            sig[name] = x
        outs = {}
        for var in VARIANTS:
            tps, louds = [], {}
            for name, x in sig.items():
                for g in (0, 6, 12, 18, 24):
                    for ch in (0, 0.5, 1):
                        y = render(x, fs, var, g, ch)
                        outs[(var, name, g, ch)] = y
                        tps.append(true_peak_ref_db(y))
                        louds[(name, g, ch)] = lufs_i(y, fs)
            if var == "default":
                base = louds
            d = {k: louds[k] - base[k] for k in louds}
            mix = [v for k, v in d.items() if k[0].startswith("mix")]
            nulls = []
            for k in outs:
                if k[0] == var and k[1].startswith("mix"):
                    a, b = outs[k], outs[("default",) + k[1:]]
                    nulls.append(20 * np.log10(np.sqrt(np.mean((a - b) ** 2)) / np.sqrt(np.mean(b ** 2)) + 1e-12))
            tps = np.array(tps)
            print(f"| {var} | {tps.max():.3f} | {int((tps > -0.6).sum())}/{len(tps)} | "
                  f"{np.mean(mix):+.3f} / {min(mix):+.3f}, {np.mean(list(d.values())):+.3f} LU | "
                  f"{np.max(nulls) if var != 'default' else float('nan'):.1f} |", flush=True)


def cost():
    print("\n## Detector arithmetic per input sample (both channels)")
    print("| variant | multiply-adds | other |\n|---|---|---|")
    print("| default, guard 0.2 | 2 x 96 = 192 | |")
    print("| interp | 192 | per 4x point: one compare; at local maxima (about 2 per cycle) ~6 flops and a divide |")
    print("| os8 | 2 x 192 = 384 | |")


if __name__ == "__main__":
    tones()
    corpus()
    cost()
