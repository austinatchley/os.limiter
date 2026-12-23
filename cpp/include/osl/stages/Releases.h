// Releases: heldDb -> envelopeDb. Attack is instant; these decide how the gain recovers.
#pragma once
#include "Stage.h"

namespace osl {

struct OnePoleRelease {
    static constexpr const char* kName = "one_pole";
    static constexpr const char* kDoc = "Single exponential release (instant attack).";

    double releaseCoef = 0, envelope[2]{};

    void prepare(double fs, int, double character, const SlotConfig& c) {
        configure(fs, character, c);
        reset();
    }
    void configure(double fs, double character, const SlotConfig& c) {
        const double ms = characterMap(20, 11 * std::sqrt(10.0), 45, Curve::Geometric, character);
        releaseCoef = msCoef(c.get("release_ms", ms), fs);
    }
    void reset() { envelope[0] = envelope[1] = 0; }
    int latency() const { return 0; }

    void process(Block& b) {
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < b.frames; ++i) {
                envelope[ch] = decayingPeak(envelope[ch], b.heldDb[ch][i], releaseCoef);
                b.envelopeDb[ch][i] = envelope[ch];
            }
    }
};

struct DualRelease {
    static constexpr const char* kName = "dual";
    static constexpr const char* kDoc =
        "max(fast, slow) envelopes: transients recover fast, dense limiting sets a slow floor.";

    double fastCoef = 0, slowAttackCoef = 0, slowReleaseCoef = 0;
    double fast[2]{}, slow[2]{};

    void prepare(double fs, int, double character, const SlotConfig& c) {
        configure(fs, character, c);
        reset();
    }
    void configure(double fs, double character, const SlotConfig& c) {
        const double fastMs = characterMap(15, 15 * std::sqrt(80.0 / 15), 45, Curve::Geometric, character);
        const double slowMs = characterMap(250, 250 * std::sqrt(3.6), 550, Curve::Geometric, character);
        fastCoef = msCoef(c.get("fast_ms", fastMs), fs);
        slowAttackCoef = msCoef(c.get("sustain_att_ms", 60.0), fs);
        slowReleaseCoef = msCoef(c.get("slow_ms", slowMs), fs);
    }
    void reset() { fast[0] = fast[1] = slow[0] = slow[1] = 0; }
    int latency() const { return 0; }

    void process(Block& b) {
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < b.frames; ++i) {
                const double held = b.heldDb[ch][i];
                fast[ch] = decayingPeak(fast[ch], held, fastCoef);
                slow[ch] = glide(slow[ch], held, held > slow[ch] ? slowAttackCoef : slowReleaseCoef);
                b.envelopeDb[ch][i] = std::max(fast[ch], slow[ch]);
            }
    }
};

struct CrestRelease {
    static constexpr const char* kName = "crest";
    static constexpr const char* kDoc = "Release time follows the crest factor of the program.";

    double sampleRate = 48000, averageCoef = 0;
    double fastMs = 30, slowMs = 300;  // release at high and at low crest
    double crestLoDb = 6, crestHiDb = 14;
    double peak = 0, power = 0, envelope[2]{};

    void prepare(double fs, int, double character, const SlotConfig& c) {
        configure(fs, character, c);
        reset();
    }
    void configure(double fs, double character, const SlotConfig& c) {
        sampleRate = fs;
        averageCoef = msCoef(c.get("rms_ms", 40.0), fs);
        fastMs = c.get("fast_ms", characterMap(15, 30, 40, Curve::Geometric, character));
        slowMs = c.get("slow_ms", characterMap(150, 150 * std::sqrt(700.0 / 150), 400, Curve::Geometric, character));
        crestLoDb = c.get("crest_lo_db", 6.0);
        crestHiDb = c.get("crest_hi_db", 14.0);
    }
    void reset() { peak = power = envelope[0] = envelope[1] = 0; }
    int latency() const { return 0; }

    void process(Block& b) {
        for (int i = 0; i < b.frames; ++i) {
            const double releaseCoef = nextCoef(std::max(std::abs(b.audio[0][i]), std::abs(b.audio[1][i])));
            for (int ch = 0; ch < 2; ++ch) {
                envelope[ch] = decayingPeak(envelope[ch], b.heldDb[ch][i], releaseCoef);
                b.envelopeDb[ch][i] = envelope[ch];
            }
        }
    }

private:
    double nextCoef(double level) {
        peak = decayingPeak(peak, level, averageCoef);
        power = (1 - averageCoef) * level * level + averageCoef * power;
        const double crestDb = gainToDb(std::max(peak, 1e-9) / std::sqrt(power + 1e-20));
        const double position = std::clamp((crestDb - crestLoDb) / (crestHiDb - crestLoDb), 0.0, 1.0);
        return std::exp(-1.0 / (slowMs * std::pow(fastMs / slowMs, position) * 1e-3 * sampleRate));
    }
};

}  // namespace osl
