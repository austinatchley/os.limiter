"""Numba kernels. Every kernel is a pure function over 1-D arrays with scalar state, i.e. the
exact shape of a real-time per-sample loop. Each one maps 1:1 to a C++ `process()` method."""
import numpy as np

try:
    from numba import njit
except ImportError:  # pragma: no cover
    def njit(*a, **k):
        if a and callable(a[0]):
            return a[0]
        return lambda f: f


# ----------------------------------------------------------------------------- windows
@njit(cache=True)
def sliding_max_var(v, W):
    """Causal sliding max over the last W[i] samples (monotonic deque in a ring buffer)."""
    n = v.shape[0]
    cap = 2
    for i in range(n):
        if W[i] + 2 > cap:
            cap = W[i] + 2
    idx = np.zeros(cap, dtype=np.int64)
    val = np.zeros(cap)
    head = 0
    tail = 0
    out = np.empty(n)
    for i in range(n):
        x = v[i]
        while tail > head and val[(tail - 1) % cap] <= x:
            tail -= 1
        idx[tail % cap] = i
        val[tail % cap] = x
        tail += 1
        w = W[i] if W[i] >= 1 else 1
        while idx[head % cap] <= i - w:
            head += 1
        out[i] = val[head % cap]
    return out


@njit(cache=True)
def lf_halfperiod(lf, mono, fs, mult, floor_ms, max_ms, presence, sign_start=False):
    """Zero-crossing half-period tracker on an LF-filtered sidechain.
    Returns target window length in ms per sample (fallback floor_ms when LF is absent).
    sign_start: count the first half-period from the first non-zero sign, so it is measured
    crossing to crossing instead of from stream start (issue #2; on by default in lf_tracked,
    window.sign_start=0 restores the original start-up)."""
    n = lf.shape[0]
    a_r = np.exp(-1.0 / (0.050 * fs))
    out = np.empty(n)
    lf_ms = 1e-12
    bb_ms = 1e-12
    last = 0.0
    since = 0
    half = 10.0
    for i in range(n):
        v = lf[i]
        m = mono[i]
        lf_ms = a_r * lf_ms + (1 - a_r) * v * v
        bb_ms = a_r * bb_ms + (1 - a_r) * m * m
        since += 1
        sg = 1.0 if v > 0 else (-1.0 if v < 0 else last)
        if sg != last and last != 0.0:
            hp = since * 1000.0 / fs
            if 2.5 < hp < 40.0:
                half = 0.7 * half + 0.3 * hp
            since = 0
        elif sign_start and last == 0.0 and sg != 0.0:
            since = 0
        last = sg
        t = mult * half if lf_ms > presence * bb_ms else floor_ms
        if t < floor_ms:
            t = floor_ms
        if t > max_ms:
            t = max_ms
        out[i] = t
    return out


# ----------------------------------------------------------------------------- release
@njit(cache=True)
def release_onepole(h, a_att, a_rel):
    n = h.shape[0]
    out = np.empty(n)
    e = 0.0
    for i in range(n):
        x = h[i]
        if x > e:
            e = x + (e - x) * a_att
        else:
            e = x + (e - x) * a_rel
        out[i] = e
    return out


@njit(cache=True)
def release_dual(h, a_rf, a_sa, a_rs):
    """max(fast env [instant attack, fast release], sustain env [slow attack, slow release])."""
    n = h.shape[0]
    out = np.empty(n)
    f = 0.0
    s = 0.0
    for i in range(n):
        x = h[i]
        f = x if x >= f else x + (f - x) * a_rf
        s = x + (s - x) * (a_sa if x > s else a_rs)
        out[i] = f if f > s else s
    return out


@njit(cache=True)
def release_variable(h, a_rel_arr):
    """Instant attack, per-sample release coefficient (program-dependent)."""
    n = h.shape[0]
    out = np.empty(n)
    e = 0.0
    for i in range(n):
        x = h[i]
        e = x if x >= e else x + (e - x) * a_rel_arr[i]
        out[i] = e
    return out


# ----------------------------------------------------------------------------- smoothers
@njit(cache=True)
def smooth_cascade(e, a, order):
    """N identical one-poles = critically damped Nth order. C^(N-1) gain trajectory."""
    n = e.shape[0]
    out = np.empty(n)
    st = np.zeros(8)
    for i in range(n):
        u = e[i]
        for k in range(order):
            st[k] = u + (st[k] - u) * a
            u = st[k]
        out[i] = u
    return out


@njit(cache=True)
def smooth_slew_jerk(e, att_rate, rel_rate, jerk, lead):
    """AL-1 'Mode 1'-like: dB-domain velocity control with asymmetric slew limits and a
    bounded change of velocity per sample (jerk). Rates are dB/sample, jerk dB/sample^2."""
    n = e.shape[0]
    out = np.empty(n)
    g = 0.0
    v = 0.0
    for i in range(n):
        vd = (e[i] - g) / lead
        if vd > att_rate:
            vd = att_rate
        if vd < -rel_rate:
            vd = -rel_rate
        dv = vd - v
        if dv > jerk:
            dv = jerk
        if dv < -jerk:
            dv = -jerk
        v += dv
        g += v
        if g < 0.0:
            g = 0.0
            v = 0.0
        out[i] = g
    return out


@njit(cache=True)
def smooth_shaped(e, L, shape, a_post):
    """Causal shaped attack transitions (AL-1 'Envelope'-like): when more GR is needed, glide
    from the current value to the new target over L samples along a raised-cosine (shape=0) or
    smoothstep (shape=1) curve, retriggering on higher targets. Release follows e directly.
    A final one-pole (a_post) rounds the release corner."""
    n = e.shape[0]
    out = np.empty(n)
    cur = 0.0
    start = 0.0
    goal = 0.0
    ph = 1.0
    inc = 1.0 / L
    post = 0.0
    for i in range(n):
        t = e[i]
        if t > goal + 1e-9:
            start = cur
            goal = t
            ph = 0.0
        if ph < 1.0:
            ph += inc
            if ph > 1.0:
                ph = 1.0
            if shape == 0:
                s = 0.5 - 0.5 * np.cos(np.pi * ph)
            else:
                s = ph * ph * (3.0 - 2.0 * ph)
            cur = start + (goal - start) * s
        else:
            cur = t
            goal = t
        post = cur + (post - cur) * a_post
        out[i] = post
    return out


# ----------------------------------------------------------------------------- true peak
@njit(cache=True)
def _parabola_peak(y0, y1, y2):
    """Largest value, within half a 4x step either side of the middle point, of the parabola through
    three consecutive |u| points (#44: the 4x grid reads between-point peaks low by up to 0.17 dB at
    fs/4). Never below y1, and continuous in its inputs: no local-maximum test whose outcome could
    flip on rounding, e.g. on the exact ties of a tone locked to fs/4."""
    b = 0.5 * (y2 - y0)
    d = y0 - 2.0 * y1 + y2
    pk = y1
    e = y1 - 0.5 * b + 0.125 * d          # parabola at -1/2
    if e > pk:
        pk = e
    e = y1 + 0.5 * b + 0.125 * d          # at +1/2
    if e > pk:
        pk = e
    if d < 0.0 and abs(b) <= -0.5 * d:    # vertex within +-1/2
        e = y1 - 0.5 * b * b / d
        if e > pk:
            pk = e
    return pk


@njit(cache=True)
def tp_detect_causal(yl, yr, h, os_, delay, interp):
    """Causal polyphase TP detector. out[n] covers audio sample n-delay +- ~0.9 samples:
    max(raw[n], raw[n-1], |y[n-delay]|) over both channels, where raw[n] is the largest |phase
    output| at n. With interp, each channel keeps its last two 4x points, and each point
    os*n-1 .. os*n+os-2 also contributes the peak of the parabola through it and its neighbours
    (_parabola_peak); the newest point (os*n+os-1) is read plain and refined at n+1. No extra latency."""
    n = yl.shape[0]
    taps = h.shape[0]
    per = taps // os_
    out = np.empty(n)
    a = np.zeros((2, os_ + 2))   # [ch][u(os*n-2), u(os*n-1), u(os*n) .. u(os*n+os-1)], magnitudes
    prev = 0.0
    for i in range(n):
        raw = 0.0
        for k in range(os_):
            sl = 0.0
            sr = 0.0
            for j in range(per):
                idx = i - j
                if idx < 0:
                    break
                c = h[k + os_ * j]
                sl += c * yl[idx]
                sr += c * yr[idx]
            a[0, k + 2] = abs(sl)
            a[1, k + 2] = abs(sr)
            if abs(sl) > raw:
                raw = abs(sl)
            if abs(sr) > raw:
                raw = abs(sr)
        if interp:
            for ch in range(2):
                for m in range(1, os_ + 1):
                    pk = _parabola_peak(a[ch, m - 1], a[ch, m], a[ch, m + 1])
                    if pk > raw:
                        raw = pk
                a[ch, 0] = a[ch, os_]
                a[ch, 1] = a[ch, os_ + 1]
        v = raw if raw > prev else prev
        d = i - delay
        if d >= 0:
            if abs(yl[d]) > v:
                v = abs(yl[d])
            if abs(yr[d]) > v:
                v = abs(yr[d])
        out[i] = v
        prev = raw
    return out


@njit(cache=True)
def hf_fraction(yl, yr, b, a, a_env):
    """sqrt(E_hf / E_total) per sample: 4th-order HP (two biquads, TDF-II) on L and R,
    one-pole energy envelopes. Drives the TP stage's HF-adaptive guard."""
    n = yl.shape[0]
    out = np.empty(n)
    z = np.zeros((2, 2, 2))   # [ch][section][state]
    eh = 0.0
    et = 0.0
    for i in range(n):
        hsum = 0.0
        tsum = 0.0
        for ch in range(2):
            x = yl[i] if ch == 0 else yr[i]
            tsum += x * x
            u = x
            for s in range(2):
                y = b[s, 0] * u + z[ch, s, 0]
                z[ch, s, 0] = b[s, 1] * u - a[s, 1] * y + z[ch, s, 1]
                z[ch, s, 1] = b[s, 2] * u - a[s, 2] * y
                u = y
            hsum += u * u
        eh = a_env * eh + (1 - a_env) * hsum
        et = a_env * et + (1 - a_env) * tsum
        out[i] = np.sqrt(eh / (et + 1e-20))
    return out
