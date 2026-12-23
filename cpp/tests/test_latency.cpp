// The latency the host is told.
#include "Helpers.h"

TEST_CASE("the reported latency is the measured delay of a quiet click") {
    constexpr int kBlockSize = 1024, kClickAt = 100;
    for (const double sampleRate : {44100.0, 48000.0, 88200.0, 96000.0, 176400.0, 192000.0})
        for (const char* setting : {"tp.type=lookahead_hann", "detector.type=true_peak", "tp.type=softclip_os"}) {
            osl::Limiter limiter;
            limiter.prepare(sampleRate, kBlockSize, test::configWith({setting}));
            test::Audio audio(static_cast<int>(0.2 * sampleRate));
            audio.left[kClickAt] = audio.right[kClickAt] = 0.25f;  // -12 dBFS: below the threshold
            test::process(limiter, audio, kBlockSize);

            const auto quieter = [](float a, float b) {
                return std::abs(a) < std::abs(b);
            };
            const auto loudest = std::max_element(audio.left.begin(), audio.left.end(), quieter);
            CAPTURE(sampleRate);
            CAPTURE(setting);
            CHECK(loudest - audio.left.begin() - kClickAt == limiter.latency());
        }
}

// #42: by default the TP stage uses the FIR designed for the session rate; tp.fir=0 keeps the 48 kHz one.
TEST_CASE("the TP stage's latency follows the FIR for the session rate") {
    struct Expected {
        double sampleRate;
        int latency, latencyWith48kFir;
    };
    const auto latencyOf = [](double sampleRate, const std::vector<std::string>& settings) {
        osl::Limiter limiter;
        limiter.prepare(sampleRate, 1024, test::configWith(settings));
        return limiter.latency();
    };
    for (const Expected& expected : {Expected{44100, 41, 33}, {48000, 35, 35}, {96000, 59, 59}}) {
        CAPTURE(expected.sampleRate);
        CHECK(latencyOf(expected.sampleRate, {}) == expected.latency);
        CHECK(latencyOf(expected.sampleRate, {"tp.fir=0"}) == expected.latencyWith48kFir);
    }
}
