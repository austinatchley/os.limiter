// osl::Meters - real-time-safe metering: BS.1770-4 loudness (momentary / short-term / gated
// integrated) and a 4x true-peak meter. No allocation after prepare().
#pragma once
#include <array>

#include "Dsp.h"
#include "TpFir.h"

namespace osl {

// K-weighting (pre-filter shelf + RLB high-pass) for any sample rate (BS.1770-4). Shared by the
// plugin meter and osl::analysis, so they agree.
inline void kWeighting(double fs, Biquad& shelf, Biquad& hp) {
    double f0 = 1681.974450955533, G = 3.999843853973347, Q = 0.7071752369554196;
    double K = std::tan(kPi * f0 / fs), Vh = std::pow(10.0, G / 20), Vb = std::pow(Vh, 0.4996667741545416);
    double a0 = 1 + K / Q + K * K;
    shelf.b0 = (Vh + Vb * K / Q + K * K) / a0;
    shelf.b1 = 2 * (K * K - Vh) / a0;
    shelf.b2 = (Vh - Vb * K / Q + K * K) / a0;
    shelf.a1 = 2 * (K * K - 1) / a0;
    shelf.a2 = (1 - K / Q + K * K) / a0;
    f0 = 38.13547087602444;
    Q = 0.5003270373238773;
    K = std::tan(kPi * f0 / fs);
    double d = 1 + K / Q + K * K;
    hp.b0 = 1;
    hp.b1 = -2;
    hp.b2 = 1;
    hp.a1 = 2 * (K * K - 1) / d;
    hp.a2 = (1 - K / Q + K * K) / d;
}

class LoudnessMeter {
public:
    // Energy is accumulated in 10 ms sub-blocks, so momentary (400 ms) and short-term (3 s) slide in
    // 10 ms steps: with 100 ms steps a 400 ms burst could be read 0.45 LU low (EBU Tech 3341 cases
    // 13/14). Gating blocks for the integrated value stay 400 ms every 100 ms (BS.1770: 75 % overlap).
    static constexpr int kSubsPerBlock = 10;  // 100 ms
    static constexpr int kMSubs = 40;         // 400 ms
    static constexpr int kStSubs = 300;       // 3 s
    static constexpr double kHistLo = -70.0, kHistStep = 0.05;
    static constexpr int kHistBins = 1600;  // -70 .. +10 LUFS

    void prepare(double fs) {
        for (int c = 0; c < 2; ++c) {
            kWeighting(fs, sh_[c], hp_[c]);
        }
        subLen_ = static_cast<int>(std::lround(0.01 * fs));
        reset();
    }
    void reset() {
        for (int c = 0; c < 2; ++c) {
            sh_[c].reset();
            hp_[c].reset();
        }
        acc_ = 0;
        n_ = 0;
        subs_ = 0;
        std::fill(std::begin(ring_), std::end(ring_), 0.0);
        pos_ = 0;
        resetIntegrated();
    }
    void resetIntegrated() {
        std::fill(std::begin(cnt_), std::end(cnt_), 0.0);
        std::fill(std::begin(esum_), std::end(esum_), 0.0);
        integrated_ = -100.0;
    }

    void push(double l, double r) {
        double kl = hp_[0].process(sh_[0].process(l)), kr = hp_[1].process(sh_[1].process(r));
        acc_ += kl * kl + kr * kr;
        if (++n_ == subLen_) {
            ring_[pos_] = acc_ / subLen_;
            pos_ = (pos_ + 1) % kStSubs;
            acc_ = 0;
            n_ = 0;
            ++subs_;
            if (subs_ >= kMSubs) {
                double e = meanLast(kMSubs);
                momentary_ = toLufs(e);
                shortTerm_ = subs_ >= kStSubs ? toLufs(meanLast(kStSubs)) : -100.0;
                if (subs_ % kSubsPerBlock == 0) {  // a gating block (400 ms, 75 % overlap) completed
                    if (momentary_ > kHistLo) {
                        int b = std::min(kHistBins - 1, static_cast<int>((momentary_ - kHistLo) / kHistStep));
                        cnt_[b] += 1;
                        esum_[b] += e;
                    }
                    integrated_ = computeIntegrated();
                }
            }
        }
    }

    double momentary() const { return momentary_; }
    double shortTerm() const { return shortTerm_; }
    double integrated() const { return integrated_; }
    double computeIntegrated() const {
        double n = 0, e = 0;
        for (int b = 0; b < kHistBins; ++b) {
            n += cnt_[b];
            e += esum_[b];
        }
        if (n == 0)
            return -100.0;
        double rel = toLufs(e / n) - 10.0;
        n = e = 0;
        for (int b = 0; b < kHistBins; ++b)
            if (kHistLo + (b + 1) * kHistStep > rel) {  // bin's upper edge above the relative gate
                n += cnt_[b];
                e += esum_[b];
            }
        return n > 0 ? toLufs(e / n) : -100.0;
    }

private:
    static double toLufs(double e) { return -0.691 + 10.0 * std::log10(std::max(e, 1e-20)); }
    double meanLast(int k) const {
        double s = 0;
        for (int i = 1; i <= k; ++i)
            s += ring_[(pos_ - i + kStSubs) % kStSubs];
        return s / k;
    }
    Biquad sh_[2], hp_[2];
    int subLen_ = 480, n_ = 0, pos_ = 0;
    long subs_ = 0;
    double acc_ = 0;
    double ring_[kStSubs]{};  // plain arrays: indexed by int
    double cnt_[kHistBins]{}, esum_[kHistBins]{};
    double momentary_ = -100, shortTerm_ = -100, integrated_ = -100;
};

// 4x true-peak meter, max-hold until reset. At 44.1 kHz it has its own FIR, flat to 20 kHz; elsewhere it uses
// the 48 kHz design, which scales with the rate (flat to 36.75 kHz and beyond from 88.2 kHz up). The TP
// stage's 2x designs are not used: they rely on its parabolic interpolation, and a plain 2x grid reads
// further below the peak than a 4x one.
class TruePeakMeter {
public:
    void prepare(double fs) {
        fir_ = std::lround(fs) == tpfir::kMeter44100.rate ? &tpfir::kMeter44100 : &tpfir::kShipped;
        P_ = fir_->taps / tpfir::kOS;
        reset();
    }
    void reset() {
        std::fill(&h_[0][0], &h_[0][0] + 2 * kMaxP, 0.0);
        pos_ = 0;
        held_ = 0;
    }
    void push(double l, double r) {
        pos_ = (pos_ + P_ - 1) % P_;
        h_[0][pos_] = l;
        h_[1][pos_] = r;
        const double* h = fir_->h;
        for (int c = 0; c < 2; ++c) {
            held_ = std::max(held_, std::abs(c ? r : l));
            for (int k = 0; k < tpfir::kOS; ++k) {
                double s = 0;
                for (int j = 0; j < P_; ++j)
                    s += h[k + tpfir::kOS * j] * h_[c][(pos_ + j) % P_];
                held_ = std::max(held_, std::abs(s));
            }
        }
    }
    double heldDb() const { return 20 * std::log10(std::max(held_, 1e-10)); }
    void resetHold() { held_ = 0; }

private:
    static constexpr int kMaxP = std::max(tpfir::kTaps, tpfir::kMeter44100.taps) / tpfir::kOS;
    const tpfir::Design* fir_ = &tpfir::kShipped;
    int P_ = tpfir::kTaps / tpfir::kOS;
    double h_[2][kMaxP]{};
    int pos_ = 0;
    double held_ = 0;
};

}  // namespace osl
