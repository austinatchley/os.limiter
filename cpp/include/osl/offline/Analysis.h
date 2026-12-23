// Offline measurements, first ported from the retired Python analysis (osl_analyze --check compares every
// metric with the values stored in fixtures/analysis). Levels are in dB.
#pragma once
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "../Meters.h"
#include "../Upsampler.h"
#include "Fft.h"
#include "Stereo.h"

namespace osl {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

inline double levelDb(double x) {
    return gainToDb(std::max(std::abs(x), 1e-12));
}

// ---- peaks ----

inline double samplePeak(const Stereo& audio) {
    double peak = 0;
    for (int ch = 0; ch < 2; ++ch)
        for (const double sample : audio.channel(ch))
            peak = std::max(peak, std::abs(sample));
    return peak;
}

inline double samplePeakDb(const Stereo& audio) {
    return levelDb(samplePeak(audio));
}

// Peak of resample_poly(x, factor, 1): the interpolator of the true_peak detector. Silence behind the signal
// flushes the last samples, as resample_poly extends the signal with zeros.
inline double truePeakDb(const Stereo& audio, int factor = 4) {
    constexpr int kLookahead = PolyUpsampler::kLookahead;
    PolyUpsampler upsampler;
    upsampler.prepare(factor);
    double peak = 0;
    for (int64_t i = 0; i < audio.frames() + kLookahead; ++i) {
        const bool inside = i < audio.frames();
        upsampler.push(inside ? audio.left[i] : 0.0, inside ? audio.right[i] : 0.0);
        if (i < kLookahead)
            continue;
        for (int ch = 0; ch < 2; ++ch)
            for (int phase = 0; phase < factor; ++phase)
                peak = std::max(peak, std::abs(upsampler.phase(ch, phase)));
    }
    return levelDb(peak);
}

// 16x reference with a much longer filter: firwin(16 * 64 + 1, 1/16, window=('kaiser', 12)) * 16, centred.
inline double truePeakRefDb(const Stereo& audio) {
    constexpr int64_t kFactor = 16, kTaps = 16 * 64 + 1;
    std::vector<double> fir = firwinKaiser(kTaps, 1.0 / kFactor, 12.0);
    for (double& tap : fir)
        tap *= kFactor;

    double peak = 0;
    for (int ch = 0; ch < 2; ++ch) {
        const Signal& input = audio.channel(ch);
        for (int64_t i = 0; i < kFactor * input.size(); ++i) {
            const int64_t newestTap = i + (kTaps - 1) / 2;  // the tap that meets input[0]
            const int64_t first = std::max<int64_t>(0, (newestTap - (kTaps - 1) + kFactor - 1) / kFactor);
            const int64_t last = std::min(input.size() - 1, newestTap / kFactor);
            double sum = 0;
            for (int64_t k = first; k <= last; ++k)
                sum += fir[static_cast<size_t>(newestTap - kFactor * k)] * input[k];
            peak = std::max(peak, std::abs(sum));
        }
    }
    return levelDb(peak);
}

// ---- loudness ----

namespace detail {

// Running sum of the K-weighted power: element i covers the first i samples.
inline Signal cumulativePower(const Signal& samples, double fs) {
    KWeighting filter(fs);
    Signal sum(samples.size() + 1);
    for (int64_t i = 0; i < samples.size(); ++i) {
        const double weighted = filter.process(samples[i]);
        sum[i + 1] = sum[i] + weighted * weighted;
    }
    return sum;
}

// Mean of the powers whose loudness is above both gates; NaN if there are none.
inline double gatedMean(const std::vector<double>& powers, double absoluteGate, double relativeGate) {
    double sum = 0;
    int64_t count = 0;
    for (const double power : powers) {
        const double lufs = powerToLufs(power);
        if (lufs > absoluteGate && lufs > relativeGate) {
            sum += power;
            ++count;
        }
    }
    return count ? sum / static_cast<double>(count) : kNaN;
}

}  // namespace detail

// ITU-R BS.1770-4 integrated loudness: 400 ms blocks every 100 ms, gated at -70 LUFS and 10 LU below the mean.
inline double integratedLufs(const Stereo& audio, double fs) {
    constexpr double kSilence = -std::numeric_limits<double>::infinity();
    const int64_t blockLength = static_cast<int64_t>(0.4 * fs), hop = static_cast<int64_t>(0.1 * fs);
    if (audio.frames() < blockLength)
        return kSilence;
    const Signal power[2] = {detail::cumulativePower(audio.left, fs), detail::cumulativePower(audio.right, fs)};
    std::vector<double> blocks;
    for (int64_t start = 0; start + blockLength <= audio.frames(); start += hop) {
        double sum = 0;
        for (const Signal& channel : power)
            sum += (channel[start + blockLength] - channel[start]) / static_cast<double>(blockLength);
        blocks.push_back(sum);
    }
    const double mean = detail::gatedMean(blocks, -70, kSilence);
    if (std::isnan(mean))
        return kSilence;
    return powerToLufs(detail::gatedMean(blocks, -70, powerToLufs(mean) - 10));
}

// ---- gain modulation ----

struct Spectrum {
    std::vector<double> power;  // density per bin
    double binHz = 0;

    double bandDb(double fromHz, double toHz) const {
        double sum = 0;
        for (size_t k = 0; k < power.size(); ++k) {
            const double hz = static_cast<double>(k) * binHz;
            if (hz >= fromHz && hz < toHz)
                sum += power[k];
        }
        return 10 * std::log10(sum * binHz + 1e-30);
    }
};

// scipy.signal.welch(signal, fs, nperseg=8192): periodic Hann, 50 % overlap, mean removed, one-sided density.
inline Spectrum welch(const std::vector<double>& signal, double fs) {
    const size_t length = std::min<size_t>(8192, signal.size());
    const size_t step = length - length / 2;
    const size_t segments = (signal.size() - length) / step + 1;
    const size_t bins = length / 2 + 1;

    std::vector<double> window(length);
    double windowPower = 0;
    for (size_t i = 0; i < length; ++i) {
        window[i] = 0.5 - 0.5 * std::cos(2 * kPi * static_cast<double>(i) / static_cast<double>(length));
        windowPower += window[i] * window[i];
    }
    const double scale = 1.0 / (fs * windowPower);

    Spectrum spectrum;
    spectrum.power.assign(bins, 0.0);
    spectrum.binHz = fs / static_cast<double>(length);
    std::vector<double> windowed(length);
    for (size_t segment = 0; segment < segments; ++segment) {
        const double* samples = &signal[segment * step];
        double mean = 0;
        for (size_t i = 0; i < length; ++i)
            mean += samples[i];
        mean /= static_cast<double>(length);
        for (size_t i = 0; i < length; ++i)
            windowed[i] = (samples[i] - mean) * window[i];

        const std::vector<Complex> transform = rfft(windowed);
        for (size_t k = 0; k < bins; ++k) {
            const bool hasMirrorBin = k != 0 && !(length % 2 == 0 && k == bins - 1);
            spectrum.power[k] += std::norm(transform[k]) * scale * (hasMirrorBin ? 2 : 1);
        }
    }
    for (double& power : spectrum.power)
        power /= static_cast<double>(segments);
    return spectrum;
}

struct GainModulation {
    double lowDb = -200;   // 20-250 Hz: distorts bass
    double highDb = -200;  // from 1 kHz: roughness
};

// How fast the gain moves: the spectrum of the total gain reduction (dB).
inline GainModulation gainModulation(std::vector<double> reductionDb, double fs) {
    double mean = 0;
    for (const double value : reductionDb)
        mean += value;
    mean /= static_cast<double>(std::max<size_t>(1, reductionDb.size()));
    bool constant = true;
    for (double& value : reductionDb) {
        value -= mean;
        constant = constant && std::abs(value) <= 1e-8;
    }
    if (constant)
        return {};
    const Spectrum spectrum = welch(reductionDb, fs);
    return {spectrum.bandDb(20, 250), spectrum.bandDb(1000, fs / 2)};
}

// ---- transients ----

// Where the energy rises quickly, at least 80 ms apart.
inline std::vector<int64_t> detectOnsets(const Stereo& audio, double fs) {
    constexpr double kMinGapMs = 80;
    const double minGap = kMinGapMs * 1e-3 * fs;
    const double fastCoef = std::exp(-1 / (0.005 * fs)), slowCoef = std::exp(-1 / (0.050 * fs));
    const double loudest = samplePeak(audio);
    std::vector<int64_t> onsets;
    double fast = 0, slow = 0;
    bool wasRising = false;
    for (int64_t i = 0; i < audio.frames(); ++i) {
        const double level = std::max(std::abs(audio.left[i]), std::abs(audio.right[i]));
        fast = (1 - fastCoef) * level + fastCoef * fast;
        slow = (1 - slowCoef) * level + slowCoef * slow;
        const bool rising = fast > 2.0 * slow && fast > 0.05 * loudest;
        const bool farEnough = onsets.empty() || static_cast<double>(i - onsets.back()) > minGap;
        if (rising && !wasRising && farEnough)
            onsets.push_back(i);
        wasRising = rising;
    }
    return onsets;
}

// Peak of the first 10 ms after an onset over the RMS of the body, 30-120 ms after it.
inline double transientToBody(const Stereo& audio, double fs, int64_t onset) {
    const int64_t attackStart = std::max<int64_t>(0, onset - static_cast<int64_t>(0.002 * fs));
    const int64_t attackEnd = std::min(audio.frames(), onset + static_cast<int64_t>(0.010 * fs));
    const int64_t bodyStart = onset + static_cast<int64_t>(0.030 * fs);
    const int64_t bodyEnd = onset + static_cast<int64_t>(0.120 * fs);
    double peak = 0;
    for (int64_t i = attackStart; i < attackEnd; ++i)
        peak = std::max({peak, std::abs(audio.left[i]), std::abs(audio.right[i])});
    double energy = 0;
    for (int64_t i = bodyStart; i < bodyEnd; ++i)
        energy += audio.left[i] * audio.left[i] + audio.right[i] * audio.right[i];
    return peak / (std::sqrt(energy / static_cast<double>(2 * (bodyEnd - bodyStart))) + 1e-12);
}

// How much the limiter changed the transient-to-body ratio, averaged over the onsets (dB; below 0 = softer
// transients). NaN if no onset has its whole body inside the signal.
inline double punch(const Stereo& input, const Stereo& output, double fs, const std::vector<int64_t>& onsets) {
    double sum = 0;
    int count = 0;
    for (const int64_t onset : onsets) {
        if (onset + static_cast<int64_t>(0.120 * fs) >= input.frames())
            continue;
        sum += levelDb(transientToBody(output, fs, onset)) - levelDb(transientToBody(input, fs, onset));
        ++count;
    }
    return count ? sum / count : kNaN;
}

// ---- tones and stereo image ----

// A distortion product to measure: the level at one frequency relative to another.
struct Probe {
    std::string name;
    double hz, referenceHz;
};

// Uses the last 75 % of the signal, once it is steady, with a Blackman window.
inline double probeLevelDb(const Stereo& audio, double fs, const Probe& probe) {
    const int64_t start = audio.frames() / 4, length = audio.frames() - start;
    std::vector<double> windowed;
    for (int64_t i = 0; i < length; ++i) {
        const double angle = 2 * kPi * static_cast<double>(i) / static_cast<double>(length - 1);
        const double window = 0.42 - 0.5 * std::cos(angle) + 0.08 * std::cos(2 * angle);
        windowed.push_back(0.5 * (audio.left[start + i] + audio.right[start + i]) * window);
    }
    const std::vector<Complex> transform = rfft(windowed);

    // The highest of the five bins around the frequency.
    const auto magnitudeAt = [&](double hz) {
        const int64_t nearest = std::llround(hz * static_cast<double>(length) / fs);
        const int64_t last = std::min(static_cast<int64_t>(transform.size()) - 1, nearest + 2);
        double highest = 0;
        for (int64_t k = std::max<int64_t>(0, nearest - 2); k <= last; ++k)
            highest = std::max(highest, std::abs(transform[static_cast<size_t>(k)]));
        return highest;
    };
    return levelDb(magnitudeAt(probe.hz) / magnitudeAt(probe.referenceHz));
}

// Mean difference between the channels' gain reductions (dB) while limiting.
inline double imageWander(const Stereo& reductionDb) {
    double sum = 0;
    int64_t count = 0;
    for (int64_t i = 0; i < reductionDb.frames(); ++i) {
        const double left = reductionDb.left[i], right = reductionDb.right[i];
        if (std::max(left, right) > 0.05) {
            sum += std::abs(left - right);
            ++count;
        }
    }
    return count ? sum / static_cast<double>(count) : 0.0;
}

// ---- everything together ----

// The engine's gain reduction per sample (dB), lined up with the output.
struct Traces {
    Stereo reductionDb;    // stage 1
    Signal tpReductionDb;  // TP stage
    int latency = 0;
    double cpuSeconds = 0;
};

using Metrics = std::map<std::string, double>;

inline void measureReduction(const Traces& traces, double fs, Metrics& metrics) {
    constexpr double kActiveDb = 0.01;
    double highest = 0, tpHighest = 0, activeSum = 0;
    int64_t active = 0, tpActive = 0;
    std::vector<double> total;
    for (int64_t i = 0; i < traces.tpReductionDb.size(); ++i) {
        const double reduction = std::max(traces.reductionDb.left[i], traces.reductionDb.right[i]);
        const double tpReduction = traces.tpReductionDb[i];
        total.push_back(reduction + tpReduction);
        highest = std::max(highest, reduction);
        tpHighest = std::max(tpHighest, tpReduction);
        if (reduction > kActiveDb) {
            activeSum += reduction;
            ++active;
        }
        if (tpReduction > kActiveDb)
            ++tpActive;
    }
    const double samples = static_cast<double>(std::max<size_t>(1, total.size()));
    metrics["gr_max"] = highest;
    metrics["gr_mean_active"] = active ? activeSum / static_cast<double>(active) : 0.0;
    metrics["tp_gr_max"] = tpHighest;
    metrics["tp_active_pct"] = 100.0 * static_cast<double>(tpActive) / samples;
    metrics["image_wander"] = imageWander(traces.reductionDb);
    const GainModulation modulation = gainModulation(std::move(total), fs);
    metrics["gmod_lf"] = modulation.lowDb;
    metrics["gmod_hf"] = modulation.highDb;
}

// Every metric of one render. `input` is what the engine saw, after the input gain. Without `onsets` they
// are detected in the input.
inline Metrics measure(const Stereo& input, const Stereo& output, const Traces& traces, double fs,
                       const std::optional<std::vector<int64_t>>& onsets = {}, const std::vector<Probe>& probes = {}) {
    Metrics metrics;
    metrics["lufs_in"] = integratedLufs(input, fs);
    metrics["lufs_out"] = integratedLufs(output, fs);
    metrics["lufs_delta"] = metrics["lufs_out"] - metrics["lufs_in"];
    metrics["tp_out"] = truePeakDb(output);
    metrics["tp_ref16"] = truePeakRefDb(output);
    metrics["sp_out"] = samplePeakDb(output);
    metrics["punch"] = punch(input, output, fs, onsets ? *onsets : detectOnsets(input, fs));
    metrics["latency"] = traces.latency;
    metrics["rt_factor"] = (static_cast<double>(output.frames()) / fs) / std::max(traces.cpuSeconds, 1e-9);
    measureReduction(traces, fs, metrics);
    for (const Probe& probe : probes)
        metrics[probe.name] = probeLevelDb(output, fs, probe);
    return metrics;
}

}  // namespace osl
