// Windows: linkedDb -> heldDb. Holding the largest reduction for part of a bass cycle keeps the gain from
// following the waveform, which would distort it.
#pragma once
#include "Stage.h"

namespace osl {

constexpr double kMaxWindowMs = 50.0;

inline int maxWindowSamples(double fs) {
    return static_cast<int>(kMaxWindowMs * 1e-3 * fs);
}

struct NoWindow : StatelessStage {
    static constexpr const char* kName = "none";
    static constexpr const char* kDoc = "No hold.";

    void process(Block& b) {
        for (int ch = 0; ch < 2; ++ch)
            std::copy_n(b.linkedDb[ch].data(), b.frames, b.heldDb[ch].data());
    }
};

struct FixedWindow {
    static constexpr const char* kName = "fixed";
    static constexpr const char* kDoc = "Fixed hold; Character morphs 0.5 -> 15 ms.";

    SlidingMax held[2];
    int64_t windowSamples = 1;
    double windowMs = 0;

    void prepare(double fs, int, double character, const SlotConfig& c) {
        for (auto& window : held)
            window.prepare(maxWindowSamples(fs) + 2);
        configure(fs, character, c);
        reset();
    }
    void configure(double fs, double character, const SlotConfig& c) {
        setWindow(c.get("ms", characterMap(0.5, 15.0, Curve::Geometric, character)), fs);
    }
    void reset() {
        for (auto& window : held)
            window.reset();
    }
    int latency() const { return 0; }

    void process(Block& b) {
        for (int i = 0; i < b.frames; ++i) {
            for (int ch = 0; ch < 2; ++ch)
                b.heldDb[ch][i] = held[ch].push(b.linkedDb[ch][i], windowSamples);
            b.windowMs[i] = windowMs;
        }
    }

protected:
    void setWindow(double ms, double fs) {
        windowSamples = std::clamp<int64_t>(static_cast<int64_t>(ms * 1e-3 * fs), 1, maxWindowSamples(fs));
        windowMs = static_cast<double>(windowSamples) * 1000.0 / fs;
    }
};

// AL-1 'Timing'-like: hold = fraction * (period of a fixed note) * amount.
struct NoteWindow : FixedWindow {
    static constexpr const char* kName = "note";
    static constexpr const char* kDoc = "Quarter-period of a note (AL-1 Timing style).";

    void prepare(double fs, int, double character, const SlotConfig& c) {
        for (auto& window : held)
            window.prepare(maxWindowSamples(fs) + 2);
        configure(fs, character, c);
        reset();
    }
    void configure(double fs, double character, const SlotConfig& c) {
        const double amount = c.get("amount", characterMap(0.06, 1.0, Curve::Linear, character));
        setWindow(1000.0 * c.get("fraction", 0.25) / c.get("note_hz", 30.87) * amount, fs);
    }
};

// Tracks the half-period of the dominant low end and holds for a little longer than that.
struct LowFrequencyTrackedWindow {
    static constexpr const char* kName = "lf_tracked";
    static constexpr const char* kDoc =
        "Wavelength-aware: hold >= mult * half-period of the dominant LF content, clamped [floor, max].";

    // settings
    double sampleRate = 48000;
    double periodMultiple = 1.15, floorMs = 5, maxMs = 20, minMs = 0.5;
    double presence = 0.05;  // share of the power that must be low end for the tracker to be used
    double amount = 0.5;     // how far from minMs to the tracked window
    bool startAtFirstSign = true;
    double powerCoef = 0, glideCoef = 0;
    // state
    Butterworth4LowPass lowPass;
    SlidingMax held[2];
    double lowPower = 1e-12, totalPower = 1e-12;
    double lastSign = 0, halfPeriodMs = 10, windowMs = 0;
    int64_t samplesSinceCrossing = 0;
    bool first = true;
    // Optional second path (issue #21, x42-dpl style): one-pole low-pass of each channel, linked peak over
    // the chain threshold, held lowPathSamples; the hold is the larger of both paths.
    bool lowPath = false;
    double lowPathCoef = 0, lowPathState[2]{};
    int64_t lowPathSamples = 1;
    SlidingMax lowPathHeld;

    void prepare(double fs, int, double character, const SlotConfig& c) {
        for (auto& window : held)
            window.prepare(maxWindowSamples(fs) + 2);
        lowPathHeld.prepare(maxWindowSamples(fs) + 2);
        configure(fs, character, c);
        reset();
    }
    void configure(double fs, double character, const SlotConfig& c) {
        sampleRate = fs;
        periodMultiple = c.get("mult", 1.15);
        floorMs = c.get("floor_ms", 5.0);
        maxMs = std::min(c.get("max_ms", 20.0), kMaxWindowMs);
        minMs = std::min(c.get("min_ms", 0.5), kMaxWindowMs);
        presence = c.get("presence", 0.05);
        startAtFirstSign = c.flag("sign_start", true);  // issue #2
        amount = c.get("amount", characterMap(0.25, 0.5, 1.0, Curve::Linear, character));
        lowPass.design(c.get("lp_hz", 150.0), fs);
        powerCoef = std::exp(-1.0 / (0.050 * fs));
        glideCoef = msCoef(c.get("glide_ms", 30.0), fs);

        lowPath = c.flag("lf_path", false);
        lowPathCoef = 1.0 - std::exp(-2.0 * kPi * c.get("lf_path_hz", 500.0) / fs);
        const double lowPathMs = std::min(c.get("lf_path_ms", 16.0), kMaxWindowMs);
        lowPathSamples = std::max<int64_t>(1, static_cast<int64_t>(lowPathMs * 1e-3 * fs));
    }
    void reset() {
        lowPass.reset();
        for (auto& window : held)
            window.reset();
        lowPathHeld.reset();
        lowPathState[0] = lowPathState[1] = 0;
        lowPower = totalPower = 1e-12;
        lastSign = 0;
        halfPeriodMs = 10;
        samplesSinceCrossing = 0;
        first = true;
        windowMs = 0;
    }
    int latency() const { return 0; }

    void process(Block& b) {
        for (int i = 0; i < b.frames; ++i) {
            const double mono = 0.5 * (b.audio[0][i] + b.audio[1][i]);
            const double low = lowPass.process(mono);
            lowPower = powerCoef * lowPower + (1 - powerCoef) * low * low;
            totalPower = powerCoef * totalPower + (1 - powerCoef) * mono * mono;
            trackHalfPeriod(low);

            const double goal = goalMs();
            windowMs = first ? goal : (1 - glideCoef) * goal + glideCoef * windowMs;
            first = false;
            b.windowMs[i] = windowMs;
            const int64_t samples = std::max<int64_t>(1, static_cast<int64_t>(windowMs * 1e-3 * sampleRate));
            for (int ch = 0; ch < 2; ++ch)
                b.heldDb[ch][i] = held[ch].push(b.linkedDb[ch][i], samples);
            if (lowPath)
                holdLowPath(b, i);
        }
    }

private:
    // Measures the time between zero crossings of the low-passed signal. With startAtFirstSign the first
    // half-period starts at the first non-zero sample, so leading silence does not count.
    void trackHalfPeriod(double low) {
        ++samplesSinceCrossing;
        const double sign = low > 0 ? 1.0 : (low < 0 ? -1.0 : lastSign);
        if (sign != lastSign && lastSign != 0.0) {
            const double measuredMs = static_cast<double>(samplesSinceCrossing) * 1000.0 / sampleRate;
            if (measuredMs > 2.5 && measuredMs < 40.0)
                halfPeriodMs = 0.7 * halfPeriodMs + 0.3 * measuredMs;
            samplesSinceCrossing = 0;
        } else if (startAtFirstSign && lastSign == 0.0 && sign != 0.0) {
            samplesSinceCrossing = 0;
        }
        lastSign = sign;
    }

    double goalMs() const {
        const bool hasLowEnd = lowPower > presence * totalPower;
        const double trackedMs = std::clamp(hasLowEnd ? periodMultiple * halfPeriodMs : floorMs, floorMs, maxMs);
        return minMs + (trackedMs - minMs) * amount;
    }

    void holdLowPath(Block& b, int i) {
        double peak = 0;
        for (int ch = 0; ch < 2; ++ch) {
            lowPathState[ch] = lowPathCoef * b.audio[ch][i] + (1.0 - lowPathCoef) * lowPathState[ch];
            peak = std::max(peak, std::abs(lowPathState[ch]));
        }
        const double heldDb = lowPathHeld.push(dbAbove(peak, b.thresholdDb), lowPathSamples);
        for (int ch = 0; ch < 2; ++ch)
            b.heldDb[ch][i] = std::max(b.heldDb[ch][i], heldDb);
    }
};

}  // namespace osl
