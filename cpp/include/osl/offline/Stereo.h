// osl::Stereo - a whole stereo signal in memory, and moving it to and from audio files.
// Everything in osl/offline allocates freely: never use it on the audio thread.
#pragma once
#include "../Dsp.h"
#include "AudioFile.h"

namespace osl {

using Signal = IndexedVector<double>;

struct Stereo {
    Signal left, right;

    Stereo() = default;
    explicit Stereo(int64_t frames) : left(frames), right(frames) {}

    int64_t frames() const { return left.size(); }
    Signal& channel(int ch) { return ch ? right : left; }
    const Signal& channel(int ch) const { return ch ? right : left; }

    void scale(double gain) {
        for (int ch = 0; ch < 2; ++ch)
            for (double& sample : channel(ch))
                sample *= gain;
    }
};

// The first two channels; a mono file feeds both sides.
inline Stereo toStereo(const AudioFile& file) {
    const size_t channels = static_cast<size_t>(file.channels);
    Stereo out(file.frames());
    for (int ch = 0; ch < 2; ++ch) {
        const size_t source = std::min(static_cast<size_t>(ch), channels - 1);
        for (int64_t i = 0; i < out.frames(); ++i)
            out.channel(ch)[i] = static_cast<double>(file.samples[static_cast<size_t>(i) * channels + source]);
    }
    return out;
}

// Interleaves any number of equally long signals.
inline AudioFile toAudioFile(const std::vector<const Signal*>& channels, double fs) {
    AudioFile file;
    file.sampleRate = static_cast<int>(fs);
    file.channels = static_cast<int>(channels.size());
    const int64_t frames = channels.at(0)->size();
    file.samples.reserve(static_cast<size_t>(frames) * channels.size());
    for (int64_t i = 0; i < frames; ++i)
        for (const Signal* channel : channels)
            file.samples.push_back(static_cast<float>((*channel)[i]));
    return file;
}

inline Stereo readStereo(const std::string& path, double* sampleRate = nullptr) {
    const AudioFile file = readAudio(path);
    if (sampleRate)
        *sampleRate = file.sampleRate;
    return toStereo(file);
}

// bits: 16 or 24 (integer), 32 (float)
inline void writeStereo(const std::string& path, const Stereo& audio, double fs, int bits = 32) {
    writeWav(path, toAudioFile({&audio.left, &audio.right}, fs), bits);
}

}  // namespace osl
