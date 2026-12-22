// osl::analysis - offline measurements, first ported from the retired Python analysis (osl_analyze
// --check compares every metric with values stored in fixtures/analysis). Allocates freely: never
// call from the audio thread.
#pragma once
#include <limits>
#include <map>
#include <string>
#include <vector>

#include "Components.h"
#include "Fft.h"
#include "Meters.h"

namespace osl::analysis {

// Stereo signal, one vector per channel (numpy shape (n, 2) transposed).
struct Stereo {
    std::vector<double> l, r;
    size_t size() const { return l.size(); }
    const std::vector<double>& ch(int c) const { return c ? r : l; }
};

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

inline double db(double x, double floor = 1e-12) {
    return 20 * std::log10(std::max(std::abs(x), floor));
}

inline double samplePeakDb(const Stereo& x) {
    double m = 0;
    for (int c = 0; c < 2; ++c)
        for (double v : x.ch(c))
            m = std::max(m, std::abs(v));
    return db(m);
}

// resample_poly(x, os, 1) peak: same interpolator as the true_peak detector, streamed with a
// zero flush so the last output samples see the zero-extended signal, as resample_poly does.
inline double truePeakDb(const Stereo& x, int os = 4) {
    PolyUpsampler up;
    up.prepare(os);
    const int L = PolyUpsampler::kLookahead;
    const int64_t n = static_cast<int64_t>(x.size());
    double m = 0;
    for (int64_t t = 0; t < n + L; ++t) {
        up.push(t < n ? x.l[(size_t)t] : 0.0, t < n ? x.r[(size_t)t] : 0.0);
        if (t < L)
            continue;
        for (int c = 0; c < 2; ++c)
            for (int p = 0; p < up.os; ++p)
                m = std::max(m, std::abs(up.phase(c, p)));
    }
    return db(m);
}

// 16x reference: firwin(16*64+1, 1/16, kaiser 12) * 16, upfirdn, centred (truePeakRefDb in Python).
inline double truePeakRefDb(const Stereo& x, int os = 16) {
    auto h = firwinKaiser(16 * 64 + 1, 1.0 / os, 12.0);
    for (auto& v : h)
        v *= os;
    const int64_t taps = static_cast<int64_t>(h.size()), d = (taps - 1) / 2, n = static_cast<int64_t>(x.size());
    double m = 0;
    for (int c = 0; c < 2; ++c) {
        const auto& v = x.ch(c);
        for (int64_t j = 0; j < os * n; ++j) {
            // u[j] = sum_k h[j + d - os*k] v[k]
            const int64_t jd = j + d;
            int64_t kHi = std::min(n - 1, jd / os), kLo = std::max<int64_t>(0, (jd - (taps - 1) + os - 1) / os);
            double s = 0;
            for (int64_t k = kLo; k <= kHi; ++k)
                s += h[(size_t)(jd - os * k)] * v[(size_t)k];
            m = std::max(m, std::abs(s));
        }
    }
    return db(m);
}

// ITU-R BS.1770-4 integrated loudness (gated), block form as in Python lufs_i.
inline double lufsI(const Stereo& x, double fs) {
    const double negInf = -std::numeric_limits<double>::infinity();
    const int64_t n = static_cast<int64_t>(x.size()), blk = static_cast<int64_t>(0.4 * fs),
                  hop = static_cast<int64_t>(0.1 * fs);
    if (n < blk)
        return negInf;
    std::vector<double> cum[2];
    for (int c = 0; c < 2; ++c) {
        Biquad sh, hp;
        kWeighting(fs, sh, hp);
        cum[c].assign((size_t)n + 1, 0.0);
        for (int64_t i = 0; i < n; ++i) {
            double y = hp.process(sh.process(x.ch(c)[(size_t)i]));
            cum[c][(size_t)i + 1] = cum[c][(size_t)i] + y * y;
        }
    }
    const int64_t nb = 1 + (n - blk) / hop;
    std::vector<double> zs((size_t)nb), lk((size_t)nb);
    for (int64_t b = 0; b < nb; ++b) {
        int64_t st = b * hop;
        double z = 0;
        for (int c = 0; c < 2; ++c)
            z += (cum[c][(size_t)(st + blk)] - cum[c][(size_t)st]) / static_cast<double>(blk);
        zs[(size_t)b] = z;
        lk[(size_t)b] = -0.691 + 10 * std::log10(std::max(z, 1e-20));
    }
    double s = 0;
    int64_t cnt = 0;
    for (int64_t b = 0; b < nb; ++b)
        if (lk[(size_t)b] > -70) {
            s += zs[(size_t)b];
            ++cnt;
        }
    if (!cnt)
        return negInf;
    const double rel = -0.691 + 10 * std::log10(s / static_cast<double>(cnt)) - 10;
    s = 0;
    cnt = 0;
    for (int64_t b = 0; b < nb; ++b)
        if (lk[(size_t)b] > -70 && lk[(size_t)b] > rel) {
            s += zs[(size_t)b];
            ++cnt;
        }
    return -0.691 + 10 * std::log10(s / static_cast<double>(cnt));
}

// scipy.signal.welch(g, fs, nperseg=8192): periodic Hann, 50 % overlap, constant detrend,
// one-sided density. Returns (freqs, Pxx).
inline std::pair<std::vector<double>, std::vector<double>> welch(const std::vector<double>& g, double fs,
                                                                 size_t nperseg = 8192) {
    const size_t n = g.size();
    if (nperseg > n)
        nperseg = n;
    const size_t noverlap = nperseg / 2, step = nperseg - noverlap, nseg = (n - nperseg) / step + 1,
                 nf = nperseg / 2 + 1;
    std::vector<double> w(nperseg);
    double ws = 0;
    for (size_t i = 0; i < nperseg; ++i) {
        w[i] = 0.5 - 0.5 * std::cos(2 * kPi * static_cast<double>(i) / static_cast<double>(nperseg));
        ws += w[i] * w[i];
    }
    const double scale = 1.0 / (fs * ws);
    std::vector<double> P(nf, 0.0), seg(nperseg);
    for (size_t s = 0; s < nseg; ++s) {
        double mean = 0;
        for (size_t i = 0; i < nperseg; ++i)
            mean += g[s * step + i];
        mean /= static_cast<double>(nperseg);
        for (size_t i = 0; i < nperseg; ++i)
            seg[i] = (g[s * step + i] - mean) * w[i];
        auto F = rfft(seg);
        for (size_t k = 0; k < nf; ++k) {
            double p = std::norm(F[k]) * scale;
            bool edge = k == 0 || (nperseg % 2 == 0 && k == nf - 1);
            P[k] += edge ? p : 2 * p;
        }
    }
    std::vector<double> f(nf);
    for (size_t k = 0; k < nf; ++k) {
        P[k] /= static_cast<double>(nseg);
        f[k] = static_cast<double>(k) * fs / static_cast<double>(nperseg);
    }
    return {f, P};
}

// Spectrum of the gain signal (gain_modulation in Python): {"gmod_lf", "gmod_hf"} in dB.
inline std::map<std::string, double> gainModulation(const std::vector<double>& grTotalDb, double fs) {
    double mean = 0;
    for (double v : grTotalDb)
        mean += v;
    mean /= static_cast<double>(std::max<size_t>(1, grTotalDb.size()));
    std::vector<double> g(grTotalDb.size());
    bool allZero = true;
    for (size_t i = 0; i < g.size(); ++i) {
        g[i] = grTotalDb[i] - mean;
        allZero &= std::abs(g[i]) <= 1e-8;
    }
    if (allZero)
        return {{"gmod_lf", -200.0}, {"gmod_hf", -200.0}};
    const auto wp = welch(g, fs);
    const auto& f = wp.first;
    const auto& P = wp.second;  // not a structured binding: lambdas may not capture those in C++17
    const double df = f.size() > 1 ? f[1] - f[0] : 0.0;
    auto band = [&](double a, double b) {
        double s = 0;
        for (size_t k = 0; k < f.size(); ++k)
            if (f[k] >= a && f[k] < b)
                s += P[k];
        return 10 * std::log10(s * df + 1e-30);
    };
    return {{"gmod_lf", band(20, 250)}, {"gmod_hf", band(1000, fs / 2)}};
}

// Energy-rise onset detector on the (pre-limiter) input.
inline std::vector<int64_t> onsets(const Stereo& x, double fs, double minGapMs = 80) {
    const size_t n = x.size();
    std::vector<double> m(n);
    double mmax = 0;
    for (size_t i = 0; i < n; ++i) {
        m[i] = std::max(std::abs(x.l[i]), std::abs(x.r[i]));
        mmax = std::max(mmax, m[i]);
    }
    const double a = std::exp(-1 / (0.005 * fs)), a2 = std::exp(-1 / (0.050 * fs));
    double env = 0, slow = 0, gap = minGapMs * 1e-3 * fs;
    bool prev = false;
    int64_t last = -1000000000;
    std::vector<int64_t> out;
    for (size_t i = 0; i < n; ++i) {
        env = (1 - a) * m[i] + a * env;
        slow = (1 - a2) * m[i] + a2 * slow;
        bool trig = env > 2.0 * slow && env > 0.05 * mmax;
        if (trig && !prev && static_cast<double>(static_cast<int64_t>(i) - last) > gap) {
            out.push_back((int64_t)i);
            last = (int64_t)i;
        }
        prev = trig;
    }
    return out;
}

// Change in transient-to-body ratio at onsets (dB). NaN if no onset is usable.
inline double punch(const Stereo& xIn, const Stereo& yOut, double fs, const std::vector<int64_t>& ons) {
    if (ons.empty())
        return kNaN;
    const int64_t a = static_cast<int64_t>(0.010 * fs), b0 = static_cast<int64_t>(0.030 * fs),
                  b1 = static_cast<int64_t>(0.120 * fs);
    const int64_t n = static_cast<int64_t>(xIn.size());
    double sum = 0;
    int cnt = 0;
    for (int64_t i : ons) {
        if (i + b1 >= n)
            continue;
        const int64_t s = std::max<int64_t>(0, i - static_cast<int64_t>(0.002 * fs));
        auto tb = [&](const Stereo& z) {
            double pk = 0, e = 0;
            for (int64_t k = s; k < std::min(n, i + a); ++k)
                pk = std::max({pk, std::abs(z.l[(size_t)k]), std::abs(z.r[(size_t)k])});
            for (int64_t k = i + b0; k < i + b1; ++k)
                e += z.l[(size_t)k] * z.l[(size_t)k] + z.r[(size_t)k] * z.r[(size_t)k];
            double body = std::sqrt(e / static_cast<double>(2 * (b1 - b0))) + 1e-12;
            return pk / body;
        };
        sum += db(tb(yOut)) - db(tb(xIn));
        ++cnt;
    }
    return cnt ? sum / cnt : kNaN;
}

// Level of the spectral line at f relative to refF (steady state: last 75 %, Blackman, rfft).
inline double toneLevel(const Stereo& y, double fs, double f, double refF) {
    const size_t n = y.size(), st = n / 4, m = n - st;
    std::vector<double> seg(m);
    for (size_t i = 0; i < m; ++i) {
        double w = 0.42 - 0.5 * std::cos(2 * kPi * static_cast<double>(i) / static_cast<double>(m - 1)) +
                   0.08 * std::cos(4 * kPi * static_cast<double>(i) / static_cast<double>(m - 1));
        seg[i] = 0.5 * (y.l[st + i] + y.r[st + i]) * w;
    }
    auto F = rfft(seg);
    auto pick = [&](double q) {
        size_t best = 0;
        double bd = std::numeric_limits<double>::infinity();
        for (size_t k = 0; k < F.size(); ++k) {
            double d = std::abs(static_cast<double>(k) * fs / static_cast<double>(m) - q);
            if (d < bd) {
                bd = d;
                best = k;
            }
        }
        double mx = 0;
        for (size_t k = best >= 2 ? best - 2 : 0; k < std::min(F.size(), best + 3); ++k)
            mx = std::max(mx, std::abs(F[k]));
        return mx;
    };
    return db(pick(f) / pick(refF));
}

// Mean |GR_L - GR_R| (dB) while limiting.
inline double imageWander(const std::vector<double>& grL, const std::vector<double>& grR) {
    double s = 0;
    size_t cnt = 0;
    for (size_t i = 0; i < grL.size(); ++i)
        if (std::max(grL[i], grR[i]) > 0.05) {
            s += std::abs(grL[i] - grR[i]);
            ++cnt;
        }
    return cnt ? s / static_cast<double>(cnt) : 0.0;
}

struct Probe {
    std::string name;
    double f, ref;
};

// Per-sample engine traces, aligned with the output (as Python's ctx.sig): stage-1 GR per
// channel and TP-stage GR, all dB.
struct Traces {
    std::vector<double> grL, grR, tpGr;
    int latency = 0;
    double cpuSeconds = 0;
};

// measure(): every metric Python's analysis.measure returns, same keys.
inline std::map<std::string, double> measure(const Stereo& xInGained, const Stereo& out, const Traces& tr, double fs,
                                             const std::vector<int64_t>* ons = nullptr,
                                             const std::vector<Probe>& probes = {}) {
    std::map<std::string, double> m;
    const size_t n = tr.tpGr.size();
    std::vector<double> grMax(n), total(n);
    double grPeak = 0, actSum = 0, tpMax = 0;
    size_t act = 0, tpAct = 0;
    for (size_t i = 0; i < n; ++i) {
        grMax[i] = std::max(tr.grL[i], tr.grR[i]);
        total[i] = grMax[i] + tr.tpGr[i];
        grPeak = std::max(grPeak, grMax[i]);
        if (grMax[i] > 0.01) {
            actSum += grMax[i];
            ++act;
        }
        if (tr.tpGr[i] > 0.01)
            ++tpAct;
        tpMax = std::max(tpMax, tr.tpGr[i]);
    }
    m["lufs_in"] = lufsI(xInGained, fs);
    m["lufs_out"] = lufsI(out, fs);
    m["tp_out"] = truePeakDb(out);
    m["tp_ref16"] = truePeakRefDb(out);
    m["sp_out"] = samplePeakDb(out);
    m["gr_max"] = grPeak;
    m["gr_mean_active"] = act ? actSum / static_cast<double>(act) : 0.0;
    m["tp_active_pct"] = 100.0 * static_cast<double>(tpAct) / static_cast<double>(std::max<size_t>(1, n));
    m["tp_gr_max"] = tpMax;
    m["image_wander"] = imageWander(tr.grL, tr.grR);
    m["latency"] = tr.latency;
    m["rt_factor"] = (static_cast<double>(out.size()) / fs) / std::max(tr.cpuSeconds, 1e-9);
    m["lufs_delta"] = m["lufs_out"] - m["lufs_in"];
    for (auto& [k, v] : gainModulation(total, fs))
        m[k] = v;
    m["punch"] = punch(xInGained, out, fs, ons ? *ons : onsets(xInGained, fs));
    for (auto& p : probes)
        m[p.name] = toneLevel(out, fs, p.f, p.ref);
    return m;
}

}  // namespace osl::analysis
