// The output stays under the ceiling and finite: under automation, on broken input, at every sample rate.
#include <limits>

#include "Helpers.h"

TEST_CASE("the ceiling holds while Character and Input jump at random") {
    constexpr int kBlockSize = 256;
    osl::Limiter limiter;
    limiter.prepare(48000, kBlockSize, {});
    test::Audio audio = test::bassAndNoise(3 * 48000, 1);
    std::mt19937 random(3);
    std::uniform_real_distribution<double> uniform(0, 1);
    for (int start = 0; start < audio.frames(); start += kBlockSize) {
        limiter.setCharacter(uniform(random));
        limiter.setInputGainDb(12 * uniform(random));
        limiter.process(&audio.left[start], &audio.right[start], std::min(kBlockSize, audio.frames() - start));
    }
    CHECK(test::allFinite(audio));
    CHECK(test::truePeakDb(audio) <= test::kCeilingDb + test::kTruePeakToleranceDb);
}

namespace {

// The value of both channels at sample i.
using Generator = float (*)(int i);

float bassTone(int i) {
    return static_cast<float>(1.8 * std::sin(2 * osl::kPi * 55 * i / 48000.0));
}
float nanBurst(int i) {
    return i < 64 ? std::numeric_limits<float>::quiet_NaN() : 0.1f;
}
float infinities(int i) {
    return (i % 2 ? 1.0f : -1.0f) * std::numeric_limits<float>::infinity();
}
float hotDc(int) {
    return 2.0f;
}
float hotSquare(int i) {
    return (i / 24) % 2 ? 4.0f : -4.0f;
}
float denormals(int i) {
    return (i % 2 ? 1.0f : -1.0f) * 1e-41f;
}
float silence(int) {
    return 0.0f;
}

struct Segment {
    const char* name;
    int blocks;
    Generator generator;
};

}  // namespace

// #12. One limiter gets all the segments in a row, so damage to its state would show in the later ones.
TEST_CASE("broken input gives finite output under the ceiling, and the audio recovers") {
    constexpr int kBlockSize = 512;
    const Segment segments[] = {{"music", 40, bassTone},
                                {"NaN burst", 1, nanBurst},
                                {"music after NaN", 40, bassTone},
                                {"inf burst", 1, infinities},
                                {"music after inf", 40, bassTone},
                                {"DC +6 dBFS", 40, hotDc},
                                {"square +12 dBFS", 40, hotSquare},
                                {"denormals", 40, denormals},
                                {"silence", 40, silence}};
    for (const auto& variant : test::allVariants()) {
        osl::Limiter limiter;
        limiter.prepare(48000, kBlockSize, variant.config());
        for (const Segment& segment : segments) {
            test::Audio audio(segment.blocks * kBlockSize);
            for (int i = 0; i < audio.frames(); ++i)
                audio.left[i] = audio.right[i] = segment.generator(i);
            test::process(limiter, audio, kBlockSize);

            CAPTURE(variant.name);
            CAPTURE(segment.name);
            CHECK(test::allFinite(audio));
            if (variant.holdsCeiling())
                CHECK(test::samplePeakDb(audio) <= test::kCeilingDb + test::kPeakToleranceDb);
            if (segment.generator == bassTone) {
                test::Audio lastBlock(kBlockSize);
                std::copy_n(audio.left.end() - kBlockSize, kBlockSize, lastBlock.left.begin());
                CHECK(test::samplePeakDb(lastBlock) > -3.0);
            }
        }
    }
}

// The TP estimate uses the 48 kHz design, which is conservative at higher rates.
TEST_CASE("the ceiling holds at every sample rate") {
    constexpr int kBlockSize = 1024;
    for (const double sampleRate : {44100.0, 48000.0, 88200.0, 96000.0, 176400.0, 192000.0})
        for (const char* setting : {"tp.type=lookahead_hann", "detector.type=true_peak", "tp.type=softclip_os"}) {
            osl::Limiter limiter;
            limiter.prepare(sampleRate, kBlockSize, test::configWith({setting}));
            test::Audio audio(static_cast<int>(2 * sampleRate));
            std::mt19937 random(5);
            std::normal_distribution<float> noise(0, 0.5f);
            for (int i = 0; i < audio.frames(); ++i) {
                const double bass = 1.5 * std::sin(2 * osl::kPi * 50 * i / sampleRate);
                audio.left[i] = static_cast<float>(bass) + noise(random);
                audio.right[i] = 0.8f * audio.left[i] + noise(random);
            }
            test::process(limiter, audio, kBlockSize);

            CAPTURE(sampleRate);
            CAPTURE(setting);
            CHECK(test::samplePeakDb(audio) <= test::kCeilingDb + test::kPeakToleranceDb);
            CHECK(test::truePeakDb(audio) <= test::kCeilingDb + test::kTruePeakToleranceDb);
        }
}
