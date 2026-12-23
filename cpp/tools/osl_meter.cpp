// osl_meter: the plugin's loudness and true-peak meters on a file (for tests).
//   osl_meter in.wav [--trace]
// Prints "momentary short-term integrated true-peak". --trace first prints "seconds momentary short-term"
// every 10 ms (the meter's update step). Reads WAV, AIFF or FLAC; mono counts as two equal channels.
#include "osl/Meters.h"
#include "osl/offline/CommandLine.h"
#include "osl/offline/Stereo.h"

static int printMeters(const std::string& path, bool trace) {
    double sampleRate = 0;
    const osl::Stereo audio = osl::readStereo(path, &sampleRate);
    osl::LoudnessMeter loudness;
    osl::TruePeakMeter truePeak;
    loudness.prepare(sampleRate);
    truePeak.prepare(sampleRate);

    const int64_t traceStep = std::lround(0.01 * sampleRate);
    for (int64_t i = 0; i < audio.frames(); ++i) {
        loudness.push(audio.left[i], audio.right[i]);
        truePeak.push(audio.left[i], audio.right[i]);
        if (trace && (i + 1) % traceStep == 0)
            std::printf("%.3f %.4f %.4f\n", static_cast<double>(i + 1) / sampleRate, loudness.momentary(),
                        loudness.shortTerm());
    }
    std::printf("%.4f %.4f %.4f %.4f\n", loudness.momentary(), loudness.shortTerm(), loudness.integrated(),
                truePeak.heldDb());
    return 0;
}

int main(int argc, char** argv) {
    const bool trace = argc == 3 && std::string(argv[2]) == "--trace";
    if (argc != 2 && !trace) {
        std::fprintf(stderr, "usage: osl_meter in.wav [--trace]\n");
        return 1;
    }
    return osl::runTool([&] { return printMeters(argv[1], trace); });
}
