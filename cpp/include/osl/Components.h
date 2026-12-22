// osl::Components - swappable stage implementations. They were ported from the Python reference
// implementation (retired; in git history before the C++-only change) and nulled against it; stored
// renders (tests/test_parity.py, fixtures/reference) now guard them.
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

namespace osl {

using Buf = IVec<double>;  // a block's per-sample buffer, indexed by int position
struct Buf2 {              // [ch][i]
    Buf c[2];
    Buf& operator[](int ch) { return c[ch]; }
    const Buf& operator[](int ch) const { return c[ch]; }
};

struct Block {
    int n = 0;
    double thrDb = 0, ceilingDb = 0;
    Buf2 x, det, link, hold, env, gr;
    Buf lambda, windowMs, tpGr;
    void prepare(int maxBlock) {
        for (auto* a : {&x, &det, &link, &hold, &env, &gr})
            for (auto& v : a->c)
                v.assign(maxBlock, 0.0);
        lambda.assign(maxBlock, 0.0);
        windowMs.assign(maxBlock, 0.0);
        tpGr.assign(maxBlock, 0.0);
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
            for (int i = 0; i < b.n; ++i)
                b.det[ch][i] = dbOver(std::abs(b.x[ch][i]), b.thrDb);
    }
};

// Sample peak with a bass-dependent threshold. On normal material the threshold sits raise_db higher,
// so the short TP stage takes the last dB; when content below lp_hz dominates (power share lo..hi) it
// returns to the chain threshold, because the TP stage would distort a sustained sub. Below Character
// 50 the threshold rises further: peaks are shaved instead of turning the mix down.
// BassAwareDetector.
struct BassAwareDetector {
    Butter4LP lp;
    double raise = 1.3, lo = .7, hi = .9, aAvg = 0, aG = 0, lfP = 0, bbP = 0, bass = 0;
    void prepare(double fs, int, double ch, const SlotConfig& c) {
        configure(fs, ch, c);
        reset();
    }
    void configure(double fs, double ch, const SlotConfig& c) {  // RT-safe: coefficients only
        raise = c.get("raise_db", macro3(2.5, 1.3, 1.3, false, ch));
        lo = c.get("lo", 0.7);
        hi = c.get("hi", 0.9);
        lp.design(c.get("lp_hz", 150.0), fs);
        aAvg = msCoef(c.get("avg_ms", 50.0), fs);
        aG = msCoef(c.get("glide_ms", 20.0), fs);
    }
    void reset() {
        lp.reset();
        lfP = bbP = bass = 0;
    }
    int latency() const { return 0; }
    void process(Block& b) {
        for (int i = 0; i < b.n; ++i) {
            const double mono = 0.5 * (b.x[0][i] + b.x[1][i]), v = lp.process(mono);
            lfP = (1 - aAvg) * v * v + aAvg * lfP;
            bbP = (1 - aAvg) * mono * mono + aAvg * bbP;
            const double share = lfP / (bbP + 1e-12);
            bass = (1 - aG) * std::clamp((share - lo) / std::max(hi - lo, 1e-6), 0.0, 1.0) + aG * bass;
            const double thr = b.thrDb + raise * (1 - bass);
            for (int ch = 0; ch < 2; ++ch)
                b.det[ch][i] = dbOver(std::abs(b.x[ch][i]), thr);
        }
    }
};

struct SlopePredictDetector {
    double dec = 0, sl = 0, m = 0, cap = 1;
    double env[2]{}, prevDb[2]{}, dsm[2]{};
    bool first = true;
    void prepare(double fs, int, double ch, const SlotConfig& c) {
        configure(fs, ch, c);
        reset();
    }
    void configure(double fs, double, const SlotConfig& c) {
        dec = msCoef(c.get("decay_ms", 2.0), fs);
        sl = msCoef(c.get("slope_ms", 0.05), fs);
        m = c.get("horizon_ms", 0.1) * 1e-3 * fs;
        cap = c.get("cap_db", 1.0);
    }
    void reset() {
        for (int c = 0; c < 2; ++c)
            env[c] = prevDb[c] = dsm[c] = 0;
        first = true;
    }
    int latency() const { return 0; }
    void process(Block& b) {
        for (int i = 0; i < b.n; ++i) {
            for (int ch = 0; ch < 2; ++ch) {
                double a = std::abs(b.x[ch][i]);
                env[ch] = a > env[ch] ? a : a + (env[ch] - a) * dec;
                double edb = 20 * std::log10(std::max(env[ch], 1e-9));
                if (first)
                    prevDb[ch] = edb;
                double d = std::max(0.0, edb - prevDb[ch]);
                prevDb[ch] = edb;
                dsm[ch] = (1 - sl) * d + sl * dsm[ch];
                b.det[ch][i] = std::max(0.0, edb + std::min(cap, m * dsm[ch]) - b.thrDb);
            }
            first = false;
        }
    }
};

// Polyphase upsampler identical to scipy.signal.resample_poly(x, os, 1) with its default filter,
// run as a stream. resample_poly is zero-phase: output phase p of sample n needs x[n-10 .. n+10],
// so up(n) is produced kLookahead samples late, from the newest 2*kLookahead+1 inputs.
struct PolyUpsampler {
    static constexpr int kLookahead = 10;  // half-length / os, for every os
    int os = 4;
    std::vector<double> h;                    // resamplePolyFir(os, 1)
    std::array<std::vector<double>, 2> hist;  // ring, newest at pos
    int pos = 0, len = 2 * kLookahead + 1;
    void prepare(int os_) {
        os = std::max(1, os_);
        h = resamplePolyFir(os, 1);
        for (auto& v : hist)
            v.assign(static_cast<size_t>(len), 0.0);
        reset();
    }
    void reset() {
        for (auto& v : hist)
            std::fill(v.begin(), v.end(), 0.0);
        pos = 0;
    }
    void push(double l, double r) {
        pos = (pos + len - 1) % len;
        hist[0][(size_t)pos] = l;
        hist[1][(size_t)pos] = r;
    }
    double delayed(int ch) const { return hist[(size_t)ch][(size_t)((pos + kLookahead) % len)]; }  // x[n]
    // phase p of up(n), n = newest - kLookahead
    double phase(int ch, int p) const {
        double s = 0;
        const auto& x = hist[(size_t)ch];
        for (int j = 0; j < len; ++j) {
            int k = os * j + p;
            if (k >= static_cast<int>(h.size()))
                break;
            s += h[(size_t)k] * x[(size_t)((pos + j) % len)];
        }
        return s;
    }
};

// 4x (os) true peak in the stage-1 detector: max over the interpolated phases of this and the
// previous sample, and |x|. align=1 delays the whole chain by the interpolator lookahead (10
// samples) so detector and audio stay aligned; align=0 keeps the audio undelayed and the detector
// filter_latency (>= 10) samples late.
struct TruePeakDetector {
    PolyUpsampler up;
    bool align = true;
    int shift = 0;  // extra det delay when !align
    double prevTp[2]{};
    int64_t t = 0;
    std::array<std::vector<double>, 2> detRing;
    int dpos = 0;
    void prepare(double, int, double, const SlotConfig& c) {
        up.prepare(static_cast<int>(c.get("os", 4)));
        align = c.get("align", 1.0) != 0.0;
        shift = std::max(
            0, static_cast<int>(c.get("filter_latency", PolyUpsampler::kLookahead)) - PolyUpsampler::kLookahead);
        for (auto& v : detRing)
            v.assign(static_cast<size_t>(shift + 1), 0.0);
        reset();
    }
    void configure(double, double, const SlotConfig&) {}
    void reset() {
        up.reset();
        prevTp[0] = prevTp[1] = 0;
        t = 0;
        dpos = 0;
        for (auto& v : detRing)
            std::fill(v.begin(), v.end(), 0.0);
    }
    int latency() const { return align ? PolyUpsampler::kLookahead : 0; }
    void process(Block& b) {
        const int L = PolyUpsampler::kLookahead, R = shift + 1;
        for (int i = 0; i < b.n; ++i, ++t) {
            up.push(b.x[0][i], b.x[1][i]);
            const bool valid = t >= L;  // n = t - L >= 0
            dpos = (dpos + 1) % R;
            for (int ch = 0; ch < 2; ++ch) {
                double tp = 0, xn = valid ? up.delayed(ch) : 0.0;
                if (valid)
                    for (int p = 0; p < up.os; ++p)
                        tp = std::max(tp, std::abs(up.phase(ch, p)));
                double v = std::max({tp, prevTp[ch], std::abs(xn)});
                prevTp[ch] = tp;
                double det = valid ? dbOver(v, b.thrDb) : 0.0;
                if (align) {
                    b.det[ch][i] = det;
                    b.x[ch][i] = xn;
                } else {
                    detRing[(size_t)ch][(size_t)dpos] = det;
                    b.det[ch][i] = detRing[(size_t)ch][(size_t)((dpos + 1) % R)];
                }
            }
        }
    }
};

// ===================================================================================== linkers
inline void applyLink(Block& b, int i, double lam) {
    double mx = std::max(b.det[0][i], b.det[1][i]);
    for (int ch = 0; ch < 2; ++ch)
        b.link[ch][i] = (1 - lam) * b.det[ch][i] + lam * mx;
    b.lambda[i] = lam;
}

struct DualMonoLink {
    void prepare(double, int, double, const SlotConfig&) {}
    void configure(double, double, const SlotConfig&) {}
    void reset() {}
    int latency() const { return 0; }
    void process(Block& b) {
        for (int i = 0; i < b.n; ++i)
            applyLink(b, i, 0.0);
    }
};

struct FixedLink {
    double amount = 1;
    void prepare(double fs, int, double ch, const SlotConfig& c) { configure(fs, ch, c); }
    void configure(double, double, const SlotConfig& c) { amount = c.get("amount", 1.0); }
    void reset() {}
    int latency() const { return 0; }
    void process(Block& b) {
        for (int i = 0; i < b.n; ++i)
            applyLink(b, i, amount);
    }
};

struct CorrelationLink {
    double mn = .5, mx = 1, thr = 0, slope = 1, a = 0, fLR = 0, fLL = 0, fRR = 0;
    void prepare(double fs, int, double ch, const SlotConfig& c) {
        configure(fs, ch, c);
        reset();
    }
    void configure(double fs, double, const SlotConfig& c) {
        mn = c.get("min", 0.5);
        mx = c.get("max", 1.0);
        thr = c.get("thr", 0.0);
        slope = c.get("slope", 1.0);
        a = msCoef(c.get("avg_ms", 100.0), fs);
    }
    void reset() { fLR = fLL = fRR = 0; }
    int latency() const { return 0; }
    void process(Block& b) {
        for (int i = 0; i < b.n; ++i) {
            double L = b.x[0][i], R = b.x[1][i];
            fLR = (1 - a) * L * R + a * fLR;
            fLL = (1 - a) * L * L + a * fLL;
            fRR = (1 - a) * R * R + a * fRR;
            double rho = fLR / std::sqrt(fLL * fRR + 1e-20);
            double c = std::clamp((rho - thr) / (1 - thr), 0.0, 1.0);
            applyLink(b, i, mn + (mx - mn) * std::pow(c, slope));
        }
    }
};

struct MidWeightedLink {
    double mn = .3, mx = 1, a = 0, fM = 0, fS = 0;
    void prepare(double fs, int, double ch, const SlotConfig& c) {
        configure(fs, ch, c);
        reset();
    }
    void configure(double fs, double, const SlotConfig& c) {
        mn = c.get("min", 0.3);
        mx = c.get("max", 1.0);
        a = msCoef(c.get("avg_ms", 5.0), fs);
    }
    void reset() { fM = fS = 0; }
    int latency() const { return 0; }
    void process(Block& b) {
        for (int i = 0; i < b.n; ++i) {
            double M = 0.5 * (b.x[0][i] + b.x[1][i]), S = 0.5 * (b.x[0][i] - b.x[1][i]);
            fM = (1 - a) * M * M + a * fM;
            fS = (1 - a) * S * S + a * fS;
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
    void process(Block& b) {
        for (int ch = 0; ch < 2; ++ch)
            std::copy_n(b.link[ch].data(), b.n, b.hold[ch].data());
    }
};

struct FixedWindow {
    SlidingExtreme<true> sm[2];
    int64_t W = 1;
    double wMs = 0;
    static constexpr double kMaxMs = 50.0;
    int cap = 2;
    void prepare(double fs, int, double ch, const SlotConfig& c) {
        cap = static_cast<int>(kMaxMs * 1e-3 * fs) + 2;
        for (auto& s : sm)
            s.prepare(cap);
        configure(fs, ch, c);
        reset();
    }
    void configure(double fs, double ch, const SlotConfig& c) {
        double ms = c.get("ms", macro(0.5, 15.0, true, ch));
        W = std::clamp<int64_t>(static_cast<int64_t>(ms * 1e-3 * fs), 1, cap - 2);
        wMs = static_cast<double>(W) * 1000.0 / fs;
    }
    void reset() {
        for (auto& s : sm)
            s.reset();
    }
    int latency() const { return 0; }
    void process(Block& b) {
        for (int i = 0; i < b.n; ++i) {
            for (int ch = 0; ch < 2; ++ch)
                b.hold[ch][i] = sm[ch].push(b.link[ch][i], W);
            b.windowMs[i] = wMs;
        }
    }
};

// AL-1-'Timing'-like: hold = fraction * (period of a fixed note) * amount.
struct NoteWindow : FixedWindow {
    void prepare(double fs, int n, double ch, const SlotConfig& c) {
        FixedWindow::prepare(fs, n, ch, c);
        configure(fs, ch, c);
    }
    void configure(double fs, double ch, const SlotConfig& c) {
        double ms =
            1000.0 * c.get("fraction", 0.25) / c.get("note_hz", 30.87) * c.get("amount", macro(0.06, 1.0, false, ch));
        W = std::clamp<int64_t>(static_cast<int64_t>(ms * 1e-3 * fs), 1, cap - 2);
        wMs = static_cast<double>(W) * 1000.0 / fs;
    }
};

struct LFTrackedWindow {
    Butter4LP lp;
    SlidingExtreme<true> sm[2];
    double fs = 48000, mult = 1.15, floorMs = 5, maxMs = 20, minMs = .5, presence = .05, amount = .5;
    bool signStart = true;
    double aR = 0, aG = 0, lfMs = 1e-12, bbMs = 1e-12, last = 0, half = 10, w = 0;
    int64_t since = 0;
    bool first = true;
    static constexpr double kMaxMs = 50.0;
    int cap = 2;
    // Optional second path (issue #21, x42-dpl style): one-pole low-pass of each channel, linked peak
    // over the chain threshold, held lfPathW samples; the hold is the max of both paths.
    bool lfPath = false;
    double lfC = 0, lfY[2]{};
    int64_t lfPathW = 1;
    SlidingExtreme<true> lfSm;
    void prepare(double fs_, int, double ch, const SlotConfig& c) {
        cap = static_cast<int>(kMaxMs * 1e-3 * fs_) + 2;
        for (auto& s : sm)
            s.prepare(cap);
        lfSm.prepare(cap);
        configure(fs_, ch, c);
        reset();
    }
    void configure(double fs_, double ch, const SlotConfig& c) {  // RT-safe: coefficients only
        fs = fs_;
        mult = c.get("mult", 1.15);
        floorMs = c.get("floor_ms", 5.0);
        maxMs = c.get("max_ms", 20.0);
        minMs = c.get("min_ms", 0.5);
        presence = c.get("presence", 0.05);
        signStart = c.get("sign_start", 1.0) != 0.0;  // issue #2: first half-period from the first sign (default on)
        amount = c.get("amount", macro3(0.25, 0.5, 1.0, false, ch));
        lp.design(c.get("lp_hz", 150.0), fs);
        maxMs = std::min(maxMs, kMaxMs);
        minMs = std::min(minMs, kMaxMs);
        aR = std::exp(-1.0 / (0.050 * fs));
        aG = msCoef(c.get("glide_ms", 30.0), fs);
        lfPath = c.get("lf_path", 0.0) != 0.0;
        lfC = 1.0 - std::exp(-2.0 * kPi * c.get("lf_path_hz", 500.0) / fs);
        lfPathW = std::max<int64_t>(1, static_cast<int64_t>(std::min(c.get("lf_path_ms", 16.0), kMaxMs) * 1e-3 * fs));
    }
    void reset() {
        lp.reset();
        for (auto& s : sm)
            s.reset();
        lfSm.reset();
        lfY[0] = lfY[1] = 0;
        lfMs = bbMs = 1e-12;
        last = 0;
        half = 10;
        since = 0;
        first = true;
        w = 0;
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
                double hp = static_cast<double>(since) * 1000.0 / fs;
                if (hp > 2.5 && hp < 40.0)
                    half = 0.7 * half + 0.3 * hp;
                since = 0;
            } else if (signStart && last == 0.0 && sg != 0.0) {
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
            for (int ch = 0; ch < 2; ++ch)
                b.hold[ch][i] = sm[ch].push(b.link[ch][i], W);
            if (lfPath) {
                double pk = 0;
                for (int ch = 0; ch < 2; ++ch) {
                    lfY[ch] = lfC * b.x[ch][i] + (1.0 - lfC) * lfY[ch];
                    pk = std::max(pk, std::abs(lfY[ch]));
                }
                const double lf = lfSm.push(dbOver(pk, b.thrDb), lfPathW);
                for (int ch = 0; ch < 2; ++ch)
                    b.hold[ch][i] = std::max(b.hold[ch][i], lf);
            }
        }
    }
};

// ===================================================================================== releases
struct OnePoleRelease {
    double a = 0, e[2]{};
    void prepare(double fs, int, double ch, const SlotConfig& c) {
        configure(fs, ch, c);
        reset();
    }
    void configure(double fs, double ch, const SlotConfig& c) {
        (void)fs;
        (void)ch;
        (void)c;
        a = msCoef(c.get("release_ms", macro3(20, 11 * std::sqrt(10.0), 45, true, ch)), fs);
    }
    void reset() { e[0] = e[1] = 0; }
    int latency() const { return 0; }
    void process(Block& b) {
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < b.n; ++i) {
                double x = b.hold[ch][i];
                e[ch] = x > e[ch] ? x : x + (e[ch] - x) * a;
                b.env[ch][i] = e[ch];
            }
    }
};

struct DualRelease {
    double aF = 0, aSA = 0, aSR = 0, f[2]{}, s[2]{};
    void prepare(double fs, int, double ch, const SlotConfig& c) {
        configure(fs, ch, c);
        reset();
    }
    void configure(double fs, double ch, const SlotConfig& c) {
        (void)fs;
        (void)ch;
        (void)c;
        aF = msCoef(c.get("fast_ms", macro3(15, 15 * std::sqrt(80.0 / 15), 45, true, ch)), fs);
        aSA = msCoef(c.get("sustain_att_ms", 60.0), fs);
        aSR = msCoef(c.get("slow_ms", macro3(250, 250 * std::sqrt(3.6), 550, true, ch)), fs);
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
    void prepare(double fs_, int, double ch, const SlotConfig& c) {
        configure(fs_, ch, c);
        reset();
    }
    void configure(double fs_, double ch, const SlotConfig& c) {  // RT-safe: coefficients only
        fs = fs_;
        a = msCoef(c.get("rms_ms", 40.0), fs);
        fast = c.get("fast_ms", macro3(15, 30, 40, true, ch));
        slow = c.get("slow_ms", macro3(150, 150 * std::sqrt(700.0 / 150), 400, true, ch));
        lo = c.get("crest_lo_db", 6.0);
        hi = c.get("crest_hi_db", 14.0);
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
    void process(Block& b) {
        for (int ch = 0; ch < 2; ++ch)
            std::copy_n(b.env[ch].data(), b.n, b.gr[ch].data());
    }
};

struct CascadeSmoother {
    double a = 0, st[2][8]{};
    int order = 2;
    void prepare(double fs, int, double ch, const SlotConfig& c) {
        configure(fs, ch, c);
        reset();
    }
    void configure(double fs, double ch, const SlotConfig& c) {
        (void)fs;
        (void)ch;
        (void)c;
        a = msCoef(c.get("tau_ms", macro3(0.25, 0.15 * std::sqrt(8.0), 1.2, true, ch)), fs);
        order = std::clamp(static_cast<int>(c.get("order", 2)), 1, 8);
    }
    void reset() {
        for (auto& r : st)
            for (auto& v : r)
                v = 0;
    }
    int latency() const { return 0; }
    void process(Block& b) {
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < b.n; ++i) {
                double u = b.env[ch][i];
                for (int k = 0; k < order; ++k) {
                    st[ch][k] = u + (st[ch][k] - u) * a;
                    u = st[ch][k];
                }
                b.gr[ch][i] = u;
            }
    }
};

struct SlewJerkSmoother {
    double att = 0, rel = 0, jerk = 0, lead = 1, g[2]{}, v[2]{};
    void prepare(double fs, int, double ch, const SlotConfig& c) {
        configure(fs, ch, c);
        reset();
    }
    void configure(double fs, double ch, const SlotConfig& c) {
        (void)fs;
        (void)ch;
        (void)c;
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
                if (g[ch] < 0) {
                    g[ch] = 0;
                    v[ch] = 0;
                }
                b.gr[ch][i] = g[ch];
            }
    }
};

template <int Shape>  // 0 raised cosine, 1 smoothstep
struct ShapedSmoother {
    double inc = 1, aPost = 0, cur[2]{}, start[2]{}, goal[2]{}, ph[2]{1, 1}, post[2]{};
    void prepare(double fs, int, double ch, const SlotConfig& c) {
        configure(fs, ch, c);
        reset();
    }
    void configure(double fs, double ch, const SlotConfig& c) {
        (void)fs;
        (void)ch;
        (void)c;
        inc = 1.0 / std::max(1.0, c.get("len_ms", macro(0.3, 3.0, true, ch)) * 1e-3 * fs);
        aPost = msCoef(c.get("post_ms", 0.2), fs);
    }
    void reset() {
        for (int c = 0; c < 2; ++c) {
            cur[c] = start[c] = goal[c] = post[c] = 0;
            ph[c] = 1;
        }
    }
    int latency() const { return 0; }
    void process(Block& b) {
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < b.n; ++i) {
                double t = b.env[ch][i];
                if (t > goal[ch] + 1e-9) {
                    start[ch] = cur[ch];
                    goal[ch] = t;
                    ph[ch] = 0;
                }
                if (ph[ch] < 1) {
                    ph[ch] = std::min(1.0, ph[ch] + inc);
                    double p = ph[ch];
                    double s = Shape == 0 ? 0.5 - 0.5 * std::cos(kPi * p) : p * p * (3 - 2 * p);
                    cur[ch] = start[ch] + (goal[ch] - start[ch]) * s;
                } else {
                    cur[ch] = t;
                    goal[ch] = t;
                }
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
        l = std::clamp(l, -c, c);
        r = std::clamp(r, -c, c);
        return std::max(0.0, 20 * std::log10(pk / c));
    }
};

struct LookaheadHannTP {
    // Causal polyphase TP detector -> sliding min (La) -> Hann FIR (La); audio delayed D+La-1.
    // interp: oversampled points refined by parabolic interpolation (#44).
    // fir: 1 (default) = the design for the session rate (#42: 4x at 44.1 and 48 kHz, 2x from 88.2 kHz
    // up; tools/tpfir.py), or the 48 kHz one at other rates; 0 = the 4x 48 kHz design at every rate.
    const tpfir::Design* fir = &tpfir::kShipped;
    int OS = tpfir::kOS, P = tpfir::kTaps / tpfir::kOS, D = tpfir::kDelay;
    double guardDb = 0.05, hfGuardDb = 2.5, aHf = 0, eh = 0, et = 0;
    int La = 24;
    bool interp = true;
    double mag[2][tpfir::kMaxOS + 2]{};  // |u(OS n-2)|, |u(OS n-1)|, |u(OS n)| .. |u(OS n+OS-1)| per channel
    Biquad hp[2][2];
    IVec<double> histL, histR, hann, gminHist;
    int hpos = 0, gpos = 0;
    IVec<double> yDelL, yDelR;
    int ypos = 0;  // for |y[n-D]| term
    SlidingExtreme<false> smin;
    DelayLine audio;
    double prevRaw = 0;
    void prepare(double fs, int, double, const SlotConfig& c) {
        guardDb = c.get("guard_db", 0.05);
        hfGuardDb = c.get("hf_guard_db", 2.5);
        interp = c.get("interp", 1.0) > 0.5;
        fir = &tpfir::designFor(std::lround(fs), c.get("fir", 1.0) > 0.5);
        OS = fir->os;
        P = fir->taps / fir->os;
        D = fir->delay;
        aHf = msCoef(c.get("hf_ms", 2.0), fs);
        // HF guard corner: hf_hz 0 = automatic: 19 kHz from 48 kHz up and with a FIR designed for the
        // session rate (flat to 20 kHz); 17 kHz where the 48 kHz design runs below 48 kHz (at 44.1 kHz
        // it is flat only to ~18.4 kHz, #37).
        const double hfSet = c.get("hf_hz", 0.0);
        const bool flat20 = fir->rate == std::lround(fs) || fs >= 48000;
        const double hfHz = hfSet > 0 ? hfSet : (flat20 ? 19000.0 : 17000.0);
        for (auto& ch : hp) {
            ch[0] = Biquad::highpass(hfHz, fs, 0.5411961001461969);
            ch[1] = Biquad::highpass(hfHz, fs, 1.3065629648763766);
        }
        La = std::max(2, static_cast<int>(std::lround(c.get("la_ms", 0.5) * 1e-3 * fs)));
        histL.assign(P, 0.0);
        histR.assign(P, 0.0);
        yDelL.assign(D + 1, 0.0);
        yDelR.assign(D + 1, 0.0);
        hann.resize(La);
        double sum = 0;
        for (int i = 0; i < La; ++i) {
            hann[i] = 0.5 - 0.5 * std::cos(2 * kPi * (i + 1) / (La + 1));
            sum += hann[i];
        }
        for (auto& h : hann)
            h /= sum;
        gminHist.assign(La, 1.0);
        smin.prepare(La);
        audio.prepare(D + La - 1);
        reset();
    }
    void configure(double, double, const SlotConfig& c) {  // RT-safe: guards and interp only (La, fir fix latency)
        guardDb = c.get("guard_db", 0.05);
        hfGuardDb = c.get("hf_guard_db", 2.5);
        interp = c.get("interp", 1.0) > 0.5;
    }
    void reset() {
        std::fill(histL.begin(), histL.end(), 0.0);
        std::fill(histR.begin(), histR.end(), 0.0);
        std::fill(yDelL.begin(), yDelL.end(), 0.0);
        std::fill(yDelR.begin(), yDelR.end(), 0.0);
        std::fill(gminHist.begin(), gminHist.end(), 1.0);
        hpos = gpos = ypos = 0;
        prevRaw = 0;
        smin.reset();
        audio.reset();
        for (auto& ch : mag)
            std::fill(std::begin(ch), std::end(ch), 0.0);
        eh = et = 0;
        for (auto& ch : hp)
            for (auto& b : ch)
                b.reset();
    }
    int latency() const { return D + La - 1; }
    // Largest value, within half a 4x step either side of the middle point, of the parabola through three
    // consecutive |u| points: the 4x grid reads between-point peaks low by up to 0.17 dB at fs/4 (#44).
    // Never below y1 and continuous in its inputs (no local-maximum test). Mirrors _parabola_peak.
    static double parabolaPeak(double y0, double y1, double y2) {
        const double b = 0.5 * (y2 - y0), d = y0 - 2.0 * y1 + y2;
        double pk = y1;
        pk = std::max(pk, y1 - 0.5 * b + 0.125 * d);
        pk = std::max(pk, y1 + 0.5 * b + 0.125 * d);
        if (d < 0.0 && std::abs(b) <= -0.5 * d)
            pk = std::max(pk, y1 - 0.5 * b * b / d);
        return pk;
    }
    // Returns TP-stage GR in dB; l/r are replaced by the delayed, gain-applied samples.
    double process(double& l, double& r, double ceilingDb) {
        // HF-adaptive guard (see Python LookaheadHannTP)
        double hs = 0, ts = 0, in[2] = {l, r};
        for (int ch = 0; ch < 2; ++ch) {
            ts += in[ch] * in[ch];
            double u = hp[ch][1].process(hp[ch][0].process(in[ch]));
            hs += u * u;
        }
        eh = aHf * eh + (1 - aHf) * hs;
        et = aHf * et + (1 - aHf) * ts;
        double frac = std::min(1.0, std::sqrt(eh / (et + 1e-20)));
        // detector history (newest at hpos)
        hpos = (hpos + P - 1) % P;
        histL[hpos] = l;
        histR[hpos] = r;
        double raw = 0;
        const double* h = fir->h;
        for (int k = 0; k < OS; ++k) {
            double sl = 0, sr = 0;
            for (int j = 0; j < P; ++j) {
                double c = h[k + OS * j];
                int idx = (hpos + j) % P;
                sl += c * histL[idx];
                sr += c * histR[idx];
            }
            mag[0][k + 2] = std::abs(sl);
            mag[1][k + 2] = std::abs(sr);
            raw = std::max({raw, std::abs(sl), std::abs(sr)});
        }
        if (interp) {
            for (auto& a : mag) {
                for (int m = 1; m <= OS; ++m)
                    raw = std::max(raw, parabolaPeak(a[m - 1], a[m], a[m + 1]));
                a[0] = a[OS];
                a[1] = a[OS + 1];
            }
        }
        double v = std::max(raw, prevRaw);
        prevRaw = raw;
        // |y[n-D]|
        yDelL[ypos] = l;
        yDelR[ypos] = r;
        int rd = (ypos + 1) % (D + 1);
        v = std::max({v, std::abs(yDelL[rd]), std::abs(yDelR[rd])});
        ypos = rd;
        double c = std::pow(10.0, (ceilingDb - guardDb) / 20.0) * std::pow(10.0, -hfGuardDb * frac / 20.0);
        double greq = std::min(1.0, c / std::max(v, 1e-12));
        double gm = smin.push(greq, La);
        gpos = (gpos + La - 1) % La;
        gminHist[gpos] = gm;
        double g = 0;
        for (int k = 0; k < La; ++k)
            g += hann[k] * gminHist[(gpos + k) % La];
        audio.process(l, r);
        l *= g;
        r *= g;
        return -20 * std::log10(g);
    }
};

// Oversampled C2 tanh soft-knee clip in the audio path, then LookaheadHannTP. Filtering the clipped
// signal back to 1x rebuilds overshoot (issue #25), so the second stage holds the ceiling.
// up(n) = resample_poly(y, os, 1) at L = 10 samples; down = resample_poly(., 1, os), 10 more.
// SoftClipOSTP.
struct SoftClipOSTP {
    static constexpr int L = PolyUpsampler::kLookahead;
    PolyUpsampler up;
    std::vector<double> hd;  // down filter, resamplePolyFir(1, os)
    std::array<std::vector<double>, 2> u;
    int upos = 0, ulen = 1;  // shaped upsampled ring, newest at upos
    std::vector<double> clipGr;
    int gpos = 0;  // clip GR, delayed to output time
    LookaheadHannTP bound;
    double kneeDb = 0.3, guardDb = 0.05;
    void prepare(double fs, int maxBlock, double ch, const SlotConfig& c) {
        bound.prepare(fs, maxBlock, ch, c);
        up.prepare(static_cast<int>(c.get("os", 4)));
        hd = resamplePolyFir(1, up.os);
        ulen = static_cast<int>(hd.size()) + up.os - 1;
        for (auto& v : u)
            v.assign(static_cast<size_t>(ulen), 0.0);
        clipGr.assign(static_cast<size_t>(L + bound.latency() + 1), 0.0);
        configure(fs, ch, c);
        reset();
    }
    void configure(double fs, double ch, const SlotConfig& c) {
        kneeDb = c.get("knee_db", 0.3);
        guardDb = c.get("guard_db", 0.05);
        bound.configure(fs, ch, c);
    }
    void reset() {
        up.reset();
        bound.reset();
        upos = gpos = 0;
        for (auto& v : u)
            std::fill(v.begin(), v.end(), 0.0);
        std::fill(clipGr.begin(), clipGr.end(), 0.0);
    }
    int latency() const { return 2 * L + bound.latency(); }
    double process(double& l, double& r, double ceilingDb) {
        const double k = std::pow(10.0, (ceilingDb - kneeDb) / 20), c = std::pow(10.0, (ceilingDb - guardDb) / 20);
        up.push(l, r);
        // shaped up(n - L): os new samples, oldest phase first so the newest lands at upos
        double pkIn = 1e-12, pkOut = 1e-12;
        for (int p = 0; p < up.os; ++p) {
            upos = (upos + ulen - 1) % ulen;
            for (int ch = 0; ch < 2; ++ch) {
                double v = up.phase(ch, p), a = std::abs(v);
                double s = a > k ? k + (c - k) * std::tanh((a - k) / (c - k)) : a;
                pkIn = std::max(pkIn, a);
                pkOut = std::max(pkOut, s);
                u[(size_t)ch][(size_t)upos] = v > 0 ? s : (v < 0 ? -s : 0.0);
            }
        }
        // down: out(n - 2L) = sum_m hd[m] * u[os*(n-2L) + 10*os - m]; that index is phase 0 of the
        // newest up block, i.e. offset os-1 from the newest ring entry
        double o[2];
        for (int ch = 0; ch < 2; ++ch) {
            double s = 0;
            const auto& uu = u[(size_t)ch];
            for (size_t m = 0; m < hd.size(); ++m)
                s += hd[m] * uu[(size_t)((upos + up.os - 1 + (int)m) % ulen)];
            o[ch] = s;
        }
        l = o[0];
        r = o[1];
        const double boundGr = bound.process(l, r, ceilingDb);
        // GR readout: what the clip took off the oversampled peak, plus the second stage. (Comparing
        // |in| with |out| sample by sample reads high wherever the filters move a zero crossing.)
        clipGr[(size_t)gpos] = pkIn > pkOut ? 20 * std::log10(pkIn / pkOut) : 0.0;
        gpos = (gpos + 1) % static_cast<int>(clipGr.size());
        return clipGr[(size_t)gpos] + boundGr;
    }
};

}  // namespace osl
