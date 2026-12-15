#!/usr/bin/env python3
"""
os_limiter.py - offline prototype of a zero-lookahead, smooth-trajectory mastering limiter.

Signal chain (per sample, no lookahead in the gain computer):

  x * inGain
    -> per-channel peak detector (dB over threshold, threshold = ceiling - tpHeadroom)
    -> stereo link (fixed amount, or auto: weighted by running L/R correlation)
    -> sub-bass window: causal sliding-max "hold" over W samples, where W follows the
       estimated half-period of the dominant LF content (wavelength-aware), scaled by Character
    -> program-dependent release: max(fast env, slow "sustain" env)
    -> critically damped smoothing: N cascaded identical one-poles (N=2 -> C1 gain, N=3 -> C2)
    -> apply gain (base rate)
    -> decoupled true-peak stage: 4x oversample -> C2 tanh soft-knee clip to ceiling -> downsample

Dependencies: numpy, scipy, soundfile (numba optional but ~50x faster: pip install numba)

Usage:
  python os_limiter.py in.wav out.wav --gain 2.0 --ceiling -0.6 --character 50 --link auto
  python os_limiter.py in.wav out.wav --gain 2.0 --null-out removed.wav --gr-out gr.wav
  python os_limiter.py --compare mine.wav prol2.wav      # align, level-match, null two renders
"""
import argparse
import sys

import numpy as np
import soundfile as sf
from scipy import signal

try:
    from numba import njit
except ImportError:  # pragma: no cover
    print("[info] numba not found - running pure Python loop (slow). pip install numba", file=sys.stderr)

    def njit(*a, **k):
        if a and callable(a[0]):
            return a[0]
        return lambda f: f


# --------------------------------------------------------------------------------------
# Helpers
# --------------------------------------------------------------------------------------
def db2lin(db):
    return 10.0 ** (db / 20.0)


def lin2db(x, floor=1e-12):
    return 20.0 * np.log10(np.maximum(np.abs(x), floor))


def one_pole_coef(ms, fs):
    """Coefficient a for y += (x - y) * (1 - a); time constant in ms (63% rise)."""
    if ms <= 0:
        return 0.0
    return float(np.exp(-1.0 / (ms * 1e-3 * fs)))


def true_peak_dbtp(x, os=4):
    """BS.1770-style true-peak estimate (4x polyphase oversampling)."""
    up = signal.resample_poly(x, os, 1, axis=0)
    return float(lin2db(np.max(np.abs(up))))


def k_weight_sos(fs):
    """BS.1770 K-weighting (pre-filter shelf + RLB high-pass) for arbitrary fs."""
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


def integrated_lufs(x, fs):
    """ITU-R BS.1770-4 integrated loudness (stereo, gated)."""
    y = signal.sosfilt(k_weight_sos(fs), x, axis=0)
    blk, hop = int(0.4 * fs), int(0.1 * fs)
    if len(y) < blk:
        return -np.inf
    n = 1 + (len(y) - blk) // hop
    p = np.cumsum(np.vstack([np.zeros((1, y.shape[1])), y ** 2]), axis=0)
    starts = np.arange(n) * hop
    z = (p[starts + blk] - p[starts]) / blk          # mean square per block/channel
    zs = z.sum(axis=1)
    l = -0.691 + 10 * np.log10(np.maximum(zs, 1e-20))
    g = zs[l > -70]
    if len(g) == 0:
        return -np.inf
    rel = -0.691 + 10 * np.log10(g.mean()) - 10
    g2 = zs[(l > -70) & (l > rel)]
    return float(-0.691 + 10 * np.log10(g2.mean()))


# --------------------------------------------------------------------------------------
# Real-time-shaped core: every state variable is a scalar or a preallocated ring buffer,
# so this function maps 1:1 onto a JUCE processBlock inner loop.
# --------------------------------------------------------------------------------------
@njit(cache=True)
def _core(xl, xr, lf, fs, thr_db, character,
          link_auto, link_amt, link_min, link_max, link_thr, link_slope,
          w_min_ms, w_max_ms, rel_fast_ms, rel_slow_ms, sustain_att_ms,
          smooth_ms, smooth_order, gr_out, w_out, link_out):
    n = xl.shape[0]
    LN10_20 = np.log(10.0) / 20.0

    # --- coefficients -------------------------------------------------------------
    a_rf = np.exp(-1.0 / (rel_fast_ms * 1e-3 * fs))
    a_rs = np.exp(-1.0 / (rel_slow_ms * 1e-3 * fs))
    a_sa = np.exp(-1.0 / (sustain_att_ms * 1e-3 * fs))
    a_sm = np.exp(-1.0 / (smooth_ms * 1e-3 * fs)) if smooth_ms > 0 else 0.0
    a_corr = np.exp(-1.0 / (0.100 * fs))      # 100 ms correlation averaging
    a_lfr = np.exp(-1.0 / (0.050 * fs))       # 50 ms LF / broadband rms trackers
    a_w = np.exp(-1.0 / (0.030 * fs))         # 30 ms glide on window length
    a_hp = 0.7                                # per-crossing smoothing of half-period est.

    # --- state --------------------------------------------------------------------
    cap = int(w_max_ms * 1e-3 * fs) + 2
    dq_idx = np.zeros((2, cap), dtype=np.int64)  # monotonic deque (ring) per channel
    dq_val = np.zeros((2, cap))
    head = np.zeros(2, dtype=np.int64)
    tail = np.zeros(2, dtype=np.int64)            # number of items = tail - head
    f_env = np.zeros(2)
    s_env = np.zeros(2)
    sm = np.zeros((2, 4))                         # up to 4th-order smoother state

    pLL = 1e-12
    pRR = 1e-12
    pLR = 0.0
    lf_ms = 1e-12
    bb_ms = 1e-12
    last_sign = 0.0
    since_zc = 0
    half_ms = 10.0
    w_ms_s = w_min_ms

    req = np.zeros(2)
    lnk = np.zeros(2)

    for i in range(n):
        L = xl[i]
        R = xr[i]

        # ---- 1. detector: dB over threshold (sample peak; ISPs are the TP stage's job) --
        aL = abs(L)
        aR = abs(R)
        req[0] = 20.0 * np.log10(aL) - thr_db if aL > 1e-9 else 0.0
        req[1] = 20.0 * np.log10(aR) - thr_db if aR > 1e-9 else 0.0
        if req[0] < 0.0:
            req[0] = 0.0
        if req[1] < 0.0:
            req[1] = 0.0

        # ---- 2. stereo link -------------------------------------------------------------
        pLL = a_corr * pLL + (1 - a_corr) * L * L
        pRR = a_corr * pRR + (1 - a_corr) * R * R
        pLR = a_corr * pLR + (1 - a_corr) * L * R
        rho = pLR / np.sqrt(pLL * pRR + 1e-20)
        if link_auto:
            # correlated (mono-ish) -> full link (no image wander);
            # decorrelated/wide -> partial unlink so a loud side doesn't duck the quiet side
            # AL-1-style shape: link starts at threshold, rises with curvature `slope`,
            # bounded to [min, max]
            c = (rho - link_thr) / (1.0 - link_thr)
            if c < 0.0:
                c = 0.0
            if c > 1.0:
                c = 1.0
            lam = link_min + (link_max - link_min) * c ** link_slope
        else:
            lam = link_amt
        mx = req[0] if req[0] > req[1] else req[1]
        lnk[0] = (1 - lam) * req[0] + lam * mx
        lnk[1] = (1 - lam) * req[1] + lam * mx
        link_out[i] = lam

        # ---- 3. wavelength-aware window (half-period of dominant LF content) ---------
        v = lf[i]
        lf_ms = a_lfr * lf_ms + (1 - a_lfr) * v * v
        m = 0.5 * (L + R)
        bb_ms = a_lfr * bb_ms + (1 - a_lfr) * m * m
        since_zc += 1
        sg = 1.0 if v > 0 else (-1.0 if v < 0 else last_sign)
        if sg != last_sign and last_sign != 0.0:
            hp = since_zc * 1000.0 / fs
            if hp > 2.5 and hp < 40.0:            # 12.5 Hz .. 200 Hz half-periods
                half_ms = a_hp * half_ms + (1 - a_hp) * hp
            since_zc = 0
        last_sign = sg
        lf_present = lf_ms > 0.05 * bb_ms            # LF within ~13 dB of broadband
        w_target = 1.15 * half_ms if lf_present else 5.0
        if w_target < 5.0:
            w_target = 5.0
        if w_target > w_max_ms:
            w_target = w_max_ms
        w_goal = w_min_ms + (w_target - w_min_ms) * character
        w_ms_s = a_w * w_ms_s + (1 - a_w) * w_goal
        W = int(w_ms_s * 1e-3 * fs)
        if W < 1:
            W = 1
        if W > cap - 1:
            W = cap - 1
        w_out[i] = w_ms_s

        for ch in range(2):
            # ---- 4. causal sliding max over last W samples (monotonic deque) ---------
            val = lnk[ch]
            while tail[ch] > head[ch] and dq_val[ch, (tail[ch] - 1) % cap] <= val:
                tail[ch] -= 1
            dq_idx[ch, tail[ch] % cap] = i
            dq_val[ch, tail[ch] % cap] = val
            tail[ch] += 1
            while dq_idx[ch, head[ch] % cap] <= i - W:
                head[ch] += 1
            h = dq_val[ch, head[ch] % cap]

            # ---- 5. program-dependent release --------------------------------------
            # fast env: instant attack, short release (transients)
            if h >= f_env[ch]:
                f_env[ch] = h
            else:
                f_env[ch] = h + (f_env[ch] - h) * a_rf
            # sustain env: slow attack, long release (dense sections release slowly)
            if h > s_env[ch]:
                s_env[ch] = h + (s_env[ch] - h) * a_sa
            else:
                s_env[ch] = h + (s_env[ch] - h) * a_rs
            e = f_env[ch] if f_env[ch] > s_env[ch] else s_env[ch]

            # ---- 6. critically damped smoothing (cascade of identical one-poles) -----
            u = e
            for k in range(smooth_order):
                sm[ch, k] = u + (sm[ch, k] - u) * a_sm
                u = sm[ch, k]
            gr_out[ch, i] = u

    # gain in linear: exp(-gr * ln10/20)
    return LN10_20


def tp_softclip(x, ceiling_db, knee_db, guard_db):
    """C2-continuous soft knee: identity below knee, tanh asymptote to (ceiling-guard).
    tanh''(0)=0, so value, slope and curvature are continuous at the knee."""
    k = db2lin(ceiling_db - knee_db)
    c = db2lin(ceiling_db - guard_db)
    a = np.abs(x)
    y = np.where(a > k, k + (c - k) * np.tanh((a - k) / (c - k)), a)
    return np.sign(x) * y


def tp_gain_lookahead(y, fs, ceiling_db, guard_db, la_ms, os_factor=4):
    """Strict TP stage: 4x true-peak detector -> required gain per base-rate sample ->
    causal sliding-min over La samples -> raised-cosine (Hann) FIR of the same length.
    Because the Hann FIR is a convex combination of La sliding-min values that each include
    sample n, the smoothed gain is <= the required gain at every sample (guaranteed, not hoped).
    Returns (gain, delay_samples). The audio must be delayed by delay_samples."""
    from scipy.ndimage import minimum_filter1d
    n = len(y)
    c = db2lin(ceiling_db - guard_db)
    up = np.abs(signal.resample_poly(y, os_factor, 1, axis=0))[: n * os_factor]
    tp = up.max(axis=1).reshape(n, os_factor).max(axis=1)      # linked, per base sample
    tp = np.maximum(tp, np.concatenate([[0.0], tp[:-1]]))      # cover the gap n-1 -> n
    tp = np.maximum(tp, np.abs(y).max(axis=1))
    g_req = np.minimum(1.0, c / np.maximum(tp, 1e-12))
    La = max(2, int(round(la_ms * 1e-3 * fs)))
    # causal sliding min: gmin[m] = min(g_req[m-La+1 .. m])
    gmin = minimum_filter1d(g_req, La, origin=(La - 1) // 2, mode="nearest")
    w = np.hanning(La + 2)[1:-1]
    w /= w.sum()
    g = signal.lfilter(w, [1.0], np.concatenate([gmin, np.ones(La)]))[La - 1:La - 1 + n]
    # g[n] (aligned to audio delayed by La-1) uses gmin[n .. n+La-1] -> each includes n
    return g, La - 1


def process(x, fs, gain_db=0.0, ceiling_db=-0.6, character=0.5, link="auto", link_amt=1.0,
            tp_headroom_db=0.3, tp_knee_db=0.3, tp_guard_db=0.05, os_factor=4, smooth_order=2,
            tp_mode="strict", tp_lookahead_ms=0.5, link_min=0.5, link_max=1.0, link_thr=0.0,
            link_slope=1.0, return_debug=False):
    if x.ndim == 1:
        x = np.stack([x, x], axis=1)
    x = x[:, :2].astype(np.float64) * db2lin(gain_db)
    c = float(np.clip(character, 0.0, 1.0))

    # Character macro -> internal time constants (all monotone, all perceptually spaced)
    w_min_ms = 0.5                                   # punchy end: almost no hold
    w_max_ms = 20.0                                  # never hold longer than 20 ms
    rel_fast_ms = 15.0 * (80.0 / 15.0) ** c          # 15 -> 80 ms (geometric)
    rel_slow_ms = 250.0 * (900.0 / 250.0) ** c       # 250 -> 900 ms
    sustain_att_ms = 60.0
    smooth_ms = 0.15 * (1.2 / 0.15) ** c             # 0.15 -> 1.2 ms per pole
    thr_db = ceiling_db - tp_headroom_db

    # LF sidechain for wavelength estimate (causal 4th-order LP @ 150 Hz, mono)
    sos_lf = signal.butter(4, 150.0, "low", fs=fs, output="sos")
    lf = signal.sosfilt(sos_lf, 0.5 * (x[:, 0] + x[:, 1]))

    n = len(x)
    gr = np.zeros((2, n))
    w_trace = np.zeros(n)
    link_trace = np.zeros(n)
    _core(np.ascontiguousarray(x[:, 0]), np.ascontiguousarray(x[:, 1]), lf, float(fs), thr_db, c,
          link == "auto", float(link_amt), link_min, link_max, link_thr, link_slope,
          w_min_ms, w_max_ms, rel_fast_ms, rel_slow_ms, sustain_att_ms,
          smooth_ms, int(smooth_order), gr, w_trace, link_trace)

    y = x * db2lin(-gr.T)

    # Decoupled true-peak stage. resample_poly is linear-phase & offline-centred (zero net delay);
    # in JUCE this becomes juce::dsp::Oversampling with reported latency.
    if tp_mode == "strict":
        # (offline we keep the file time-aligned; in the plugin this is reported latency)
        g, _ = tp_gain_lookahead(y, fs, ceiling_db, tp_guard_db, tp_lookahead_ms, os_factor)
        # Oversampling lives only in the detector sidechain: the audio path never passes
        # through up/down filters, so there is no transition-band coloration at Nyquist.
        out = y * g[:, None]
        tp_gr_db = -lin2db(g)
    elif os_factor > 1:
        tp_gr_db = np.zeros(n)
        up = signal.resample_poly(y, os_factor, 1, axis=0)
        up = tp_softclip(up, ceiling_db, tp_knee_db, tp_guard_db)
        out = signal.resample_poly(up, 1, os_factor, axis=0)[:n]
    else:
        tp_gr_db = np.zeros(n)
        out = tp_softclip(y, ceiling_db, tp_knee_db, tp_guard_db)

    if return_debug:
        return out, x, gr, w_trace, link_trace, tp_gr_db
    return out


# --------------------------------------------------------------------------------------
# Analysis / comparison
# --------------------------------------------------------------------------------------
def report(name, x, fs):
    print(f"  {name:<10} LUFS-I {integrated_lufs(x, fs):7.2f}   sample peak {lin2db(np.max(np.abs(x))):6.2f} dBFS"
          f"   true peak {true_peak_dbtp(x):6.2f} dBTP")


def compare(a_path, b_path, out_null=None):
    a, fsa = sf.read(a_path, always_2d=True)
    b, fsb = sf.read(b_path, always_2d=True)
    assert fsa == fsb, "sample rates differ"
    a, b = a[:, :2], b[:, :2]
    # latency alignment via cross-correlation of first 10 s (mono)
    seg = min(len(a), len(b), 10 * fsa)
    am, bm = a[:seg].mean(1), b[:seg].mean(1)
    xc = signal.correlate(bm, am, mode="full", method="fft")
    lag = int(np.argmax(xc) - (seg - 1))
    if lag > 0:
        b = b[lag:]
    elif lag < 0:
        a = a[-lag:]
    n = min(len(a), len(b))
    a, b = a[:n], b[:n]
    # least-squares gain match
    g = float(np.sum(a * b) / np.sum(b * b))
    d = a - g * b
    print(f"lag {lag} samples, gain match {lin2db(g):+.3f} dB")
    report("A", a, fsa)
    report("B", b, fsa)
    print(f"  null depth (RMS diff rel. A): {lin2db(np.sqrt(np.mean(d**2)) / np.sqrt(np.mean(a**2))):.1f} dB")
    if out_null:
        sf.write(out_null, d.astype(np.float32), fsa, subtype="FLOAT")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("input")
    p.add_argument("output", nargs="?")
    p.add_argument("--compare", action="store_true", help="compare INPUT (mine) vs OUTPUT (reference)")
    p.add_argument("--gain", type=float, default=0.0, help="input gain dB")
    p.add_argument("--ceiling", type=float, default=-0.6, help="output ceiling dBTP")
    p.add_argument("--character", type=float, default=50.0, help="0 = punchy .. 100 = sub-safe")
    p.add_argument("--link", default="auto", help="'auto' or a fixed 0..100 %%")
    p.add_argument("--link-min", type=float, default=50.0, help="auto link: minimum %% (0 = dual mono when wide)")
    p.add_argument("--link-max", type=float, default=100.0, help="auto link: maximum %%")
    p.add_argument("--link-thr", type=float, default=0.0, help="auto link: correlation where linking starts (-1..1)")
    p.add_argument("--link-slope", type=float, default=1.0, help="auto link: curve exponent (>1 = link only when very correlated)")
    p.add_argument("--order", type=int, default=2, choices=[1, 2, 3, 4], help="smoother order (2=C1, 3=C2)")
    p.add_argument("--tp-headroom", type=float, default=0.3, help="primary threshold below ceiling, dB")
    p.add_argument("--tp-guard", type=float, default=0.05, help="soft-clip asymptote below ceiling, dB")
    p.add_argument("--tp-mode", default="strict", choices=["strict", "clip"],
                   help="strict: 0.5 ms TP-only lookahead (guaranteed ceiling); clip: zero-latency soft clip")
    p.add_argument("--tp-lookahead", type=float, default=0.5, help="TP-stage lookahead, ms (strict mode)")
    p.add_argument("--os", type=int, default=4, help="TP stage oversampling factor")
    p.add_argument("--null-out", help="write (output - gained input): what the limiter removed")
    p.add_argument("--gr-out", help="write gain reduction (dB, negative) as a float wav for inspection")
    p.add_argument("--bits", type=int, default=24, choices=[16, 24, 32])
    a = p.parse_args()

    if a.compare:
        compare(a.input, a.output, a.null_out)
        return

    x, fs = sf.read(a.input, always_2d=True)
    link = "auto" if a.link == "auto" else "fixed"
    link_amt = 1.0 if link == "auto" else float(a.link) / 100.0
    y, xg, gr, w, lk, tpgr = process(x, fs, a.gain, a.ceiling, a.character / 100.0, link, link_amt,
                                     a.tp_headroom, tp_guard_db=a.tp_guard, os_factor=a.os,
                                     smooth_order=a.order, tp_mode=a.tp_mode,
                                     tp_lookahead_ms=a.tp_lookahead, link_min=a.link_min / 100,
                                     link_max=a.link_max / 100, link_thr=a.link_thr,
                                     link_slope=a.link_slope, return_debug=True)
    print(f"{a.input}  ({fs} Hz, {len(x) / fs:.1f} s)")
    report("input", x, fs)
    report("gained", xg, fs)
    report("output", y, fs)
    grmax = gr.max(axis=0)
    act = grmax > 0.01
    print(f"  GR: max {grmax.max():.2f} dB, mean-while-active {grmax[act].mean() if act.any() else 0:.2f} dB,"
          f" active {100 * act.mean():.1f}% of time")
    print(f"  TP stage GR: max {tpgr.max():.2f} dB, active {100 * (tpgr > 0.01).mean():.2f}% of time")
    print(f"  window: median {np.median(w):.1f} ms   auto-link: mean {lk.mean():.2f}")
    tp = true_peak_dbtp(y)
    if tp > a.ceiling + 0.01:
        print(f"  WARNING: true peak {tp:.2f} dBTP exceeds ceiling; raise --tp-guard")

    subtype = {16: "PCM_16", 24: "PCM_24", 32: "FLOAT"}[a.bits]
    if a.output:
        sf.write(a.output, y.astype(np.float32), fs, subtype=subtype)
    if a.null_out:
        sf.write(a.null_out, (y - xg).astype(np.float32), fs, subtype="FLOAT")
    if a.gr_out:
        sf.write(a.gr_out, np.column_stack([-gr.T, -tpgr]).astype(np.float32), fs, subtype="FLOAT")


if __name__ == "__main__":
    main()
