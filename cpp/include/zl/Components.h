// zl::Components - swappable stage implementations. Each mirrors the Python kernel of the same
// name in zlimiter/components.py + kernels.py; tests/test_parity.py nulls them against each other.
//
// Contract: every component has
//   void prepare(double fs, int maxBlock, double character, const SlotConfig&)  // may allocate
//   void configure(double fs, double character, const SlotConfig&)             // RT-safe, keeps state
//   void reset()
//   void process(Block&)                                                       // RT-safe
//   int latency() const
// Stages communicate through Block's per-block scratch arrays (all dB of GR required, >= 0).
#pragma once
#include <array>
#include <variant>

#include "Dsp.h"
#include "TpFir.h"

namespace zl {

struct Block {
    int n = 0;
    double thrDb = 0, ceilingDb = 0;
    std::array<std::vector<double>, 2> x, det, link, hold, env, gr;  // [ch][i]
    std::vector<double> lambda, windowMs;
    void prepare(int maxBlock) {
        for (auto* a : {&x, &det, &link, &hold, &env, &gr})
            for (auto& v : *a) v.assign(maxBlock, 0.0);
        lambda.assign(maxBlock, 0.0); windowMs.assign(maxBlock, 0.0);
    }
};

// ===================================================================================== detectors
struct PeakDetector {
    void prepare(double, int, double, const SlotConfig&) {}
    void configure(double, double, const SlotConfig&) {}
    void reset() {}
    int latency() const { return 0; }
    void process(Block& b) {
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < b.n; ++i) b.det[ch][i] = dbOver(std::abs(b.x[ch][i]), b.thrDb);
    }
};

struct SlopePredictDetector {
    double dec = 0, sl = 0, m = 0, cap = 1;
    double env[2]{}, prevDb[2]{}, dsm[2]{}; bool first = true;
    void prepare(double fs, int, double ch, const SlotConfig& c) { configure(fs, ch, c); reset(); }
    void configure(double fs, double, const SlotConfig& c) {
        dec = msCoef(c.get("decay_ms", 2.0), fs); sl = msCoef(c.get("slope_ms", 0.05), fs);
        m = c.get("horizon_ms", 0.1) * 1e-3 * fs; cap = c.get("cap_db", 1.0);
    }
    void reset() { for (int c = 0; c < 2; ++c) env[c] = prevDb[c] = dsm[c] = 0; first = true; }
    int latency() const { return 0; }
    void process(Block& b) {
        for (int i = 0; i < b.n; ++i) {
            for (int ch = 0; ch < 2; ++ch) {
                double a = std::abs(b.x[ch][i]);
                env[ch] = a > env[ch] ? a : a + (env[ch] - a) * dec;
                double edb = 20 * std::log10(std::max(env[ch], 1e-9));
                if (first) prevDb[ch] = edb;
                double d = std::max(0.0, edb - prevDb[ch]);
                prevDb[ch] = edb;
                dsm[ch] = (1 - sl) * d + sl * dsm[ch];
                b.det[ch][i] = std::max(0.0, edb + std::min(cap, m * dsm[ch]) - b.thrDb);
            }
            first = false;
        }
    }
};

// ===================================================================================== linkers
inline void applyLink(Block& b, int i, double lam) {
    double mx = std::max(b.det[0][i], b.det[1][i]);
    for (int ch = 0; ch < 2; ++ch) b.link[ch][i] = (1 - lam) * b.det[ch][i] + lam * mx;
    b.lambda[i] = lam;
}

struct DualMonoLink {
    void prepare(double, int, double, const SlotConfig&) {}
    void configure(double, double, const SlotConfig&) {}
    void reset() {}
    int latency() const { return 0; }
    void process(Block& b) { for (int i = 0; i < b.n; ++i) applyLink(b, i, 0.0); }
};

struct FixedLink {
    double amount = 1;
    void prepare(double fs, int, double ch, const SlotConfig& c) { configure(fs, ch, c); }
    void configure(double, double, const SlotConfig& c) { amount = c.get("amount", 1.0); }
    void reset() {}
    int latency() const { return 0; }
    void process(Block& b) { for (int i = 0; i < b.n; ++i) applyLink(b, i, amount); }
};

struct CorrelationLink {
    double mn = .5, mx = 1, thr = 0, slope = 1, a = 0, fLR = 0, fLL = 0, fRR = 0;
    void prepare(double fs, int, double ch, const SlotConfig& c) { configure(fs, ch, c); reset(); }
    void configure(double fs, double, const SlotConfig& c) {
        mn = c.get("min", 0.5); mx = c.get("max", 1.0); thr = c.get("thr", 0.0); slope = c.get("slope", 1.0);
        a = msCoef(c.get("avg_ms", 100.0), fs);
    }
    void reset() { fLR = fLL = fRR = 0; }
    int latency() const { return 0; }
    void process(Block& b) {
        for (int i = 0; i < b.n; ++i) {
            double L = b.x[0][i], R = b.x[1][i];
            fLR = (1 - a) * L * R + a * fLR; fLL = (1 - a) * L * L + a * fLL; fRR = (1 - a) * R * R + a * fRR;
            double rho = fLR / std::sqrt(fLL * fRR + 1e-20);
            double c = std::clamp((rho - thr) / (1 - thr), 0.0, 1.0);
            applyLink(b, i, mn + (mx - mn) * std::pow(c, slope));
        }
    }
};

struct MidWeightedLink {
    double mn = .3, mx = 1, a = 0, fM = 0, fS = 0;
    void prepare(double fs, int, double ch, const SlotConfig& c) { configure(fs, ch, c); reset(); }
    void configure(double fs, double, const SlotConfig& c) {
        mn = c.get("min", 0.3); mx = c.get("max", 1.0); a = msCoef(c.get("avg_ms", 5.0), fs);
    }
    void reset() { fM = fS = 0; }
    int latency() const { return 0; }
    void process(Block& b) {
        for (int i = 0; i < b.n; ++i) {
            double M = 0.5 * (b.x[0][i] + b.x[1][i]), S = 0.5 * (b.x[0][i] - b.x[1][i]);
            fM = (1 - a) * M * M + a * fM; fS = (1 - a) * S * S + a * fS;
            applyLink(b, i, mn + (mx - mn) * fM / (fM + fS + 1e-20));
        }
    }
};

// ===================================================================================== windows
struct NoWindow {
    void prepare(double, int, double, const SlotConfig&) {}
    void configure(double, double, const SlotConfig&) {}
    void reset() {}
    int latency() const { return 0; }
    void process(Block& b) { for (int ch = 0; ch < 2; ++ch) std::copy_n(b.link[ch].begin(), b.n, b.hold[ch].begin()); }
};

struct FixedWindow {
    SlidingExtreme<true> sm[2]; int64_t W = 1; double wMs = 0;
    static constexpr double kMaxMs = 50.0; int cap = 2;
    void prepare(double fs, int, double ch, const SlotConfig& c) {
        cap = static_cast<int>(kMaxMs * 1e-3 * fs) + 2;
        for (auto& s : sm) s.prepare(cap);
        configure(fs, ch, c); reset();
    }
    void configure(double fs, double ch, const SlotConfig& c) {
        double ms = c.get("ms", macro(0.5, 15.0, true, ch));
        W = std::clamp<int64_t>(static_cast<int64_t>(ms * 1e-3 * fs), 1, cap - 2);
        wMs = W * 1000.0 / fs;
    }
    void reset() { for (auto& s : sm) s.reset(); }
    int latency() const { return 0; }
    void process(Block& b) {
        for (int i = 0; i < b.n; ++i) {
            for (int ch = 0; ch < 2; ++ch) b.hold[ch][i] = sm[ch].push(b.link[ch][i], W);
            b.windowMs[i] = wMs;
        }
    }
};

// AL-1-'Timing'-like: hold = fraction * (period of a fixed note) * amount.
struct NoteWindow : FixedWindow {
    void prepare(double fs, int n, double ch, const SlotConfig& c) { FixedWindow::prepare(fs, n, ch, c); configure(fs, ch, c); }
    void configure(double fs, double ch, const SlotConfig& c) {
        double ms = 1000.0 * c.get("fraction", 0.25) / c.get("note_hz", 30.87) * c.get("amount", macro(0.06, 1.0, false, ch));
        W = std::clamp<int64_t>(static_cast<int64_t>(ms * 1e-3 * fs), 1, cap - 2);
        wMs = W * 1000.0 / fs;
    }
};

struct LFTrackedWindow {
    Butter4LP lp; SlidingExtreme<true> sm[2];
    double fs = 48000, mult = 1.15, floorMs = 5, maxMs = 20, minMs = .5, presence = .05, amount = .5;
    double aR = 0, aG = 0, lfMs = 1e-12, bbMs = 1e-12, last = 0, half = 10, w = 0; int64_t since = 0; bool first = true;
    static constexpr double kMaxMs = 50.0; int cap = 2;
    void prepare(double fs_, int, double ch, const SlotConfig& c) {
        cap = static_cast<int>(kMaxMs * 1e-3 * fs_) + 2;
        for (auto& s : sm) s.prepare(cap);
        configure(fs_, ch, c); reset();
    }
    void configure(double fs_, double ch, const SlotConfig& c) {   // RT-safe: coefficients only
        fs = fs_;
        mult = c.get("mult", 1.15); floorMs = c.get("floor_ms", 5.0); maxMs = c.get("max_ms", 20.0);
        minMs = c.get("min_ms", 0.5); presence = c.get("presence", 0.05);
        amount = c.get("amount", macro(0.0, 1.0, false, ch));
        lp.design(c.get("lp_hz", 150.0), fs);
        maxMs = std::min(maxMs, kMaxMs); minMs = std::min(minMs, kMaxMs);
        aR = std::exp(-1.0 / (0.050 * fs)); aG = msCoef(c.get("glide_ms", 30.0), fs);
    }
    void reset() {
        lp.reset(); for (auto& s : sm) s.reset();
        lfMs = bbMs = 1e-12; last = 0; half = 10; since = 0; first = true; w = 0;
    }
    int latency() const { return 0; }
    void process(Block& b) {
        for (int i = 0; i < b.n; ++i) {
            double mono = 0.5 * (b.x[0][i] + b.x[1][i]);
            double v = lp.process(mono);
            lfMs = aR * lfMs + (1 - aR) * v * v;
            bbMs = aR * bbMs + (1 - aR) * mono * mono;
            ++since;
            double sg = v > 0 ? 1.0 : (v < 0 ? -1.0 : last);
            if (sg != last && last != 0.0) {
                double hp = since * 1000.0 / fs;
                if (hp > 2.5 && hp < 40.0) half = 0.7 * half + 0.3 * hp;
                since = 0;
            }
            last = sg;
            double t = lfMs > presence * bbMs ? mult * half : floorMs;
            t = std::clamp(t, floorMs, maxMs);
            double goal = minMs + (t - minMs) * amount;
            w = first ? goal : (1 - aG) * goal + aG * w;
            first = false;
            b.windowMs[i] = w;
            int64_t W = std::max<int64_t>(1, static_cast<int64_t>(w * 1e-3 * fs));
            for (int ch = 0; ch < 2; ++ch) b.hold[ch][i] = sm[ch].push(b.link[ch][i], W);
        }
    }
};

// ===================================================================================== releases
struct OnePoleRelease {
    double a = 0, e[2]{};
    void prepare(double fs, int, double ch, const SlotConfig& c) { configure(fs, ch, c); reset(); }
    void configure(double fs, double ch, const SlotConfig& c) { (void)fs; (void)ch; (void)c; a = msCoef(c.get("release_ms", macro(20, 200, true, ch)), fs); }
    void reset() { e[0] = e[1] = 0; }
    int latency() const { return 0; }
    void process(Block& b) {
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < b.n; ++i) { double x = b.hold[ch][i]; e[ch] = x > e[ch] ? x : x + (e[ch] - x) * a; b.env[ch][i] = e[ch]; }
    }
};

struct DualRelease {
    double aF = 0, aSA = 0, aSR = 0, f[2]{}, s[2]{};
    void prepare(double fs, int, double ch, const SlotConfig& c) { configure(fs, ch, c); reset(); }
    void configure(double fs, double ch, const SlotConfig& c) { (void)fs; (void)ch; (void)c;
        aF = msCoef(c.get("fast_ms", macro(15, 80, true, ch)), fs);
        aSA = msCoef(c.get("sustain_att_ms", 60.0), fs);
        aSR = msCoef(c.get("slow_ms", macro(250, 900, true, ch)), fs);
    }
    void reset() { f[0] = f[1] = s[0] = s[1] = 0; }
    int latency() const { return 0; }
    void process(Block& b) {
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < b.n; ++i) {
                double x = b.hold[ch][i];
                f[ch] = x >= f[ch] ? x : x + (f[ch] - x) * aF;
                s[ch] = x + (s[ch] - x) * (x > s[ch] ? aSA : aSR);
                b.env[ch][i] = std::max(f[ch], s[ch]);
            }
    }
};

struct CrestRelease {
    double fs = 48000, a = 0, fast = 30, slow = 300, lo = 6, hi = 14, pk = 0, ms = 0, e[2]{};
    void prepare(double fs_, int, double ch, const SlotConfig& c) { configure(fs_, ch, c); reset(); }
    void configure(double fs_, double ch, const SlotConfig& c) {   // RT-safe: coefficients only
        fs = fs_; a = msCoef(c.get("rms_ms", 40.0), fs);
        fast = c.get("fast_ms", macro(15, 60, true, ch)); slow = c.get("slow_ms", macro(150, 700, true, ch));
        lo = c.get("crest_lo_db", 6.0); hi = c.get("crest_hi_db", 14.0);
    }
    void reset() { pk = ms = e[0] = e[1] = 0; }
    int latency() const { return 0; }
    void process(Block& b) {
        for (int i = 0; i < b.n; ++i) {
            double m = std::max(std::abs(b.x[0][i]), std::abs(b.x[1][i]));
            pk = m > pk ? m : m + (pk - m) * a;
            ms = (1 - a) * m * m + a * ms;
            double crest = 20 * std::log10(std::max(pk, 1e-9) / std::sqrt(ms + 1e-20));
            double t = std::clamp((crest - lo) / (hi - lo), 0.0, 1.0);
            double ar = std::exp(-1.0 / (slow * std::pow(fast / slow, t) * 1e-3 * fs));
            for (int ch = 0; ch < 2; ++ch) {
                double x = b.hold[ch][i];
                e[ch] = x >= e[ch] ? x : x + (e[ch] - x) * ar;
                b.env[ch][i] = e[ch];
            }
        }
    }
};

// ===================================================================================== smoothers
struct NoSmoother {
    void prepare(double, int, double, const SlotConfig&) {}
    void configure(double, double, const SlotConfig&) {}
    void reset() {}
    int latency() const { return 0; }
    void process(Block& b) { for (int ch = 0; ch < 2; ++ch) std::copy_n(b.env[ch].begin(), b.n, b.gr[ch].begin()); }
};

struct CascadeSmoother {
    double a = 0, st[2][8]{}; int order = 2;
    void prepare(double fs, int, double ch, const SlotConfig& c) { configure(fs, ch, c); reset(); }
    void configure(double fs, double ch, const SlotConfig& c) { (void)fs; (void)ch; (void)c;
        a = msCoef(c.get("tau_ms", macro(0.15, 1.2, true, ch)), fs);
        order = std::clamp(static_cast<int>(c.get("order", 2)), 1, 8);
    }
    void reset() { for (auto& r : st) for (auto& v : r) v = 0; }
    int latency() const { return 0; }
    void process(Block& b) {
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < b.n; ++i) {
                double u = b.env[ch][i];
                for (int k = 0; k < order; ++k) { st[ch][k] = u + (st[ch][k] - u) * a; u = st[ch][k]; }
                b.gr[ch][i] = u;
            }
    }
};

struct SlewJerkSmoother {
    double att = 0, rel = 0, jerk = 0, lead = 1, g[2]{}, v[2]{};
    void prepare(double fs, int, double ch, const SlotConfig& c) { configure(fs, ch, c); reset(); }
    void configure(double fs, double ch, const SlotConfig& c) { (void)fs; (void)ch; (void)c;
        double spm = fs / 1000.0;
        att = c.get("att_db_per_ms", macro(8.0, 1.5, true, ch)) / spm;
        rel = c.get("rel_db_per_ms", macro(0.4, 0.05, true, ch)) / spm;
        jerk = c.get("jerk_db_per_ms2", macro(40.0, 3.0, true, ch)) / (spm * spm);
        lead = std::max(1.0, c.get("lead_ms", 0.1) * spm);
    }
    void reset() { g[0] = g[1] = v[0] = v[1] = 0; }
    int latency() const { return 0; }
    void process(Block& b) {
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < b.n; ++i) {
                double vd = std::clamp((b.env[ch][i] - g[ch]) / lead, -rel, att);
                v[ch] += std::clamp(vd - v[ch], -jerk, jerk);
                g[ch] += v[ch];
                if (g[ch] < 0) { g[ch] = 0; v[ch] = 0; }
                b.gr[ch][i] = g[ch];
            }
    }
};

template <int Shape>  // 0 raised cosine, 1 smoothstep
struct ShapedSmoother {
    double inc = 1, aPost = 0, cur[2]{}, start[2]{}, goal[2]{}, ph[2]{1, 1}, post[2]{};
    void prepare(double fs, int, double ch, const SlotConfig& c) { configure(fs, ch, c); reset(); }
    void configure(double fs, double ch, const SlotConfig& c) { (void)fs; (void)ch; (void)c;
        inc = 1.0 / std::max(1.0, c.get("len_ms", macro(0.3, 3.0, true, ch)) * 1e-3 * fs);
        aPost = msCoef(c.get("post_ms", 0.2), fs);
    }
    void reset() { for (int c = 0; c < 2; ++c) { cur[c] = start[c] = goal[c] = post[c] = 0; ph[c] = 1; } }
    int latency() const { return 0; }
    void process(Block& b) {
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < b.n; ++i) {
                double t = b.env[ch][i];
                if (t > goal[ch] + 1e-9) { start[ch] = cur[ch]; goal[ch] = t; ph[ch] = 0; }
                if (ph[ch] < 1) {
                    ph[ch] = std::min(1.0, ph[ch] + inc);
                    double p = ph[ch];
                    double s = Shape == 0 ? 0.5 - 0.5 * std::cos(kPi * p) : p * p * (3 - 2 * p);
                    cur[ch] = start[ch] + (goal[ch] - start[ch]) * s;
                } else { cur[ch] = t; goal[ch] = t; }
                post[ch] = cur[ch] + (post[ch] - cur[ch]) * aPost;
                b.gr[ch][i] = post[ch];
            }
    }
};

// ===================================================================================== TP stage
// Operates on the stage-1 output in place (float audio pointers via double scratch).
struct NoTP {
    void prepare(double, int, double, const SlotConfig&) {}
    void configure(double, double, const SlotConfig&) {}
    void reset() {}
    int latency() const { return 0; }
    double process(double&, double&, double) { return 0.0; }
};

// Sample-rate hard clip at the ceiling. Aliases and misses inter-sample peaks: comparison baseline only.
struct HardClipTP : NoTP {
    double process(double& l, double& r, double ceilingDb) {
        double c = std::pow(10.0, ceilingDb / 20.0), pk = std::max({std::abs(l), std::abs(r), 1e-12});
        l = std::clamp(l, -c, c); r = std::clamp(r, -c, c);
        return std::max(0.0, 20 * std::log10(pk / c));
    }
};

struct LookaheadHannTP {
    // Causal polyphase TP detector -> sliding min (La) -> Hann FIR (La); audio delayed D+La-1.
    static constexpr int P = tpfir::kTaps / tpfir::kOS;
    double guardDb = 0.05, hfGuardDb = 1.5, aHf = 0, eh = 0, et = 0; int La = 24;
    Biquad hp[2][2];
    std::vector<double> histL, histR, hann, gminHist; int hpos = 0, gpos = 0;
    std::vector<double> yDelL, yDelR; int ypos = 0;          // for |y[n-D]| term
    SlidingExtreme<false> smin; DelayLine audio; double prevRaw = 0;
    void prepare(double fs, int, double, const SlotConfig& c) {
        guardDb = c.get("guard_db", 0.05); hfGuardDb = c.get("hf_guard_db", 1.5);
        aHf = msCoef(c.get("hf_ms", 2.0), fs);
        for (auto& ch : hp) {
            ch[0] = Biquad::highpass(c.get("hf_hz", 19000.0), fs, 0.5411961001461969);
            ch[1] = Biquad::highpass(c.get("hf_hz", 19000.0), fs, 1.3065629648763766);
        }
        La = std::max(2, static_cast<int>(std::lround(c.get("la_ms", 0.5) * 1e-3 * fs)));
        histL.assign(P, 0.0); histR.assign(P, 0.0);
        yDelL.assign(tpfir::kDelay + 1, 0.0); yDelR.assign(tpfir::kDelay + 1, 0.0);
        hann.resize(La); double sum = 0;
        for (int i = 0; i < La; ++i) { hann[i] = 0.5 - 0.5 * std::cos(2 * kPi * (i + 1) / (La + 1)); sum += hann[i]; }
        for (auto& h : hann) h /= sum;
        gminHist.assign(La, 1.0);
        smin.prepare(La);
        audio.prepare(tpfir::kDelay + La - 1);
        reset();
    }
    void configure(double, double, const SlotConfig& c) {        // RT-safe: guards only (La fixes latency)
        guardDb = c.get("guard_db", 0.05); hfGuardDb = c.get("hf_guard_db", 1.5);
    }
    void reset() {
        std::fill(histL.begin(), histL.end(), 0.0); std::fill(histR.begin(), histR.end(), 0.0);
        std::fill(yDelL.begin(), yDelL.end(), 0.0); std::fill(yDelR.begin(), yDelR.end(), 0.0);
        std::fill(gminHist.begin(), gminHist.end(), 1.0);
        hpos = gpos = ypos = 0; prevRaw = 0; smin.reset(); audio.reset();
        eh = et = 0; for (auto& ch : hp) for (auto& b : ch) b.reset();
    }
    int latency() const { return tpfir::kDelay + La - 1; }
    // Returns TP-stage GR in dB; l/r are replaced by the delayed, gain-applied samples.
    double process(double& l, double& r, double ceilingDb) {
        // HF-adaptive guard (see Python LookaheadHannTP)
        double hs = 0, ts = 0, in[2] = {l, r};
        for (int ch = 0; ch < 2; ++ch) { ts += in[ch] * in[ch]; double u = hp[ch][1].process(hp[ch][0].process(in[ch])); hs += u * u; }
        eh = aHf * eh + (1 - aHf) * hs; et = aHf * et + (1 - aHf) * ts;
        double frac = std::min(1.0, std::sqrt(eh / (et + 1e-20)));
        // detector history (newest at hpos)
        hpos = (hpos + P - 1) % P; histL[hpos] = l; histR[hpos] = r;
        double raw = 0;
        for (int k = 0; k < tpfir::kOS; ++k) {
            double sl = 0, sr = 0;
            for (int j = 0; j < P; ++j) {
                double c = tpfir::kH[k + tpfir::kOS * j];
                int idx = (hpos + j) % P;
                sl += c * histL[idx]; sr += c * histR[idx];
            }
            raw = std::max({raw, std::abs(sl), std::abs(sr)});
        }
        double v = std::max(raw, prevRaw); prevRaw = raw;
        // |y[n-D]|
        yDelL[ypos] = l; yDelR[ypos] = r;
        int rd = (ypos + 1) % (tpfir::kDelay + 1);
        v = std::max({v, std::abs(yDelL[rd]), std::abs(yDelR[rd])});
        ypos = rd;
        double c = std::pow(10.0, (ceilingDb - guardDb) / 20.0) * std::pow(10.0, -hfGuardDb * frac / 20.0);
        double greq = std::min(1.0, c / std::max(v, 1e-12));
        double gm = smin.push(greq, La);
        gpos = (gpos + La - 1) % La; gminHist[gpos] = gm;
        double g = 0;
        for (int k = 0; k < La; ++k) g += hann[k] * gminHist[(gpos + k) % La];
        audio.process(l, r);
        l *= g; r *= g;
        return -20 * std::log10(g);
    }
};

}  // namespace zl
