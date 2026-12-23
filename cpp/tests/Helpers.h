// Signals, engine setups and measurements shared by the C++ tests.
#pragma once
#include <doctest/doctest.h>

#include <random>

#include "osl/Limiter.h"

namespace test {

constexpr double kCeilingDb = -0.6;        // the default
constexpr double kPeakToleranceDb = 1e-4;  // sample peak
constexpr double kTruePeakToleranceDb = 0.01;

struct Audio {
    osl::IndexedVector<float> left, right;

    explicit Audio(int frames, float value = 0.0f) : left(frames, value), right(frames, value) {}
    int frames() const { return static_cast<int>(left.size()); }
};

// A 41 Hz bass with 50 Hz kicks every half second, and noise that differs between the channels.
inline Audio bassAndNoise(int frames, unsigned seed) {
    std::mt19937 random(seed);
    std::normal_distribution<float> noise(0, 0.35f);
    const auto sine = [](double hz, int i) {
        return static_cast<float>(std::sin(2 * osl::kPi * hz * i / 48000.0));
    };
    Audio audio(frames);
    for (int i = 0; i < frames; ++i) {
        const float kick = i % 24000 < 2000 ? 1.6f * sine(50, i) : 0.0f;
        const float bass = 0.9f * sine(41, i) + kick;
        audio.left[i] = bass + noise(random);
        audio.right[i] = 0.9f * bass + noise(random);
    }
    return audio;
}

// Runs `audio` through the limiter in place.
inline void process(osl::Limiter& limiter, Audio& audio, int blockSize) {
    for (int start = 0; start < audio.frames(); start += blockSize) {
        const int count = std::min(blockSize, audio.frames() - start);
        limiter.process(&audio.left[start], &audio.right[start], count);
    }
}

inline bool allFinite(const Audio& audio) {
    const auto finite = [](float x) {
        return std::isfinite(x);
    };
    return std::all_of(audio.left.begin(), audio.left.end(), finite) &&
           std::all_of(audio.right.begin(), audio.right.end(), finite);
}

inline double samplePeak(const Audio& audio) {
    float peak = 0;
    for (int i = 0; i < audio.frames(); ++i)
        peak = std::max({peak, std::abs(audio.left[i]), std::abs(audio.right[i])});
    return static_cast<double>(peak);
}

inline double samplePeakDb(const Audio& audio) {
    return osl::gainToDb(samplePeak(audio) + 1e-30);
}

// True peak read by the engine's own 48 kHz interpolator. The independent meters are in the Python tests.
inline double truePeakDb(const Audio& audio) {
    constexpr int kFactor = osl::tpfir::kOS, kTapsPerPhase = osl::tpfir::kTaps / kFactor;
    double peak = 0;
    for (const auto* channel : {&audio.left, &audio.right})
        for (int i = kTapsPerPhase; i < audio.frames(); ++i)
            for (int phase = 0; phase < kFactor; ++phase) {
                double sum = 0;
                for (int j = 0; j < kTapsPerPhase; ++j)
                    sum += osl::tpfir::kH[phase + kFactor * j] * static_cast<double>((*channel)[i - j]);
                peak = std::max(peak, std::abs(sum));
            }
    return osl::gainToDb(peak);
}

inline osl::Config configWith(const std::vector<std::string>& settings) {
    osl::Config config;
    for (const auto& setting : settings)
        config.set(setting);
    return config;
}

// One engine setup to test: the default chain with these settings applied.
struct Variant {
    std::string name;
    std::vector<std::string> settings;

    osl::Config config() const {
        osl::Config config = configWith(settings);
        // Present before prepare(), so that setSlotParam("linker", "min", ...) takes effect.
        if (config.linker.type == "correlation" || config.linker.type == "mid_weighted")
            config.linker.params["min"] = 0.5;
        return config;
    }
    bool holdsCeiling() const { return name != "tp.type=none"; }
};

// Every component swapped into the default chain, plus the options that take another code path.
inline std::vector<Variant> allVariants() {
    std::vector<Variant> variants;
    for (const auto& component : osl::allComponents())
        variants.push_back({component.setting(), {component.setting()}});
    variants.push_back({"detector.align=false", {"detector.type=true_peak", "detector.align=false"}});
    variants.push_back({"window.lf_path=1", {"window.lf_path=1"}});
    return variants;
}

}  // namespace test
