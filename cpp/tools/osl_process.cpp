// osl_process: the command-line processor. Process a file with a preset and overrides.
//   osl_process in.wav out.wav [--preset presets/recommended.json] [--gain 2] [--ceiling -0.6]
//              [--character 0..100] [--set slot.param=value ...] [--null removed.wav] [--gr gr.wav]
//              [--bits 16|24|32] [--dither]
// --null writes output - gained input (the limiter's delta); --gr writes the GR trace: L, R, TP
// (dB, negative). --dither adds TPDF dither to a 16- or 24-bit output: for the final master only. Output is latency-compensated and aligned with the input. Reads WAV, AIFF or FLAC.
#include <optional>

#include "osl/Dither.h"
#include "osl/offline/CommandLine.h"
#include "osl/offline/Presets.h"
#include "osl/offline/Render.h"

using namespace osl;

namespace {

struct Options {
    std::string inputPath, outputPath, presetPath, nullPath, reductionPath;
    std::optional<double> gainDb, ceilingDb, character;
    std::vector<std::string> settings;
    int bits = 24;
    bool dither = false;
};

Options parseOptions(int argc, char** argv) {
    Options options;
    Arguments args(argc, argv, 1);
    options.inputPath = args.next();
    options.outputPath = args.next();
    while (!args.done()) {
        const std::string option = args.next();
        if (option == "--preset")
            options.presetPath = args.value();
        else if (option == "--gain")
            options.gainDb = args.number();
        else if (option == "--ceiling")
            options.ceilingDb = args.number();
        else if (option == "--character")
            options.character = args.number() / 100;
        else if (option == "--set")
            options.settings.push_back(args.value());
        else if (option == "--null")
            options.nullPath = args.value();
        else if (option == "--gr")
            options.reductionPath = args.value();
        else if (option == "--bits")
            options.bits = args.integer();
        else if (option == "--dither")
            options.dither = true;
        else
            args.unknown();
    }
    if (options.bits != 16 && options.bits != 24 && options.bits != 32)
        throw std::runtime_error("--bits must be 16, 24 or 32");
    if (options.dither && options.bits == 32)
        throw std::runtime_error("--dither needs --bits 16 or 24: a 32-bit float file is not rounded");
    return options;
}

// Later settings win: preset, then gain, ceiling and character, then --set.
Config buildConfig(const Options& options) {
    Config config;
    if (!options.presetPath.empty())
        mergePresetFile(config, options.presetPath);
    config.inputGainDb = options.gainDb.value_or(config.inputGainDb);
    config.ceilingDb = options.ceilingDb.value_or(config.ceilingDb);
    config.character = options.character.value_or(config.character);
    for (const auto& setting : options.settings)
        config.set(setting);
    return config;
}

void printLevels(const char* name, const Stereo& audio, double fs) {
    std::printf("%-11s LUFS-I %7.2f  SP %6.2f  TP %6.2f\n", name, integratedLufs(audio, fs), samplePeakDb(audio),
                truePeakDb(audio));
}

void printReport(const Config& config, const Render& result, double fs) {
    std::printf("detector:%s | linker:%s | window:%s | release:%s | smoother:%s | tp:%s\n",
                config.detector.type.c_str(), config.linker.type.c_str(), config.window.type.c_str(),
                config.release.type.c_str(), config.smoother.type.c_str(), config.tp.type.c_str());
    printLevels("in(gained)", result.input, fs);
    printLevels("out", result.output, fs);
    std::printf("latency %d samples (%.2f ms), GR max %.2f dB\n", result.traces.latency,
                1000.0 * result.traces.latency / fs, samplePeak(result.traces.reductionDb));
}

// What the limiter changed: output - gained input.
void writeDifference(const std::string& path, const Render& result, double fs) {
    Stereo difference = result.output;
    for (int ch = 0; ch < 2; ++ch)
        for (int64_t i = 0; i < difference.frames(); ++i)
            difference.channel(ch)[i] -= result.input.channel(ch)[i];
    writeStereo(path, difference, fs);
}

void writeReduction(const std::string& path, const Traces& traces, double fs) {
    Stereo stage1 = traces.reductionDb;
    stage1.scale(-1);
    Signal tpStage = traces.tpReductionDb;
    for (double& value : tpStage)
        value = -value;
    writeWav(path, toAudioFile({&stage1.left, &stage1.right, &tpStage}, fs));
}

Stereo dithered(const Stereo& audio, int bits) {
    std::vector<float> left = toFloat(audio.left), right = toFloat(audio.right);
    Dither dither;
    dither.reset();
    dither.setBits(bits);
    dither.process(left.data(), right.data(), static_cast<int>(left.size()));
    Stereo output(audio.frames());
    std::copy(left.begin(), left.end(), output.left.begin());
    std::copy(right.begin(), right.end(), output.right.begin());
    return output;
}

int processFile(const Options& options) {
    const Config config = buildConfig(options);
    double sampleRate = 0;
    const Stereo input = readStereo(options.inputPath, &sampleRate);
    const Render result = render(config, input, sampleRate);
    printReport(config, result, sampleRate);

    const Stereo output = options.dither ? dithered(result.output, options.bits) : result.output;
    writeStereo(options.outputPath, output, sampleRate, options.bits);
    if (!options.nullPath.empty())
        writeDifference(options.nullPath, result, sampleRate);
    if (!options.reductionPath.empty())
        writeReduction(options.reductionPath, result.traces, sampleRate);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr,
                     "usage: osl_process in.wav out.wav [--preset p.json] [--gain dB] [--ceiling dB] "
                     "[--character 0..100] [--set k=v ...] [--null f.wav] [--gr f.wav] [--bits 16|24|32] [--dither]\n");
        return 1;
    }
    return runTool([&] { return processFile(parseOptions(argc, argv)); });
}
