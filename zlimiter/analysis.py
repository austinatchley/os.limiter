"""Measurements. Everything here is reference-free unless the signal carries probe metadata."""
import numpy as np
from scipy import signal


def db(x, floor=1e-12):
    return 20 * np.log10(np.maximum(np.abs(x), floor))


def true_peak_db(x, os_=4):
    up = signal.resample_poly(x, os_, 1, axis=0)
    return float(db(np.max(np.abs(up))))


def true_peak_ref_db(x, os_=16):
    """High-precision continuous-time TP reference (16x, long Kaiser FIR). Stricter than any
    4x BS.1770 meter, which can under-read near-Nyquist content by up to ~0.6 dB."""
    h = signal.firwin(16 * 64 + 1, 1 / os_, window=("kaiser", 12)) * os_
    d = (len(h) - 1) // 2
    m = 0.0
    for ch in range(x.shape[1] if x.ndim == 2 else 1):
        v = x[:, ch] if x.ndim == 2 else x
        u = signal.upfirdn(h, v, os_)[d:d + os_ * len(v)]
        m = max(m, float(np.max(np.abs(u))))
    return float(db(m))


def sample_peak_db(x):
    return float(db(np.max(np.abs(x))))


def _k_sos(fs):
    f0, G, Q = 1681.974450955533, 3.999843853973347, 0.7071752369554196
    K = np.tan(np.pi * f0 / fs)
    Vh = 10 ** (G / 20)
    Vb = Vh ** 0.4996667741545416
    a0 = 1 + K / Q + K * K
    s1 = [(Vh + Vb * K / Q + K * K) / a0, 2 * (K * K - Vh) / a0, (Vh - Vb * K / Q + K * K) / a0,
          1.0, 2 * (K * K - 1) / a0, (1 - K / Q + K * K) / a0]
    f0, Q = 38.13547087602444, 0.5003270373238773
    K = np.tan(np.pi * f0 / fs)
    d = 1 + K / Q + K * K
    s2 = [1.0, -2.0, 1.0, 1.0, 2 * (K * K - 1) / d, (1 - K / Q + K * K) / d]
    return np.array([s1, s2])


def lufs_i(x, fs):
    """ITU-R BS.1770-4 integrated loudness."""
    if x.ndim == 1:
        x = x[:, None]
    y = signal.sosfilt(_k_sos(fs), x, axis=0)
    blk, hop = int(0.4 * fs), int(0.1 * fs)
    if len(y) < blk:
        return float("-inf")
    n = 1 + (len(y) - blk) // hop
    p = np.cumsum(np.vstack([np.zeros((1, y.shape[1])), y ** 2]), axis=0)
    st = np.arange(n) * hop
    zs = ((p[st + blk] - p[st]) / blk).sum(axis=1)
    lk = -0.691 + 10 * np.log10(np.maximum(zs, 1e-20))
    g = zs[lk > -70]
    if not len(g):
        return float("-inf")
    rel = -0.691 + 10 * np.log10(g.mean()) - 10
    g2 = zs[(lk > -70) & (lk > rel)]
    return float(-0.691 + 10 * np.log10(g2.mean()))


def gain_modulation(gr_total_db, fs):
    """Spectrum of the gain signal itself. Gain wiggling at f_m puts sidebands f +- f_m on every
    component, so energy of the GR signal in a band is a direct, program-independent proxy for
    the modulation distortion the limiter creates there. Returns dB (power, rel 1 dB^2)."""
    g = gr_total_db - np.mean(gr_total_db)
    if np.allclose(g, 0):
        return {"gmod_lf": -200.0, "gmod_hf": -200.0}
    f, P = signal.welch(g, fs, nperseg=8192)
    band = lambda a, b: float(10 * np.log10(np.sum(P[(f >= a) & (f < b)]) * (f[1] - f[0]) + 1e-30))  # noqa
    return {"gmod_lf": band(20, 250), "gmod_hf": band(1000, fs / 2)}


def onsets(x, fs, min_gap_ms=80):
    """Simple energy-rise onset detector on the (pre-limiter) input."""
    m = np.abs(x).max(axis=1)
    a = np.exp(-1 / (0.005 * fs))
    env = signal.lfilter([1 - a], [1, -a], m)
    a2 = np.exp(-1 / (0.050 * fs))
    slow = signal.lfilter([1 - a2], [1, -a2], m)
    trig = (env > 2.0 * slow) & (env > 0.05 * m.max())
    idx = np.flatnonzero(trig & ~np.concatenate([[False], trig[:-1]]))
    out, last = [], -10 ** 9
    for i in idx:
        if i - last > min_gap_ms * 1e-3 * fs:
            out.append(int(i))
            last = i
    return np.array(out, dtype=int)


def punch(x_in, y_out, fs, ons):
    """Change in transient-to-body ratio at onsets, dB. 0 = transient shape preserved;
    negative = transients flattened relative to their tails."""
    if len(ons) == 0:
        return float("nan")
    a, b = int(0.010 * fs), (int(0.030 * fs), int(0.120 * fs))
    r = []
    for i in ons:
        if i + b[1] >= len(x_in):
            continue
        s = max(0, i - int(0.002 * fs))
        def tb(z):
            pk = np.abs(z[s:i + a]).max()
            body = np.sqrt(np.mean(z[i + b[0]:i + b[1]] ** 2)) + 1e-12
            return pk / body
        r.append(db(tb(y_out)) - db(tb(x_in)))
    return float(np.mean(r)) if r else float("nan")


def tone_level(y, fs, f, ref_f):
    """Level of the spectral line at f relative to ref_f (steady-state, last 75%)."""
    seg = y[len(y) // 4:].mean(axis=1) if y.ndim == 2 else y[len(y) // 4:]
    w = np.blackman(len(seg))
    S = np.abs(np.fft.rfft(seg * w))
    fr = np.fft.rfftfreq(len(seg), 1 / fs)
    pick = lambda q: S[np.argmin(np.abs(fr - q)) - 2: np.argmin(np.abs(fr - q)) + 3].max()  # noqa
    return float(db(pick(f) / pick(ref_f)))


def image_wander(gr):
    """Mean |GR_L - GR_R| (dB) while limiting: how much the limiter moves the stereo image."""
    act = gr.max(axis=0) > 0.05
    if not act.any():
        return 0.0
    return float(np.mean(np.abs(gr[0] - gr[1])[act]))


def measure(x_in_gained, out, ctx, fs, meta=None):
    meta = meta or {}
    gr = ctx.sig["gr"]
    total = gr.max(axis=0) + ctx.sig["tp_gr"]
    m = {
        "lufs_in": lufs_i(x_in_gained, fs),
        "lufs_out": lufs_i(out, fs),
        "tp_out": true_peak_db(out),
        "tp_ref16": true_peak_ref_db(out),
        "sp_out": sample_peak_db(out),
        "gr_max": float(gr.max()),
        "gr_mean_active": float(gr.max(0)[gr.max(0) > 0.01].mean()) if (gr.max(0) > 0.01).any() else 0.0,
        "tp_active_pct": float(100 * np.mean(ctx.sig["tp_gr"] > 0.01)),
        "tp_gr_max": float(ctx.sig["tp_gr"].max()),
        "image_wander": image_wander(gr),
        "latency": int(ctx.latency),
        "rt_factor": float((len(out) / fs) / max(ctx.sig["cpu_s"], 1e-9)),
    }
    m["lufs_delta"] = m["lufs_out"] - m["lufs_in"]
    m.update(gain_modulation(total, fs))
    ons = meta.get("onsets")
    if ons is None:
        ons = onsets(x_in_gained, fs)
    m["punch"] = punch(x_in_gained, out, fs, ons)
    for name, (f, ref) in meta.get("probes", {}).items():
        m[name] = tone_level(out, fs, f, ref)
    return m
