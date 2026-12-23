// osl::Meters - real-time-safe metering: BS.1770-4 loudness (momentary / short-term / gated
// integrated) and a 4x true-peak meter. No allocation after prepare().
#pragma once
#include "Dsp.h"
#include "TpFir.h"

namespace osl {

// K-weighting for any sample rate (BS.1770-4): a high shelf, then the RLB high-pass. Shared by the plugin's
// meter and the offline analysis, so they agree.
class KWeighting {
public:
    KWeighting() = default;
    explicit KWeighting(double fs) {
        {
            const double f0 = 1681.974450955533, gainDb = 3.999843853973347, q = 0.7071752369554196;
            const double k = std::tan(kPi * f0 / fs);
            const double high = std::pow(10.0, gainDb / 20), band = std::pow(high, 0.4996667741545416);
            const double a0 = 1 + k / q + k * k;
            shelf_.b0 = (high + band * k / q + k * k) / a0;
            shelf_.b1 = 2 * (k * k - high) / a0;
            shelf_.b2 = (high - band * k / q + k * k) / a0;
            shelf_.a1 = 2 * (k * k - 1) / a0;
            shelf_.a2 = (1 - k / q + k * k) / a0;
        }
        {
            const double f0 = 38.13547087602444, q = 0.5003270373238773;
            const double k = std::tan(kPi * f0 / fs);
            const double a0 = 1 + k / q + k * k;
            highpass_.b0 = 1;
            highpass_.b1 = -2;
            highpass_.b2 = 1;
            highpass_.a1 = 2 * (k * k - 1) / a0;
            highpass_.a2 = (1 - k / q + k * k) / a0;
        }
    }
    void reset() {
        shelf_.reset();
        highpass_.reset();
    }
    double process(double x) { return highpass_.process(shelf_.process(x)); }

private:
    Biquad shelf_, highpass_;
};

inline double powerToLufs(double power) {
    return -0.691 + 10 * std::log10(std::max(power, 1e-20));
}

class LoudnessMeter {
public:
    static constexpr double kNoReading = -100.0;

    void prepare(double fs) {
        for (auto& filter : weighting_)
            filter = KWeighting(fs);
        stepLength_ = static_cast<int>(std::lround(0.01 * fs));
        reset();
    }
    void reset() {
        for (auto& filter : weighting_)
            filter.reset();
        stepEnergy_ = 0;
        samplesInStep_ = 0;
        stepsDone_ = 0;
        std::fill(std::begin(stepPower_), std::end(stepPower_), 0.0);
        position_ = 0;
        resetIntegrated();
    }
    void resetIntegrated() {
        std::fill(std::begin(blockCount_), std::end(blockCount_), 0.0);
        std::fill(std::begin(blockPower_), std::end(blockPower_), 0.0);
        integrated_ = kNoReading;
    }

    void push(double left, double right) {
        const double weightedLeft = weighting_[0].process(left);
        const double weightedRight = weighting_[1].process(right);
        stepEnergy_ += weightedLeft * weightedLeft + weightedRight * weightedRight;
        if (++samplesInStep_ == stepLength_)
            finishStep();
    }

    // LUFS; kNoReading until there is enough signal.
    double momentary() const { return momentary_; }
    double shortTerm() const { return shortTerm_; }
    double integrated() const { return integrated_; }

private:
    // Energy is summed in 10 ms steps, so momentary (400 ms) and short-term (3 s) slide in 10 ms steps: with
    // 100 ms steps a 400 ms burst could be read 0.45 LU low (EBU Tech 3341 cases 13/14). The gating blocks
    // of the integrated value stay 400 ms every 100 ms (BS.1770: 75 % overlap).
    static constexpr int kStepsPerGatingHop = 10;
    static constexpr int kMomentarySteps = 40;
    static constexpr int kShortTermSteps = 300;
    // Gating blocks are kept as a histogram of their loudness, -70 .. +10 LUFS, so memory is fixed.
    static constexpr double kGateLufs = -70.0, kBinLu = 0.05;
    static constexpr int kBins = 1600;

    void finishStep() {
        stepPower_[position_] = stepEnergy_ / stepLength_;
        position_ = (position_ + 1) % kShortTermSteps;
        stepEnergy_ = 0;
        samplesInStep_ = 0;
        ++stepsDone_;
        if (stepsDone_ < kMomentarySteps)
            return;
        const double power = meanOfLast(kMomentarySteps);
        momentary_ = powerToLufs(power);
        shortTerm_ = stepsDone_ >= kShortTermSteps ? powerToLufs(meanOfLast(kShortTermSteps)) : kNoReading;
        if (stepsDone_ % kStepsPerGatingHop == 0) {
            addGatingBlock(power);
            integrated_ = computeIntegrated();
        }
    }

    void addGatingBlock(double power) {
        if (momentary_ <= kGateLufs)
            return;
        const int bin = std::min(kBins - 1, static_cast<int>((momentary_ - kGateLufs) / kBinLu));
        blockCount_[bin] += 1;
        blockPower_[bin] += power;
    }

    double computeIntegrated() const {
        const double ungated = meanAbove(kGateLufs);
        return ungated > kNoReading ? meanAbove(ungated - 10.0) : kNoReading;
    }

    // Loudness of the blocks in the bins whose upper edge is above `gate`.
    double meanAbove(double gate) const {
        double count = 0, power = 0;
        for (int bin = 0; bin < kBins; ++bin)
            if (kGateLufs + (bin + 1) * kBinLu > gate) {
                count += blockCount_[bin];
                power += blockPower_[bin];
            }
        return count > 0 ? powerToLufs(power / count) : kNoReading;
    }

    double meanOfLast(int steps) const {
        double sum = 0;
        for (int i = 1; i <= steps; ++i)
            sum += stepPower_[(position_ - i + kShortTermSteps) % kShortTermSteps];
        return sum / steps;
    }

    KWeighting weighting_[2];
    int stepLength_ = 480, samplesInStep_ = 0;
    double stepEnergy_ = 0;
    double stepPower_[kShortTermSteps]{};  // ring of the last 3 s
    int position_ = 0;
    int64_t stepsDone_ = 0;
    double blockCount_[kBins]{}, blockPower_[kBins]{};
    double momentary_ = kNoReading, shortTerm_ = kNoReading, integrated_ = kNoReading;
};

// 4x true-peak meter, max-hold until reset. At 44.1 kHz it has its own FIR, flat to 20 kHz; elsewhere it uses
// the 48 kHz design, which scales with the rate (flat to 36.75 kHz and beyond from 88.2 kHz up). The TP
// stage's 2x designs are not used: they rely on its parabolic interpolation, and a plain 2x grid reads
// further below the peak than a 4x one.
class TruePeakMeter {
public:
    void prepare(double fs) {
        design_ = std::lround(fs) == tpfir::kMeter44100.rate ? &tpfir::kMeter44100 : &tpfir::kShipped;
        tapsPerPhase_ = design_->taps / kFactor;
        reset();
    }
    void reset() {
        for (auto& ring : history_)
            std::fill(std::begin(ring), std::end(ring), 0.0);
        position_ = 0;
        held_ = 0;
    }
    void push(double left, double right) {
        position_ = (position_ + tapsPerPhase_ - 1) % tapsPerPhase_;
        history_[0][position_] = left;
        history_[1][position_] = right;
        held_ = std::max({held_, std::abs(left), std::abs(right)});
        for (const auto& ring : history_)
            for (int phase = 0; phase < kFactor; ++phase) {
                double sum = 0;
                for (int j = 0; j < tapsPerPhase_; ++j)
                    sum += design_->h[phase + kFactor * j] * ring[(position_ + j) % tapsPerPhase_];
                held_ = std::max(held_, std::abs(sum));
            }
    }
    double heldDb() const { return gainToDb(std::max(held_, 1e-10)); }
    void resetHold() { held_ = 0; }

private:
    static constexpr int kFactor = tpfir::kOS;
    static constexpr int kMaxTapsPerPhase = std::max(tpfir::kTaps, tpfir::kMeter44100.taps) / kFactor;

    const tpfir::Design* design_ = &tpfir::kShipped;
    int tapsPerPhase_ = tpfir::kTaps / kFactor;
    double history_[2][kMaxTapsPerPhase]{};  // newest at position_
    int position_ = 0;
    double held_ = 0;
};

}  // namespace osl
