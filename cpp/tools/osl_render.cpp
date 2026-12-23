// osl_render: render a file through the C++ engine (parity tests, listening renders, CPU checks).
//   osl_render in.wav out.wav [--block 512] [key=value ...]
// The output is latency-compensated, so it lines up with the input.
#include "osl/offline/CommandLine.h"
#include "osl/offline/Render.h"

namespace {

struct Options {
    std::string inputPath, outputPath;
    int blockSize = 512;
    osl::Config config;
};

Options parseOptions(int argc, char** argv) {
    Options options;
    osl::Arguments args(argc, argv, 1);
    options.inputPath = args.next();
    options.outputPath = args.next();
    while (!args.done()) {
        const std::string option = args.next();
        if (option == "--block")
            options.blockSize = args.integer();
        else
            options.config.set(option);
    }
    return options;
}

int renderFile(const Options& options) {
    double sampleRate = 0;
    const osl::Stereo input = osl::readStereo(options.inputPath, &sampleRate);
    const osl::Render result = osl::render(options.config, input, sampleRate, options.blockSize);
    osl::writeStereo(options.outputPath, result.output, sampleRate);

    const double seconds = static_cast<double>(input.frames()) / sampleRate;
    std::fprintf(stderr, "latency %d samples, max GR %.2f dB, max TP-GR %.2f dB, realtime x%.0f\n",
                 result.traces.latency, result.maxReductionDb, result.maxTpReductionDb,
                 seconds / result.traces.cpuSeconds);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: osl_render in.wav out.wav [--block N] [key=value ...]\n");
        return 1;
    }
    return osl::runTool([&] { return renderFile(parseOptions(argc, argv)); });
}
