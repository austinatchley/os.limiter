// Smoothers: envelopeDb -> reductionDb. They round the corners of the gain signal, which would otherwise be
// heard as distortion.
#pragma once
#include "Stage.h"

namespace osl {

struct NoSmoother : StatelessStage {
    static constexpr const char* kName = "none";
    static constexpr const char* kDoc = "No smoothing (C0).";

    void process(Block& b) {
        for (int ch = 0; ch < 2; ++ch)
            std::copy_n(b.envelopeDb[ch].data(), b.frames, b.reductionDb[ch].data());
    }
};

struct CascadeSmoother {
    static constexpr const char* kName = "cascade";
    static constexpr const char* kDoc = "Critically damped cascade of identical one-poles (order 3 = C2).";
    static constexpr int kMaxOrder = 8;

    double coef = 0, state[2][kMaxOrder]{};
    int order = 2;

    void prepare(double fs, int, double character, const SlotConfig& c) {
        configure(fs, character, c);
        reset();
    }
    void configure(double fs, double character, const SlotConfig& c) {
        const double tauMs = characterMap(0.25, 0.15 * std::sqrt(8.0), 1.2, Curve::Geometric, character);
        coef = msCoef(c.get("tau_ms", tauMs), fs);
        order = std::clamp(static_cast<int>(c.get("order", 2)), 1, kMaxOrder);
    }
    void reset() {
        for (auto& poles : state)
            std::fill(std::begin(poles), std::end(poles), 0.0);
    }
    int latency() const { return 0; }

    void process(Block& b) {
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < b.frames; ++i) {
                double value = b.envelopeDb[ch][i];
                for (int k = 0; k < order; ++k) {
                    state[ch][k] = glide(state[ch][k], value, coef);
                    value = state[ch][k];
                }
                b.reductionDb[ch][i] = value;
            }
    }
};

struct SlewJerkSmoother {
    static constexpr const char* kName = "slew_jerk";
    static constexpr const char* kDoc = "Slew/jerk-limited gain control (AL-1 Mode 1 style).";

    double maxRise = 0, maxFall = 0, maxJerk = 0, leadSamples = 1;  // per sample
    double value[2]{}, velocity[2]{};

    void prepare(double fs, int, double character, const SlotConfig& c) {
        configure(fs, character, c);
        reset();
    }
    void configure(double fs, double character, const SlotConfig& c) {
        const double samplesPerMs = fs / 1000.0;
        maxRise = c.get("att_db_per_ms", characterMap(8.0, 1.5, Curve::Geometric, character)) / samplesPerMs;
        maxFall = c.get("rel_db_per_ms", characterMap(0.4, 0.05, Curve::Geometric, character)) / samplesPerMs;
        maxJerk = c.get("jerk_db_per_ms2", characterMap(40.0, 3.0, Curve::Geometric, character)) /
                  (samplesPerMs * samplesPerMs);
        leadSamples = std::max(1.0, c.get("lead_ms", 0.1) * samplesPerMs);
    }
    void reset() { value[0] = value[1] = velocity[0] = velocity[1] = 0; }
    int latency() const { return 0; }

    void process(Block& b) {
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < b.frames; ++i) {
                const double wanted = std::clamp((b.envelopeDb[ch][i] - value[ch]) / leadSamples, -maxFall, maxRise);
                velocity[ch] += std::clamp(wanted - velocity[ch], -maxJerk, maxJerk);
                value[ch] += velocity[ch];
                if (value[ch] < 0)
                    value[ch] = velocity[ch] = 0;
                b.reductionDb[ch][i] = value[ch];
            }
    }
};

// Follows a fixed S-curve up to each new peak, then the envelope back down. Shape::at maps 0..1 to 0..1.
template <class Shape>
struct ShapedSmoother : Shape {
    double phaseStep = 1, postCoef = 0;
    double current[2]{}, start[2]{}, goal[2]{}, phase[2]{1, 1}, output[2]{};

    void prepare(double fs, int, double character, const SlotConfig& c) {
        configure(fs, character, c);
        reset();
    }
    void configure(double fs, double character, const SlotConfig& c) {
        const double lengthMs = c.get("len_ms", characterMap(0.3, 3.0, Curve::Geometric, character));
        phaseStep = 1.0 / std::max(1.0, lengthMs * 1e-3 * fs);
        postCoef = msCoef(c.get("post_ms", 0.2), fs);
    }
    void reset() {
        for (int ch = 0; ch < 2; ++ch) {
            current[ch] = start[ch] = goal[ch] = output[ch] = 0;
            phase[ch] = 1;
        }
    }
    int latency() const { return 0; }

    void process(Block& b) {
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < b.frames; ++i) {
                const double target = b.envelopeDb[ch][i];
                if (target > goal[ch] + 1e-9) {
                    start[ch] = current[ch];
                    goal[ch] = target;
                    phase[ch] = 0;
                }
                if (phase[ch] < 1) {
                    phase[ch] = std::min(1.0, phase[ch] + phaseStep);
                    current[ch] = start[ch] + (goal[ch] - start[ch]) * Shape::at(phase[ch]);
                } else {
                    current[ch] = goal[ch] = target;
                }
                output[ch] = glide(output[ch], current[ch], postCoef);
                b.reductionDb[ch][i] = output[ch];
            }
    }
};

struct RaisedCosine {
    static constexpr const char* kName = "raised_cosine";
    static constexpr const char* kDoc = "Causal raised-cosine shaped transitions.";
    static double at(double p) { return 0.5 - 0.5 * std::cos(kPi * p); }
};

struct Smoothstep {
    static constexpr const char* kName = "smoothstep";
    static constexpr const char* kDoc = "Causal smoothstep shaped transitions.";
    static double at(double p) { return p * p * (3 - 2 * p); }
};

using RaisedCosineSmoother = ShapedSmoother<RaisedCosine>;
using SmoothstepSmoother = ShapedSmoother<Smoothstep>;

}  // namespace osl
