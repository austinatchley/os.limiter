"""All swappable components. Add a new variant by subclassing Component and decorating it
with @register(slot, name); it is then available to presets, the CLI and the benchmark.

Data contract between slots (all dB of gain reduction *required*, >= 0, shape (2, n)):
  detector -> sig['det']   linker -> sig['link']   window -> sig['hold']
  release  -> sig['env']   smoother -> sig['gr']   (chain applies gr -> sig['y'])
  tp       -> sig['out'] (n, 2) and sig['tp_gr'] (n,)
"""
import numpy as np
from scipy import signal
from scipy.ndimage import minimum_filter1d

from . import kernels as K
from .core import Component, ms_coef, register


def _db_over(a, thr_db):
    return np.maximum(0.0, 20 * np.log10(np.maximum(a, 1e-12)) - thr_db)


def _shift_late(v, d):
    if d <= 0:
        return v
    out = np.zeros_like(v)
    out[..., d:] = v[..., :-d]
    return out


# =============================================================================== detectors
@register("detector", "peak")
class PeakDetector(Component):
    DOC = "Sample-peak |x| per channel. Zero latency."

    def process(self, ctx):
        ctx.sig["det"] = _db_over(np.abs(ctx.x).T, ctx.thr_db)


@register("detector", "true_peak")
class TruePeakDetector(Component):
    DOC = ("4x polyphase true-peak in the stage-1 detector. align=True delays the audio by the "
           "interpolator latency (honest lookahead); align=False keeps zero latency but the "
           "detector is that many samples late.")
    # resample_poly's default filter spans +-10 input samples for any os, so its true lookahead is
    # 10 (was reported as 6). With align=False a filter_latency < 10 would still read the future.
    # filter_latency is the detector's lateness with align=False; align=True always delays the
    # audio by the filter's own lookahead.
    DEFAULTS = {"os": 4, "filter_latency": 10, "align": True}
    LOOKAHEAD = 10

    def input_delay(self):
        # align=True: downstream stages see the audio LOOKAHEAD samples late, exactly as in the
        # streaming C++ engine (matters for stages with start-up state, e.g. lf_tracked).
        return self.LOOKAHEAD if self.p["align"] else 0

    def process(self, ctx):
        n = len(ctx.x)
        os_ = int(self.p["os"])
        up = np.abs(signal.resample_poly(ctx.x, os_, 1, axis=0))[: n * os_]
        tp = up.reshape(n, os_, 2).max(axis=1)
        tp = np.maximum(tp, np.vstack([tp[:1] * 0, tp[:-1]]))
        tp = np.maximum(tp, np.abs(ctx.x))
        det = _db_over(tp.T, ctx.thr_db)
        if self.p["align"]:
            d = self.LOOKAHEAD
            self.latency = d
            ctx.x = _shift_late(ctx.x.T, d).T
            det = _shift_late(det, d)
        else:
            det = _shift_late(det, int(self.p["filter_latency"]))
        ctx.sig["det"] = det


@register("detector", "slope_predict")
class SlopePredictDetector(Component):
    DOC = ("Zero-lookahead anticipation (AL-1 Mode 2 'slope detection'-inspired): extrapolate the "
           "dB slope of a fast peak envelope `horizon_ms` ahead, capped at cap_db. Rising edges "
           "duck earlier without delaying audio.")
    DEFAULTS = {"decay_ms": 2.0, "horizon_ms": 0.1, "cap_db": 1.0, "slope_ms": 0.05}

    def process(self, ctx):
        a = np.abs(ctx.x).T
        dec = ms_coef(self.p["decay_ms"], ctx.fs)
        sl = ms_coef(self.p["slope_ms"], ctx.fs)
        m = self.p["horizon_ms"] * 1e-3 * ctx.fs
        det = np.empty_like(a)
        for ch in range(2):
            env_db = 20 * np.log10(np.maximum(K.release_onepole(a[ch], 0.0, dec), 1e-9))
            d = np.maximum(0.0, np.diff(env_db, prepend=env_db[0]))
            d = signal.lfilter([1 - sl], [1, -sl], d)        # smoothed dB/sample rise rate
            pred = env_db + np.minimum(self.p["cap_db"], m * d)
            det[ch] = np.maximum(0.0, pred - ctx.thr_db)
        ctx.sig["det"] = det


@register("detector", "bass_aware")
class BassAwareDetector(Component):
    DOC = ("Sample peak with a bass-dependent threshold: raise_db higher on normal material, so the "
           "short TP stage takes the last dB; back to the chain threshold when content below lp_hz "
           "dominates (power share lo..hi), where that stage would distort a sustained sub. Below "
           "Character 50 the threshold rises further: peaks are shaved instead of turning the mix down.")
    DEFAULTS = {"lo": 0.7, "hi": 0.9, "lp_hz": 150.0, "avg_ms": 50.0, "glide_ms": 20.0}
    CHARACTER = {"raise_db": (2.5, 1.3, 1.3, "lin")}

    def process(self, ctx):
        mono = 0.5 * (ctx.x[:, 0] + ctx.x[:, 1])
        sos = signal.butter(4, self.p["lp_hz"], "low", fs=ctx.fs, output="sos")
        lf = signal.sosfilt(sos, mono)
        smooth = lambda v, a: signal.lfilter([1 - a], [1, -a], v)  # noqa: E731
        a = ms_coef(self.p["avg_ms"], ctx.fs)
        share = smooth(lf * lf, a) / (smooth(mono * mono, a) + 1e-12)
        bass = np.clip((share - self.p["lo"]) / max(self.p["hi"] - self.p["lo"], 1e-6), 0.0, 1.0)
        bass = smooth(bass, ms_coef(self.p["glide_ms"], ctx.fs))
        ctx.sig["bass"] = bass
        ctx.sig["det"] = _db_over(np.abs(ctx.x).T, ctx.thr_db + self.p["raise_db"] * (1.0 - bass))


# =============================================================================== linkers
@register("linker", "dual_mono")
class DualMono(Component):
    DOC = "Independent channels."

    def process(self, ctx):
        ctx.sig["link"] = ctx.sig["det"]
        ctx.sig["link_lambda"] = np.zeros(ctx.x.shape[0])


@register("linker", "fixed")
class FixedLink(Component):
    DOC = "r' = (1-amount) r + amount max(rL, rR). amount=1 is classic full link."
    DEFAULTS = {"amount": 1.0}

    def process(self, ctx):
        d = ctx.sig["det"]
        mx = d.max(axis=0, keepdims=True)
        lam = self.p["amount"]
        ctx.sig["link"] = (1 - lam) * d + lam * mx
        ctx.sig["link_lambda"] = np.full(d.shape[1], lam)


@register("linker", "correlation")
class CorrelationLink(Component):
    DOC = ("Amount follows running L/R correlation: min + (max-min) * clamp((rho-thr)/(1-thr))^slope "
           "(AL-1-style Threshold/Min/Max/Slope).")
    DEFAULTS = {"min": 0.5, "max": 1.0, "thr": 0.0, "slope": 1.0, "avg_ms": 100.0}

    def process(self, ctx):
        L, R = ctx.x[:, 0], ctx.x[:, 1]
        a = ms_coef(self.p["avg_ms"], ctx.fs)
        f = lambda v: signal.lfilter([1 - a], [1, -a], v)  # noqa: E731
        rho = f(L * R) / np.sqrt(f(L * L) * f(R * R) + 1e-20)
        c = np.clip((rho - self.p["thr"]) / (1 - self.p["thr"]), 0, 1) ** self.p["slope"]
        lam = self.p["min"] + (self.p["max"] - self.p["min"]) * c
        d = ctx.sig["det"]
        mx = d.max(axis=0, keepdims=True)
        ctx.sig["link"] = (1 - lam) * d + lam * mx
        ctx.sig["link_lambda"] = lam


@register("linker", "mid_weighted")
class MidWeightedLink(Component):
    DOC = ("Link amount follows how much of the overshoot is mid (centre) energy: centred hits "
           "link fully, side-only peaks stay per-channel.")
    DEFAULTS = {"min": 0.3, "max": 1.0, "avg_ms": 5.0}

    def process(self, ctx):
        M = 0.5 * (ctx.x[:, 0] + ctx.x[:, 1])
        S = 0.5 * (ctx.x[:, 0] - ctx.x[:, 1])
        a = ms_coef(self.p["avg_ms"], ctx.fs)
        f = lambda v: signal.lfilter([1 - a], [1, -a], v)  # noqa: E731
        mf = f(M * M) / (f(M * M) + f(S * S) + 1e-20)
        lam = self.p["min"] + (self.p["max"] - self.p["min"]) * mf
        d = ctx.sig["det"]
        mx = d.max(axis=0, keepdims=True)
        ctx.sig["link"] = (1 - lam) * d + lam * mx
        ctx.sig["link_lambda"] = lam


# =============================================================================== windows
def _window_apply(ctx, w_ms):
    W = np.maximum(1, (w_ms * 1e-3 * ctx.fs).astype(np.int64))
    ctx.sig["window_ms"] = w_ms
    ctx.sig["hold"] = np.stack([K.sliding_max_var(np.ascontiguousarray(ctx.sig["link"][ch]), W)
                                for ch in range(2)])


@register("window", "none")
class NoWindow(Component):
    DOC = "No hold: release starts immediately (fastest, rides sub cycles)."

    def process(self, ctx):
        ctx.sig["hold"] = ctx.sig["link"]
        ctx.sig["window_ms"] = np.zeros(ctx.x.shape[0])


@register("window", "fixed")
class FixedWindow(Component):
    DOC = "Causal sliding-max hold of fixed length."
    CHARACTER = {"ms": (0.5, 15.0, "geo")}

    def process(self, ctx):
        _window_apply(ctx, np.full(ctx.x.shape[0], float(self.p["ms"])))


@register("window", "note")
class NoteWindow(Component):
    DOC = ("AL-1-'Timing'-like: hold = fraction * (period of a fixed note) * amount. "
           "Default B0 quarter period ~8.1 ms.")
    DEFAULTS = {"note_hz": 30.87, "fraction": 0.25}
    CHARACTER = {"amount": (0.06, 1.0, "lin")}

    def process(self, ctx):
        ms = 1000.0 * self.p["fraction"] / self.p["note_hz"] * self.p["amount"]
        _window_apply(ctx, np.full(ctx.x.shape[0], ms))


@register("window", "lf_tracked")
class LFTrackedWindow(Component):
    DOC = ("Wavelength-aware: hold >= mult * half-period of the dominant LF (<lp_hz) content, "
           "clamped [floor, max]; Character morphs from min_ms to that target. Optional second path "
           "(lf_path=1, x42-dpl style): one-pole low-pass at lf_path_hz, linked peak over the chain "
           "threshold, held lf_path_ms; the hold is the max of both.")
    DEFAULTS = {"lp_hz": 150.0, "mult": 1.15, "floor_ms": 5.0, "max_ms": 20.0,
                "min_ms": 0.5, "presence": 0.05, "glide_ms": 30.0, "sign_start": 1,
                "lf_path": 0, "lf_path_hz": 500.0, "lf_path_ms": 16.0}
    MAX_MS = 50.0   # the C++ engine sizes its hold buffers for this
    CHARACTER = {"amount": (0.25, 0.5, 1.0, "lin")}

    def process(self, ctx):
        mono = 0.5 * (ctx.x[:, 0] + ctx.x[:, 1])
        sos = signal.butter(4, self.p["lp_hz"], "low", fs=ctx.fs, output="sos")
        lf = signal.sosfilt(sos, mono)
        tgt = K.lf_halfperiod(lf, mono, ctx.fs, self.p["mult"], self.p["floor_ms"],
                              self.p["max_ms"], self.p["presence"], bool(self.p["sign_start"]))
        goal = self.p["min_ms"] + (tgt - self.p["min_ms"]) * self.p["amount"]
        a = ms_coef(self.p["glide_ms"], ctx.fs)
        w = signal.lfilter([1 - a], [1, -a], goal, zi=[goal[0] * a])[0]
        _window_apply(ctx, w)
        if self.p["lf_path"]:
            # issue #21: a low-passed path with a longer hold, combined with the main path by max
            # (gain = min), as x42-dpl does. Fully linked.
            n = ctx.x.shape[0]
            c = 1 - np.exp(-2 * np.pi * self.p["lf_path_hz"] / ctx.fs)
            lp = signal.lfilter([c], [1, -(1 - c)], ctx.x, axis=0)
            req = _db_over(np.abs(lp).max(axis=1), ctx.thr_db)
            W = max(1, int(min(self.p["lf_path_ms"], self.MAX_MS) * 1e-3 * ctx.fs))
            lf = K.sliding_max_var(np.ascontiguousarray(req), np.full(n, W, dtype=np.int64))
            ctx.sig["hold"] = np.maximum(ctx.sig["hold"], lf[None, :])


# =============================================================================== releases
@register("release", "one_pole")
class OnePoleRelease(Component):
    DOC = "Single exponential release (instant attack)."
    CHARACTER = {"release_ms": (20.0, 11.0 * 10 ** 0.5, 45.0, "geo")}      # 34.8 ms at 50 %

    def process(self, ctx):
        a = ms_coef(self.p["release_ms"], ctx.fs)
        ctx.sig["env"] = np.stack([K.release_onepole(np.ascontiguousarray(h), 0.0, a)
                                   for h in ctx.sig["hold"]])


@register("release", "dual")
class DualRelease(Component):
    DOC = "max(fast env, slow sustain env): transients recover fast, dense passages slowly."
    DEFAULTS = {"sustain_att_ms": 60.0}
    CHARACTER = {"fast_ms": (15.0, 15.0 * (80 / 15) ** 0.5, 45.0, "geo"),
                 "slow_ms": (250.0, 250.0 * 3.6 ** 0.5, 550.0, "geo")}    # 34.6 and 474 ms at 50 %

    def process(self, ctx):
        f, s1, s2 = (ms_coef(self.p[k], ctx.fs) for k in ("fast_ms", "sustain_att_ms", "slow_ms"))
        ctx.sig["env"] = np.stack([K.release_dual(np.ascontiguousarray(h), f, s1, s2)
                                   for h in ctx.sig["hold"]])


@register("release", "crest")
class CrestRelease(Component):
    DOC = ("Release time from the input's short-term crest factor: spiky (high crest) -> fast, "
           "dense (low crest) -> slow.")
    DEFAULTS = {"crest_lo_db": 6.0, "crest_hi_db": 14.0, "rms_ms": 40.0}
    CHARACTER = {"fast_ms": (15.0, 30.0, 40.0, "geo"),
                 "slow_ms": (150.0, 150.0 * (700 / 150) ** 0.5, 400.0, "geo")}    # 324 ms at 50 %

    def process(self, ctx):
        a = ms_coef(self.p["rms_ms"], ctx.fs)
        mono = np.abs(ctx.x).max(axis=1)
        pk = K.release_onepole(mono, 0.0, a)
        rms = np.sqrt(signal.lfilter([1 - a], [1, -a], mono ** 2) + 1e-20)
        crest = 20 * np.log10(np.maximum(pk, 1e-9) / rms)
        t = np.clip((crest - self.p["crest_lo_db"]) / (self.p["crest_hi_db"] - self.p["crest_lo_db"]), 0, 1)
        rel_ms = self.p["slow_ms"] * (self.p["fast_ms"] / self.p["slow_ms"]) ** t
        a_arr = np.exp(-1.0 / (rel_ms * 1e-3 * ctx.fs))
        ctx.sig["env"] = np.stack([K.release_variable(np.ascontiguousarray(h), a_arr)
                                   for h in ctx.sig["hold"]])


# =============================================================================== smoothers
@register("smoother", "none")
class NoSmoother(Component):
    DOC = "Raw envelope (corners in the gain signal). Baseline only."

    def process(self, ctx):
        ctx.sig["gr"] = ctx.sig["env"]


@register("smoother", "cascade")
class CascadeSmoother(Component):
    DOC = "N identical one-poles: critically damped, C^(N-1) gain, never overshoots."
    DEFAULTS = {"order": 2}
    CHARACTER = {"tau_ms": (0.25, 0.15 * 8 ** 0.5, 1.2, "geo")}      # 0.42 ms at 50 %

    def process(self, ctx):
        a = ms_coef(self.p["tau_ms"], ctx.fs)
        ctx.sig["gr"] = np.stack([K.smooth_cascade(np.ascontiguousarray(e), a, int(self.p["order"]))
                                  for e in ctx.sig["env"]])


@register("smoother", "slew_jerk")
class SlewJerkSmoother(Component):
    DOC = "AL-1 Mode 1-like: asymmetric dB slew limits + bounded jerk (velocity change)."
    DEFAULTS = {"lead_ms": 0.1}
    CHARACTER = {"att_db_per_ms": (8.0, 1.5, "geo"), "rel_db_per_ms": (0.4, 0.05, "geo"),
                 "jerk_db_per_ms2": (40.0, 3.0, "geo")}

    def process(self, ctx):
        spm = ctx.fs / 1000.0
        att = self.p["att_db_per_ms"] / spm
        rel = self.p["rel_db_per_ms"] / spm
        jerk = self.p["jerk_db_per_ms2"] / spm ** 2
        lead = max(1.0, self.p["lead_ms"] * spm)
        ctx.sig["gr"] = np.stack([K.smooth_slew_jerk(np.ascontiguousarray(e), att, rel, jerk, lead)
                                  for e in ctx.sig["env"]])


class _Shaped(Component):
    SHAPE = 0
    DEFAULTS = {"post_ms": 0.2}
    CHARACTER = {"len_ms": (0.3, 3.0, "geo")}

    def process(self, ctx):
        L = max(1.0, self.p["len_ms"] * 1e-3 * ctx.fs)
        a = ms_coef(self.p["post_ms"], ctx.fs)
        ctx.sig["gr"] = np.stack([K.smooth_shaped(np.ascontiguousarray(e), L, self.SHAPE, a)
                                  for e in ctx.sig["env"]])


@register("smoother", "raised_cosine")
class RaisedCosineSmoother(_Shaped):
    DOC = "Causal raised-cosine attack glides (AL-1 Envelope 1-like); overshoot goes to TP stage."
    SHAPE = 0


@register("smoother", "smoothstep")
class SmoothstepSmoother(_Shaped):
    DOC = "Causal smoothstep attack glides (AL-1 Envelope 2-like)."
    SHAPE = 1


# =============================================================================== TP stages
def _rbj_hp(fc, fs, Q):
    w0 = 2 * np.pi * fc / fs
    c, al = np.cos(w0), np.sin(w0) / (2 * Q)
    a0 = 1 + al
    return (np.array([(1 + c) / 2, -(1 + c), (1 + c) / 2]) / a0,
            np.array([1.0, -2 * c / a0, (1 - al) / a0]))


def _tp_per_sample(y, os_):
    n = len(y)
    up = np.abs(signal.resample_poly(y, os_, 1, axis=0))[: n * os_]
    tp = up.max(axis=1).reshape(n, os_).max(axis=1)
    tp = np.maximum(tp, np.concatenate([[0.0], tp[:-1]]))
    return np.maximum(tp, np.abs(y).max(axis=1))


@register("tp", "none")
class NoTP(Component):
    DOC = "No ceiling enforcement (stage-1 only). For listening to stage 1 in isolation."

    def process(self, ctx):
        ctx.sig["out"] = ctx.sig["y"]
        ctx.sig["tp_gr"] = np.zeros(len(ctx.x))


@register("tp", "hard_clip")
class HardClipTP(Component):
    DOC = "Sample-rate hard clip at ceiling. Zero latency, aliases, misses ISPs. Baseline."

    def process(self, ctx):
        c = 10 ** (ctx.ceiling_db / 20)
        y = ctx.sig["y"]
        ctx.sig["out"] = np.clip(y, -c, c)
        ctx.sig["tp_gr"] = np.maximum(0, 20 * np.log10(np.maximum(np.abs(y).max(1), 1e-12) / c))


def hf_corner_hz(hf_hz, fs):
    """Corner of the TP stage's HF-adaptive guard. hf_hz 0 = automatic: 19 kHz from 48 kHz up, 17 kHz
    below. The 4x TP FIR is designed at 48 kHz (flat to 20 kHz), so at 44.1 kHz it is flat only to
    18.4 kHz and a 19 kHz guard leaves the ceiling short (#37). Any other value is used as given."""
    if hf_hz > 0:
        return hf_hz
    return 19000.0 if fs >= 48000 else 17000.0


@register("tp", "lookahead_hann")
class LookaheadHannTP(Component):
    DOC = ("Strict: causal 4x TP detector (sidechain only, shared 96-tap FIR; interp 1 refines its 4x "
           "points by parabolic interpolation, #44) -> sliding min over La -> Hann FIR. Gain is provably <= required at every detected point; audio never "
           "passes through OS filters. Latency = La-1 + 12.")
    DEFAULTS = {"la_ms": 0.5, "guard_db": 0.05, "hf_guard_db": 2.5, "hf_hz": 0.0, "hf_ms": 2.0,
                "interp": 1}

    def process(self, ctx):
        g, self.latency = self.gain(ctx.sig["y"], ctx.ceiling_db, ctx.fs)
        ctx.sig["out"] = ctx.sig["y"] * g[:, None]
        ctx.sig["tp_gr"] = -20 * np.log10(g)

    def gain(self, y, ceiling_db, fs):
        """Gain per sample of y, and the latency of computing it."""
        from .tpfir import DELAY, OS, tp_fir
        n = len(y)
        c = 10 ** ((ceiling_db - self.p["guard_db"]) / 20)
        yp = np.vstack([y, np.zeros((DELAY + 2, 2))])           # flush the detector tail
        tpc = K.tp_detect_causal(np.ascontiguousarray(yp[:, 0]), np.ascontiguousarray(yp[:, 1]),
                                 tp_fir(), OS, DELAY, bool(self.p["interp"]))
        # HF-adaptive guard: 4x interpolation is ambiguous near Nyquist, so add margin in
        # proportion to the share of energy above hf_hz (zero for normal program material)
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


@register("tp", "softclip_os")
class SoftClipOSTP(LookaheadHannTP):
    DOC = ("Oversampled C2 tanh soft-knee clip in the audio path, then the lookahead_hann stage. "
           "Filtering the clipped signal back to 1x rebuilds overshoot; the second stage holds the "
           "ceiling. Latency = 20 + lookahead_hann's.")
    DEFAULTS = {**LookaheadHannTP.DEFAULTS, "os": 4, "knee_db": 0.3}
    PAD = 10   # resample_poly's default filters span +-10 input samples (up) and +-10 (down)

    def process(self, ctx):
        y = ctx.sig["y"]
        n = len(y)
        os_ = int(self.p["os"])
        k = 10 ** ((ctx.ceiling_db - self.p["knee_db"]) / 20)
        c = 10 ** ((ctx.ceiling_db - self.p["guard_db"]) / 20)
        # zero-pad both ends so the oversampled signal near the edges is the real (zero-extended)
        # one, as a streaming implementation sees it; resample_poly alone treats it as zero there.
        # The second stage looks ahead into the clip's tail, so keep enough of that too.
        P = self.PAD
        tail = 64 + int(round(self.p["la_ms"] * 1e-3 * ctx.fs))
        up = signal.resample_poly(np.pad(y, ((P, P + tail), (0, 0))), os_, 1, axis=0)
        a = np.abs(up)
        shaped = np.where(a > k, k + (c - k) * np.tanh((a - k) / (c - k)), a)
        clipped = signal.resample_poly(np.sign(up) * shaped, 1, os_, axis=0)
        g, lat = self.gain(clipped, ctx.ceiling_db, ctx.fs)
        self.latency = 2 * P + lat
        ctx.sig["out"] = (clipped * g[:, None])[P:P + n]
        # GR readout: what the clip takes off the oversampled peak of each sample, plus the second
        # stage. (Comparing |in| with |out| sample by sample reads high wherever the filters move a
        # zero crossing.)
        shape = (len(g), os_ * 2)
        clip_gr = 20 * np.log10(np.maximum(a.reshape(shape).max(1), 1e-12) /
                                np.maximum(shaped.reshape(shape).max(1), 1e-12))
        ctx.sig["tp_gr"] = (clip_gr - 20 * np.log10(g))[P:P + n]
