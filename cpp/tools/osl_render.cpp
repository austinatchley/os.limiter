// osl_render: render a file through the C++ engine (parity tests, listening renders, CPU checks).
//   osl_render in.wav out.wav [--block 512] [key=value ...]
// The output is latency-compensated, so it lines up with the input.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <exception>
#include <string>
#include <vector>

#include "osl/Limiter.h"
#include "osl/Wav.h"

namespace {

struct Options {
    std::string inputPath, outputPath;
    int blockSize = 512;
    osl::Config config;
};

struct StereoBuffer {
    std::vector<float> left, right;
    size_t frames() const { return left.size(); }
};

Options parseOptions(const std::vector<std::string>& args) {
    Options options;
    options.inputPath = args.at(0);
    options.outputPath = args.at(1);
    for (size_t i = 2; i < args.size(); ++i) {
        if (args[i] == "--block" && i + 1 < args.size())
            options.blockSize = static_cast<int>(osl::parseNumber("--block", args[++i]));
        else
            options.config.set(args[i]);
    }
    return options;
}

// The first two channels; a mono file feeds both sides.
StereoBuffer toStereo(const osl::Wav& wav) {
    const size_t channels = static_cast<size_t>(wav.ch);
    const size_t frames = wav.d.size() / channels;
    const size_t rightChannel = channels > 1 ? 1 : 0;

    StereoBuffer audio;
    audio.left.resize(frames);
    audio.right.resize(frames);
    for (size_t frame = 0; frame < frames; ++frame) {
        audio.left[frame] = wav.d[frame * channels];
        audio.right[frame] = wav.d[frame * channels + rightChannel];
    }
    return audio;
}

osl::Wav toWav(const StereoBuffer& audio, int sampleRate) {
    osl::Wav wav;
    wav.fs = sampleRate;
    wav.ch = 2;
    wav.d.reserve(2 * audio.frames());
    for (size_t frame = 0; frame < audio.frames(); ++frame) {
        wav.d.push_back(audio.left[frame]);
        wav.d.push_back(audio.right[frame]);
    }
    return wav;
}

void processInBlocks(osl::Limiter& limiter, StereoBuffer& audio, int blockSize) {
    const size_t step = static_cast<size_t>(blockSize);
    for (size_t start = 0; start < audio.frames(); start += step) {
        const size_t count = std::min(step, audio.frames() - start);
        limiter.process(&audio.left[start], &audio.right[start], static_cast<int>(count));
    }
}

// Silence at the end pushes the limiter's delayed tail out.
void appendSilence(StereoBuffer& audio, size_t frames) {
    audio.left.resize(audio.frames() + frames, 0.0f);
    audio.right.resize(audio.left.size(), 0.0f);
}

void dropStart(StereoBuffer& audio, size_t frames) {
    const auto count = static_cast<std::ptrdiff_t>(frames);
    audio.left.erase(audio.left.begin(), audio.left.begin() + count);
    audio.right.erase(audio.right.begin(), audio.right.begin() + count);
}

void renderFile(const Options& options) {
    const osl::Wav input = osl::readAudio(options.inputPath.c_str());
    StereoBuffer audio = toStereo(input);
    const double inputSeconds = static_cast<double>(audio.frames()) / input.fs;

    osl::Limiter limiter;
    limiter.prepare(input.fs, options.blockSize, options.config);
    const size_t latency = static_cast<size_t>(limiter.latency());

    appendSilence(audio, latency);
    const auto startTime = std::chrono::steady_clock::now();
    processInBlocks(limiter, audio, options.blockSize);
    const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - startTime;
    dropStart(audio, latency);

    osl::writeWav(options.outputPath.c_str(), toWav(audio, input.fs));
    std::fprintf(stderr, "latency %d samples, max GR %.2f dB, max TP-GR %.2f dB, realtime x%.0f\n",
                 limiter.latency(), limiter.maxGr(), limiter.maxTpGr(), inputSeconds / elapsed.count());
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: osl_render in.wav out.wav [--block N] [key=value ...]\n");
        return 1;
    }
    try {
        renderFile(parseOptions({argv + 1, argv + argc}));
    } catch (const std::exception& error) {
        std::fprintf(stderr, "error: %s\n", error.what());
        return 2;
    }
    return 0;
}
