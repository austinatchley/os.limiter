// Detectors: audio -> overDb, how far each channel is over the threshold.
#pragma once
#include "../Upsampler.h"
#include "Stage.h"

namespace osl {

struct PeakDetector : StatelessStage {
    static constexpr const char* kName = "peak";
    static constexpr const char* kDoc = "Sample-peak |x| per channel. Zero latency.";

    void process(Block& b) {
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < b.frames; ++i)
                b.overDb[ch][i] = dbAbove(std::abs(b.audio[ch][i]), b.thresholdDb);
    }
};

// 4x (os) true peak: the largest interpolated phase of this and the previous sample, and |x|.
// align=1 delays the whole chain by the interpolator's lookahead (10 samples), so detector and audio stay
// aligned; align=0 leaves the audio undelayed and the detector filter_latency (>= 10) samples late.
struct TruePeakDetector {
    static constexpr const char* kName = "true_peak";
    static constexpr const char* kDoc =
        "4x polyphase true-peak in the stage-1 detector. align=True delays the audio by the interpolator latency "
        "(honest lookahead); align=False keeps zero latency but the detector is that many samples late.";

    PolyUpsampler upsampler;
    bool align = true;
    double previousPeak[2]{};
    int64_t samplesSeen = 0;
    // align=0 only: delays the detector further, to filter_latency
    IndexedVector<double> extraDelay[2];
    int delayLength = 1, delayPos = 0;

    void prepare(double, int, double, const SlotConfig& c) {
        constexpr int kLookahead = PolyUpsampler::kLookahead;
        upsampler.prepare(static_cast<int>(c.get("os", 4)));
        align = c.flag("align", true);
        delayLength = std::max(0, static_cast<int>(c.get("filter_latency", kLookahead)) - kLookahead) + 1;
        for (auto& ring : extraDelay)
            ring.assign(delayLength, 0.0);
        reset();
    }
    void configure(double, double, const SlotConfig&) {}
    void reset() {
        upsampler.reset();
        previousPeak[0] = previousPeak[1] = 0;
        samplesSeen = 0;
        delayPos = 0;
        for (auto& ring : extraDelay)
            std::fill(ring.begin(), ring.end(), 0.0);
    }
    int latency() const { return align ? PolyUpsampler::kLookahead : 0; }

    void process(Block& b) {
        for (int i = 0; i < b.frames; ++i, ++samplesSeen) {
            upsampler.push(b.audio[0][i], b.audio[1][i]);
            const bool started = samplesSeen >= PolyUpsampler::kLookahead;
            delayPos = (delayPos + 1) % delayLength;
            for (int ch = 0; ch < 2; ++ch) {
                const double delayedInput = started ? upsampler.delayed(ch) : 0.0;
                const double over = started ? overAt(ch, delayedInput, b.thresholdDb) : 0.0;
                if (align) {
                    b.overDb[ch][i] = over;
                    b.audio[ch][i] = delayedInput;
                } else {
                    extraDelay[ch][delayPos] = over;
                    b.overDb[ch][i] = extraDelay[ch][(delayPos + 1) % delayLength];
                }
            }
        }
    }

private:
    double overAt(int ch, double input, double thresholdDb) {
        double peak = 0;
        for (int p = 0; p < upsampler.factor; ++p)
            peak = std::max(peak, std::abs(upsampler.phase(ch, p)));
        const double level = std::max({peak, previousPeak[ch], std::abs(input)});
        previousPeak[ch] = peak;
        return dbAbove(level, thresholdDb);
    }
};

struct SlopePredictDetector {
    static constexpr const char* kName = "slope_predict";
    static constexpr const char* kDoc =
        "Zero-lookahead anticipation: extrapolate the dB slope of a fast peak envelope horizon_ms ahead, capped at "
        "cap_db.";

    double decayCoef = 0, slopeCoef = 0, horizonSamples = 0, capDb = 1;
    double envelope[2]{}, previousDb[2]{}, slope[2]{};  // slope: dB per sample, smoothed
    bool first = true;

    void prepare(double fs, int, double character, const SlotConfig& c) {
        configure(fs, character, c);
        reset();
    }
    void configure(double fs, double, const SlotConfig& c) {
        decayCoef = msCoef(c.get("decay_ms", 2.0), fs);
        slopeCoef = msCoef(c.get("slope_ms", 0.05), fs);
        horizonSamples = c.get("horizon_ms", 0.1) * 1e-3 * fs;
        capDb = c.get("cap_db", 1.0);
    }
    void reset() {
        for (int ch = 0; ch < 2; ++ch)
            envelope[ch] = previousDb[ch] = slope[ch] = 0;
        first = true;
    }
    int latency() const { return 0; }

    void process(Block& b) {
        for (int i = 0; i < b.frames; ++i) {
            for (int ch = 0; ch < 2; ++ch) {
                envelope[ch] = decayingPeak(envelope[ch], std::abs(b.audio[ch][i]), decayCoef);
                const double levelDb = gainToDb(std::max(envelope[ch], 1e-9));
                if (first)
                    previousDb[ch] = levelDb;
                const double rise = std::max(0.0, levelDb - previousDb[ch]);
                previousDb[ch] = levelDb;
                slope[ch] = (1 - slopeCoef) * rise + slopeCoef * slope[ch];
                const double predictedDb = levelDb + std::min(capDb, horizonSamples * slope[ch]);
                b.overDb[ch][i] = std::max(0.0, predictedDb - b.thresholdDb);
            }
            first = false;
        }
    }
};

// On normal material the threshold sits raise_db higher, so the short TP stage takes the last dB. When
// content below lp_hz dominates (its share of the power goes from lo to hi) it returns to the chain
// threshold, because the TP stage would distort a sustained sub. Below Character 50 the threshold rises
// further: peaks are shaved instead of turning the mix down.
struct BassAwareDetector {
    static constexpr const char* kName = "bass_aware";
    static constexpr const char* kDoc =
        "Sample peak with a bass-dependent threshold: raise_db higher on normal material, back to the chain "
        "threshold when content below lp_hz dominates.";

    Butterworth4LowPass lowPass;
    double raiseDb = 1.3, shareLo = 0.7, shareHi = 0.9;
    double averageCoef = 0, glideCoef = 0;
    double lowPower = 0, totalPower = 0;
    double bassAmount = 0;  // 0 = normal material, 1 = bass dominates

    void prepare(double fs, int, double character, const SlotConfig& c) {
        configure(fs, character, c);
        reset();
    }
    void configure(double fs, double character, const SlotConfig& c) {
        raiseDb = c.get("raise_db", characterMap(2.5, 1.3, 1.3, Curve::Linear, character));
        shareLo = c.get("lo", 0.7);
        shareHi = c.get("hi", 0.9);
        lowPass.design(c.get("lp_hz", 150.0), fs);
        averageCoef = msCoef(c.get("avg_ms", 50.0), fs);
        glideCoef = msCoef(c.get("glide_ms", 20.0), fs);
    }
    void reset() {
        lowPass.reset();
        lowPower = totalPower = bassAmount = 0;
    }
    int latency() const { return 0; }

    void process(Block& b) {
        for (int i = 0; i < b.frames; ++i) {
            const double mono = 0.5 * (b.audio[0][i] + b.audio[1][i]);
            const double low = lowPass.process(mono);
            lowPower = (1 - averageCoef) * low * low + averageCoef * lowPower;
            totalPower = (1 - averageCoef) * mono * mono + averageCoef * totalPower;
            const double share = lowPower / (totalPower + 1e-12);
            const double target = std::clamp((share - shareLo) / std::max(shareHi - shareLo, 1e-6), 0.0, 1.0);
            bassAmount = (1 - glideCoef) * target + glideCoef * bassAmount;

            const double thresholdDb = b.thresholdDb + raiseDb * (1 - bassAmount);
            for (int ch = 0; ch < 2; ++ch)
                b.overDb[ch][i] = dbAbove(std::abs(b.audio[ch][i]), thresholdDb);
        }
    }
};

}  // namespace osl
