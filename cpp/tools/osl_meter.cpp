// osl_meter: the plugin's loudness and true-peak meters on a file (for tests).
//   osl_meter in.wav [--trace]
// Prints "momentary short-term integrated true-peak". --trace first prints "seconds momentary short-term"
// every 10 ms (the meter's update step). Reads WAV, AIFF or FLAC; mono counts as two equal channels.
#include <cmath>
#include <cstdio>
#include <exception>
#include <string>

#include "osl/Meters.h"
#include "osl/Wav.h"

static void printMeters(const osl::Wav& in, bool trace) {
    osl::LoudnessMeter loudness;
    osl::TruePeakMeter truePeak;
    loudness.prepare(in.fs);
    truePeak.prepare(in.fs);

    std::vector<double> left, right;
    osl::deinterleave(in, left, right);
    const size_t traceStep = static_cast<size_t>(std::lround(0.01 * in.fs));
    for (size_t i = 0; i < left.size(); ++i) {
        loudness.push(left[i], right[i]);
        truePeak.push(left[i], right[i]);
        if (trace && (i + 1) % traceStep == 0)
            std::printf("%.3f %.4f %.4f\n", static_cast<double>(i + 1) / in.fs, loudness.momentary(),
                        loudness.shortTerm());
    }
    std::printf("%.4f %.4f %.4f %.4f\n", loudness.momentary(), loudness.shortTerm(), loudness.integrated(),
                truePeak.heldDb());
}

int main(int argc, char** argv) {
    const bool trace = argc == 3 && std::string(argv[2]) == "--trace";
    if (argc != 2 && !trace) {
        std::fprintf(stderr, "usage: osl_meter in.wav [--trace]\n");
        return 1;
    }
    try {
        printMeters(osl::readAudio(argv[1]), trace);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 2;
    }
    return 0;
}
