// The signals the bench and the shootout run on: the frozen fixtures, and the user's own files.
#pragma once
#include <optional>

#include "Analysis.h"
#include "Glob.h"
#include "Json.h"
#include "Resample.h"

namespace osl {

constexpr double kCorpusRate = 48000.0;

struct CorpusItem {
    std::string name;
    std::string kind;  // "mix", "stem", "probe", ...
    Stereo audio;
    std::optional<std::vector<int64_t>> onsets;  // known transient positions; detected when absent
    std::vector<Probe> probes;

    bool isProbe() const { return kind == "probe"; }
};

inline std::vector<int64_t> readOnsets(const Json& list) {
    std::vector<int64_t> onsets;
    for (const Json& position : list.arr)
        onsets.push_back(static_cast<int64_t>(position.num));
    return onsets;
}

// {"name": [frequency, reference frequency], ...}
inline std::vector<Probe> readProbes(const Json& object) {
    std::vector<Probe> probes;
    for (const auto& [name, tones] : object.obj)
        probes.push_back({name, tones.arr.at(0).num, tones.arr.at(1).num});
    return probes;
}

inline std::vector<CorpusItem> loadFixtures(const std::string& directory) {
    const Json manifest = Json::load(directory + "/manifest.json");
    std::vector<CorpusItem> items;
    for (const auto& [name, entry] : manifest["items"].obj) {
        CorpusItem item;
        item.name = name;
        item.kind = entry["kind"].str;
        double sampleRate = 0;
        item.audio = readStereo(directory + "/" + entry["file"].str, &sampleRate);
        if (sampleRate != kCorpusRate)
            throw std::runtime_error(name + ": fixture rate is not 48 kHz");
        if (entry.has("onsets"))
            item.onsets = readOnsets(entry["onsets"]);
        if (entry.has("probes"))
            item.probes = readProbes(entry["probes"]);
        items.push_back(std::move(item));
    }
    return items;
}

// WAV, FLAC and AIFF files, resampled to the corpus rate.
inline std::vector<CorpusItem> loadFiles(const std::vector<std::string>& patterns, const std::string& kind) {
    std::vector<CorpusItem> items;
    for (const auto& pattern : patterns)
        for (const auto& path : glob(pattern)) {
            if (!isAudioPath(path))
                continue;
            CorpusItem item;
            double sampleRate = 0;
            item.audio = readStereo(path, &sampleRate);
            item.audio = resamplePoly(item.audio, static_cast<int>(kCorpusRate), static_cast<int>(sampleRate));
            std::string stem = std::filesystem::path(path).stem().string().substr(0, 40);
            std::replace(stem.begin(), stem.end(), ' ', '_');
            item.name = kind + "_" + stem;
            item.kind = kind;
            items.push_back(std::move(item));
        }
    return items;
}

// 10 ms sin^2 fades at both ends, then the peak at ceiling + over dB.
inline void normalise(std::vector<CorpusItem>& items, double ceilingDb = -0.6, double overDb = 2.0) {
    const double target = dbToGain(ceilingDb + overDb);
    const int64_t fadeLength = static_cast<int64_t>(0.01 * kCorpusRate);
    const double step = (kPi / 2) / static_cast<double>(fadeLength - 1);
    Signal fade(fadeLength, 1.0);
    for (int64_t i = 0; i + 1 < fadeLength; ++i)
        fade[i] = std::sin(static_cast<double>(i) * step) * std::sin(static_cast<double>(i) * step);

    for (auto& item : items) {
        const int64_t frames = item.audio.frames();
        for (int ch = 0; ch < 2; ++ch) {
            Signal& samples = item.audio.channel(ch);
            for (int64_t i = 0; i < std::min(fadeLength, frames); ++i) {
                samples[i] *= fade[i];
                samples[frames - 1 - i] *= fade[i];
            }
        }
        const double peak = samplePeak(item.audio);
        if (peak > 0)
            item.audio.scale(target / peak);
    }
}

}  // namespace osl
