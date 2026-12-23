// Linkers: overDb -> linkedDb, how much each channel follows the louder one.
#pragma once
#include "Stage.h"

namespace osl {

// amount 0 keeps the channels independent; 1 gives both the larger reduction.
inline void linkSample(Block& b, int i, double amount) {
    const double larger = std::max(b.overDb[0][i], b.overDb[1][i]);
    for (int ch = 0; ch < 2; ++ch)
        b.linkedDb[ch][i] = (1 - amount) * b.overDb[ch][i] + amount * larger;
    b.linkAmount[i] = amount;
}

struct DualMonoLink : StatelessStage {
    static constexpr const char* kName = "dual_mono";
    static constexpr const char* kDoc = "Independent channels.";

    void process(Block& b) {
        for (int i = 0; i < b.frames; ++i)
            linkSample(b, i, 0.0);
    }
};

struct FixedLink {
    static constexpr const char* kName = "fixed";
    static constexpr const char* kDoc = "r' = (1-amount) r + amount max(rL, rR). amount=1 is classic full link.";

    double amount = 1;

    void prepare(double fs, int, double character, const SlotConfig& c) { configure(fs, character, c); }
    void configure(double, double, const SlotConfig& c) { amount = c.get("amount", 1.0); }
    void reset() {}
    int latency() const { return 0; }

    void process(Block& b) {
        for (int i = 0; i < b.frames; ++i)
            linkSample(b, i, amount);
    }
};

struct CorrelationLink {
    static constexpr const char* kName = "correlation";
    static constexpr const char* kDoc =
        "Amount follows running L/R correlation: min + (max-min) * clamp((rho-thr)/(1-thr))^slope.";

    double minAmount = 0.5, maxAmount = 1, threshold = 0, slope = 1, averageCoef = 0;
    double crossPower = 0, leftPower = 0, rightPower = 0;

    void prepare(double fs, int, double character, const SlotConfig& c) {
        configure(fs, character, c);
        reset();
    }
    void configure(double fs, double, const SlotConfig& c) {
        minAmount = c.get("min", 0.5);
        maxAmount = c.get("max", 1.0);
        threshold = c.get("thr", 0.0);
        slope = c.get("slope", 1.0);
        averageCoef = msCoef(c.get("avg_ms", 100.0), fs);
    }
    void reset() { crossPower = leftPower = rightPower = 0; }
    int latency() const { return 0; }

    void process(Block& b) {
        const double a = averageCoef;
        for (int i = 0; i < b.frames; ++i) {
            const double left = b.audio[0][i], right = b.audio[1][i];
            crossPower = (1 - a) * left * right + a * crossPower;
            leftPower = (1 - a) * left * left + a * leftPower;
            rightPower = (1 - a) * right * right + a * rightPower;
            const double correlation = crossPower / std::sqrt(leftPower * rightPower + 1e-20);
            const double strength = std::clamp((correlation - threshold) / (1 - threshold), 0.0, 1.0);
            linkSample(b, i, minAmount + (maxAmount - minAmount) * std::pow(strength, slope));
        }
    }
};

struct MidWeightedLink {
    static constexpr const char* kName = "mid_weighted";
    static constexpr const char* kDoc = "Link amount follows how much of the overshoot is mid (centre) energy.";

    double minAmount = 0.3, maxAmount = 1, averageCoef = 0;
    double midPower = 0, sidePower = 0;

    void prepare(double fs, int, double character, const SlotConfig& c) {
        configure(fs, character, c);
        reset();
    }
    void configure(double fs, double, const SlotConfig& c) {
        minAmount = c.get("min", 0.3);
        maxAmount = c.get("max", 1.0);
        averageCoef = msCoef(c.get("avg_ms", 5.0), fs);
    }
    void reset() { midPower = sidePower = 0; }
    int latency() const { return 0; }

    void process(Block& b) {
        const double a = averageCoef;
        for (int i = 0; i < b.frames; ++i) {
            const double mid = 0.5 * (b.audio[0][i] + b.audio[1][i]);
            const double side = 0.5 * (b.audio[0][i] - b.audio[1][i]);
            midPower = (1 - a) * mid * mid + a * midPower;
            sidePower = (1 - a) * side * side + a * sidePower;
            linkSample(b, i, minAmount + (maxAmount - minAmount) * midPower / (midPower + sidePower + 1e-20));
        }
    }
};

}  // namespace osl
