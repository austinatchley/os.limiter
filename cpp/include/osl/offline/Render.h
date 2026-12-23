// Whole-file rendering through the engine, with traces lined up with the input.
#pragma once
#include <chrono>

#include "../Limiter.h"
#include "Analysis.h"

namespace osl {

// Runs the limiter over equally long channels, in place. afterBlock(start, count) sees each block's traces.
template <class AfterBlock>
void processInBlocks(Limiter& limiter, std::vector<float>& left, std::vector<float>& right, int blockSize,
                     AfterBlock afterBlock) {
    const size_t step = static_cast<size_t>(blockSize);
    for (size_t start = 0; start < left.size(); start += step) {
        const int count = static_cast<int>(std::min(step, left.size() - start));
        limiter.process(&left[start], &right[start], count);
        afterBlock(start, count);
    }
}

inline void processInBlocks(Limiter& limiter, std::vector<float>& left, std::vector<float>& right, int blockSize) {
    processInBlocks(limiter, left, right, blockSize, [](size_t, int) {});
}

// `extra` frames of silence follow the signal.
inline std::vector<float> toFloat(const Signal& signal, int extra = 0) {
    std::vector<float> out(static_cast<size_t>(signal.size() + extra), 0.0f);
    std::transform(signal.begin(), signal.end(), out.begin(), [](double x) { return static_cast<float>(x); });
    return out;
}

struct Render {
    Stereo input;  // after the input gain, in float precision: what the engine saw
    Stereo output;
    Traces traces;
    double maxReductionDb = 0, maxTpReductionDb = 0;
};

// Output, gained input and gain-reduction traces, all lined up with `audio`: the latency is flushed with
// silence and trimmed.
inline Render render(const Config& config, const Stereo& audio, double fs, int blockSize = 4096) {
    Limiter limiter;
    limiter.prepare(fs, blockSize, config);
    const int latency = limiter.latency();
    std::vector<float> left = toFloat(audio.left, latency), right = toFloat(audio.right, latency);

    Signal reductionLeft, reductionRight, tpReduction;
    const int64_t total = audio.frames() + latency;
    for (Signal* trace : {&reductionLeft, &reductionRight, &tpReduction})
        trace->resize(total);
    const auto startTime = std::chrono::steady_clock::now();
    processInBlocks(limiter, left, right, blockSize, [&](size_t start, int count) {
        std::copy_n(limiter.grTrace(0), count, reductionLeft.data() + start);
        std::copy_n(limiter.grTrace(1), count, reductionRight.data() + start);
        std::copy_n(limiter.tpGrTrace(), count, tpReduction.data() + start);
    });
    const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - startTime;

    // Everything is trimmed by its own delay behind the input.
    const auto trimmed = [&](const auto& samples, int delay) {
        const auto begin = samples.begin() + delay;
        Signal out;
        out.items.assign(begin, begin + audio.frames());
        return out;
    };
    Render result;
    result.input = audio;
    for (int ch = 0; ch < 2; ++ch)
        for (double& sample : result.input.channel(ch))
            sample = static_cast<double>(static_cast<float>(sample)) * dbToGain(config.inputGainDb);
    result.output.left = trimmed(left, latency);
    result.output.right = trimmed(right, latency);
    result.traces.reductionDb.left = trimmed(reductionLeft, limiter.detectorLatency());
    result.traces.reductionDb.right = trimmed(reductionRight, limiter.detectorLatency());
    result.traces.tpReductionDb = trimmed(tpReduction, latency);
    result.traces.latency = latency;
    result.traces.cpuSeconds = elapsed.count();
    result.maxReductionDb = limiter.maxGr();
    result.maxTpReductionDb = limiter.maxTpGr();
    return result;
}

}  // namespace osl
