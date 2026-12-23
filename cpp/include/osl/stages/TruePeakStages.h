// True-peak (TP) stages: hold the ceiling on the stage-1 output, sample by sample.
#pragma once
#include "../TpFir.h"
#include "../Upsampler.h"
#include "Stage.h"

namespace osl {

struct NoTruePeakStage : StatelessStage {
    static constexpr const char* kName = "none";
    static constexpr const char* kDoc = "No true-peak stage.";

    double process(double&, double&, double) { return 0.0; }
};

// Aliases and misses inter-sample peaks: comparison baseline only.
struct HardClipStage : StatelessStage {
    static constexpr const char* kName = "hard_clip";
    static constexpr const char* kDoc = "Sample-rate hard clip at the ceiling (baseline).";

    double process(double& left, double& right, double ceilingDb) {
        const double ceiling = dbToGain(ceilingDb);
        const double peak = std::max({std::abs(left), std::abs(right), 1e-12});
        left = std::clamp(left, -ceiling, ceiling);
        right = std::clamp(right, -ceiling, ceiling);
        return std::max(0.0, gainToDb(peak / ceiling));
    }
};

// Causal polyphase TP detector -> sliding minimum of the required gain -> Hann FIR of the same length. The
// audio is delayed to match, so the smoothed gain is fully down when a peak arrives.
struct LookaheadHannStage {
    static constexpr const char* kName = "lookahead_hann";
    static constexpr const char* kDoc =
        "Strict: causal oversampled TP detector -> sliding min over La -> Hann FIR. The detector FIR is designed for "
        "the session rate (#42); fir=0: the 48 kHz design at every rate. Latency = La-1 + the FIR's delay (12 at 48 "
        "kHz).";

    // settings
    double guardDb = 0.05;    // always kept below the ceiling
    double hfGuardDb = 2.5;   // more of it as content above the detector's flat range grows (#1)
    bool interpolate = true;  // refine the oversampled points with a parabola (#44)
    double hfCoef = 0;
    int lookahead = 24;
    const tpfir::Design* detector = &tpfir::kShipped;
    int tapsPerPhase = tpfir::kTaps / tpfir::kOS;
    // detector state
    IndexedVector<double> history[2];  // ring per channel, newest at historyPos
    int historyPos = 0;
    // |oversampled signal| per channel: the last two points of the previous sample, then this sample's
    double magnitude[2][tpfir::kMaxOS + 2]{};
    double previousPeak = 0;
    IndexedVector<double> inputDelay[2];  // the input, delayed by the detector FIR
    int inputDelayPos = 0;
    // HF guard state
    Biquad hfFilter[2][2];
    double hfPower = 0, totalPower = 0;
    // gain state
    SlidingMin lowestGain;
    IndexedVector<double> hann, gainHistory;
    int gainPos = 0;
    DelayLine audio;

    void prepare(double fs, int, double character, const SlotConfig& c) {
        configure(fs, character, c);
        // fir=1: the design for the session rate (#42; 4x at 44.1 and 48 kHz, 2x from 88.2 kHz up; see
        // tools/tpfir.py), or the 48 kHz one at other rates. fir=0: the 48 kHz design at every rate.
        detector = &tpfir::designFor(std::lround(fs), c.get("fir", 1.0) > 0.5);
        tapsPerPhase = detector->taps / detector->os;
        lookahead = std::max(2, static_cast<int>(std::lround(c.get("la_ms", 0.5) * 1e-3 * fs)));
        prepareHfGuard(fs, c);
        prepareHann();
        for (int ch = 0; ch < 2; ++ch) {
            history[ch].assign(tapsPerPhase, 0.0);
            inputDelay[ch].assign(detector->delay + 1, 0.0);
        }
        gainHistory.assign(lookahead, 1.0);
        lowestGain.prepare(lookahead);
        audio.prepare(latency());
        reset();
    }
    // Only what leaves the latency alone.
    void configure(double, double, const SlotConfig& c) {
        guardDb = c.get("guard_db", 0.05);
        hfGuardDb = c.get("hf_guard_db", 2.5);
        interpolate = c.get("interp", 1.0) > 0.5;
    }
    void reset() {
        for (int ch = 0; ch < 2; ++ch) {
            std::fill(history[ch].begin(), history[ch].end(), 0.0);
            std::fill(inputDelay[ch].begin(), inputDelay[ch].end(), 0.0);
            std::fill(std::begin(magnitude[ch]), std::end(magnitude[ch]), 0.0);
            for (auto& section : hfFilter[ch])
                section.reset();
        }
        std::fill(gainHistory.begin(), gainHistory.end(), 1.0);
        historyPos = gainPos = inputDelayPos = 0;
        previousPeak = hfPower = totalPower = 0;
        lowestGain.reset();
        audio.reset();
    }
    int latency() const { return detector->delay + lookahead - 1; }

    double process(double& left, double& right, double ceilingDb) {
        const double hfShare = updateHfShare(left, right);
        const double newPeak = detectPeak(left, right);
        const double peak = std::max({newPeak, previousPeak, delayedInputPeak(left, right)});
        previousPeak = newPeak;

        const double target = dbToGain(ceilingDb - guardDb) * dbToGain(-hfGuardDb * hfShare);
        const double gain = smoothedGain(std::min(1.0, target / std::max(peak, 1e-12)));
        audio.process(left, right);
        left *= gain;
        right *= gain;
        return -gainToDb(gain);
    }

    // Largest value, within half a step either side of the middle point, of the parabola through three
    // consecutive points: the 4x grid reads between-point peaks low by up to 0.17 dB at fs/4 (#44).
    // Never below `mid` and continuous in its inputs (no local-maximum test).
    static double parabolaPeak(double before, double mid, double after) {
        const double slope = 0.5 * (after - before);
        const double curvature = before - 2.0 * mid + after;
        double peak = mid;
        peak = std::max(peak, mid - 0.5 * slope + 0.125 * curvature);
        peak = std::max(peak, mid + 0.5 * slope + 0.125 * curvature);
        if (curvature < 0.0 && std::abs(slope) <= -0.5 * curvature)
            peak = std::max(peak, mid - 0.5 * slope * slope / curvature);
        return peak;
    }

private:
    // hf_hz 0 = automatic: 19 kHz from 48 kHz up and with a FIR designed for the session rate (flat to
    // 20 kHz); 17 kHz where the 48 kHz design runs below 48 kHz (at 44.1 kHz it is flat only to ~18.4 kHz, #37).
    void prepareHfGuard(double fs, const SlotConfig& c) {
        hfCoef = msCoef(c.get("hf_ms", 2.0), fs);
        const double setHz = c.get("hf_hz", 0.0);
        const bool flatTo20k = detector->rate == std::lround(fs) || fs >= 48000;
        const double cornerHz = setHz > 0 ? setHz : (flatTo20k ? 19000.0 : 17000.0);
        for (auto& sections : hfFilter) {  // 4th-order Butterworth
            sections[0] = Biquad::highpass(cornerHz, fs, 0.5411961001461969);
            sections[1] = Biquad::highpass(cornerHz, fs, 1.3065629648763766);
        }
    }

    void prepareHann() {
        hann.resize(lookahead);
        double sum = 0;
        for (int i = 0; i < lookahead; ++i) {
            hann[i] = 0.5 - 0.5 * std::cos(2 * kPi * (i + 1) / (lookahead + 1));
            sum += hann[i];
        }
        for (auto& weight : hann)
            weight /= sum;
    }

    // The part of the signal (RMS, 0..1) above the HF guard's corner.
    double updateHfShare(double left, double right) {
        const double input[2] = {left, right};
        double hf = 0, total = 0;
        for (int ch = 0; ch < 2; ++ch) {
            total += input[ch] * input[ch];
            const double high = hfFilter[ch][1].process(hfFilter[ch][0].process(input[ch]));
            hf += high * high;
        }
        hfPower = hfCoef * hfPower + (1 - hfCoef) * hf;
        totalPower = hfCoef * totalPower + (1 - hfCoef) * total;
        return std::min(1.0, std::sqrt(hfPower / (totalPower + 1e-20)));
    }

    // True peak of the newest sample, over both channels.
    double detectPeak(double left, double right) {
        const int factor = detector->os;
        historyPos = (historyPos + tapsPerPhase - 1) % tapsPerPhase;
        history[0][historyPos] = left;
        history[1][historyPos] = right;

        double peak = 0;
        for (int phase = 0; phase < factor; ++phase) {
            double sumLeft = 0, sumRight = 0;
            for (int j = 0; j < tapsPerPhase; ++j) {
                const double tap = detector->h[phase + factor * j];
                const int pos = (historyPos + j) % tapsPerPhase;
                sumLeft += tap * history[0][pos];
                sumRight += tap * history[1][pos];
            }
            magnitude[0][phase + 2] = std::abs(sumLeft);
            magnitude[1][phase + 2] = std::abs(sumRight);
            peak = std::max({peak, std::abs(sumLeft), std::abs(sumRight)});
        }
        if (interpolate) {
            for (auto& points : magnitude) {
                for (int m = 1; m <= factor; ++m)
                    peak = std::max(peak, parabolaPeak(points[m - 1], points[m], points[m + 1]));
                points[0] = points[factor];
                points[1] = points[factor + 1];
            }
        }
        return peak;
    }

    // |input| at the sample the detector is reading now.
    double delayedInputPeak(double left, double right) {
        inputDelay[0][inputDelayPos] = left;
        inputDelay[1][inputDelayPos] = right;
        inputDelayPos = (inputDelayPos + 1) % (detector->delay + 1);
        return std::max(std::abs(inputDelay[0][inputDelayPos]), std::abs(inputDelay[1][inputDelayPos]));
    }

    double smoothedGain(double requiredGain) {
        gainPos = (gainPos + lookahead - 1) % lookahead;
        gainHistory[gainPos] = lowestGain.push(requiredGain, lookahead);
        double gain = 0;
        for (int k = 0; k < lookahead; ++k)
            gain += hann[k] * gainHistory[(gainPos + k) % lookahead];
        return gain;
    }
};

// Filtering the clipped signal back to 1x rebuilds overshoot (issue #25), so lookahead_hann follows and holds
// the ceiling. Up and down filters are scipy's resample_poly defaults, kLookahead samples of delay each.
struct SoftClipStage {
    static constexpr const char* kName = "softclip_os";
    static constexpr const char* kDoc =
        "Oversampled C2 tanh soft-knee clip in the audio path, then lookahead_hann to hold the ceiling.";
    static constexpr int kResamplerLatency = 2 * PolyUpsampler::kLookahead;

    double kneeDb = 0.3, guardDb = 0.05;
    PolyUpsampler upsampler;
    std::vector<double> downFir;
    IndexedVector<double> clipped[2];  // oversampled ring per channel, newest at clippedPos
    int clippedPos = 0, clippedLength = 1;
    IndexedVector<double> clipReductionDb;  // delayed to output time
    int reductionPos = 0, reductionLength = 1;
    LookaheadHannStage limiter;

    void prepare(double fs, int maxFrames, double character, const SlotConfig& c) {
        limiter.prepare(fs, maxFrames, character, c);
        upsampler.prepare(static_cast<int>(c.get("os", 4)));
        downFir = resamplePolyFir(1, upsampler.factor);
        clippedLength = static_cast<int>(downFir.size()) + upsampler.factor - 1;
        for (auto& ring : clipped)
            ring.assign(clippedLength, 0.0);
        reductionLength = PolyUpsampler::kLookahead + limiter.latency() + 1;
        clipReductionDb.assign(reductionLength, 0.0);
        configure(fs, character, c);
        reset();
    }
    void configure(double fs, double character, const SlotConfig& c) {
        kneeDb = c.get("knee_db", 0.3);
        guardDb = c.get("guard_db", 0.05);
        limiter.configure(fs, character, c);
    }
    void reset() {
        upsampler.reset();
        limiter.reset();
        clippedPos = reductionPos = 0;
        for (auto& ring : clipped)
            std::fill(ring.begin(), ring.end(), 0.0);
        std::fill(clipReductionDb.begin(), clipReductionDb.end(), 0.0);
    }
    int latency() const { return kResamplerLatency + limiter.latency(); }

    // The readout is what the clip took off the oversampled peak, plus the second stage. (Comparing |in| with
    // |out| sample by sample reads high wherever the filters move a zero crossing.)
    double process(double& left, double& right, double ceilingDb) {
        upsampler.push(left, right);
        const double clipDb = clipOversampled(ceilingDb);
        left = downsample(0);
        right = downsample(1);
        const double limiterDb = limiter.process(left, right, ceilingDb);

        clipReductionDb[reductionPos] = clipDb;
        reductionPos = (reductionPos + 1) % reductionLength;
        return clipReductionDb[reductionPos] + limiterDb;
    }

private:
    // Clips the newest `factor` points of both channels. Returns the reduction of their peak in dB.
    double clipOversampled(double ceilingDb) {
        const double knee = dbToGain(ceilingDb - kneeDb);
        const double top = dbToGain(ceilingDb - guardDb);
        double peakIn = 1e-12, peakOut = 1e-12;
        for (int phase = 0; phase < upsampler.factor; ++phase) {  // oldest first: the newest lands at clippedPos
            clippedPos = (clippedPos + clippedLength - 1) % clippedLength;
            for (int ch = 0; ch < 2; ++ch) {
                const double value = upsampler.phase(ch, phase);
                const double level = std::abs(value);
                const double shaped =
                    level > knee ? knee + (top - knee) * std::tanh((level - knee) / (top - knee)) : level;
                peakIn = std::max(peakIn, level);
                peakOut = std::max(peakOut, shaped);
                clipped[ch][clippedPos] = value > 0 ? shaped : (value < 0 ? -shaped : 0.0);
            }
        }
        return peakIn > peakOut ? gainToDb(peakIn / peakOut) : 0.0;
    }

    // The filter is centred on phase 0 of an earlier sample: factor - 1 points before the newest.
    double downsample(int ch) const {
        const int first = clippedPos + upsampler.factor - 1;
        double sum = 0;
        for (int m = 0; m < static_cast<int>(downFir.size()); ++m)
            sum += downFir[static_cast<size_t>(m)] * clipped[ch][(first + m) % clippedLength];
        return sum;
    }
};

}  // namespace osl
