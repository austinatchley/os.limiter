// osl_analyze: the analysis metrics (osl::measure). Prints "metric value" lines.
//   osl_analyze in_gained.wav out.wav --gr gr.wav --tpgr tpgr.wav [--latency N] [--cpu S]
//              [--onsets i,j,...|none] [--probe name:f:ref ...]
//   osl_analyze --check fixtures/analysis [--tol 1e-6]
//   osl_analyze --dump fixtures/analysis          (prints "case metric value": tools/regen_fixtures.py analysis)
// gr.wav: stage-1 GR per channel (dB), tpgr.wav: TP-stage GR (dB, mono), aligned with out.wav.
// --check measures every case in DIR/expected.json and compares with the values stored there (first
// written by the retired Python analysis, which these metrics were ported from): the analysis metrics
// checked on their own, without the limiter engine (#8). Exit 1 on any mismatch.
#include "osl/offline/CommandLine.h"
#include "osl/offline/Corpus.h"

using namespace osl;

namespace {

// ---- stored cases (--check, --dump) ----

Metrics measureCase(const std::string& directory, const Json& arguments, double fs, double reductionScale) {
    const Stereo input = readStereo(directory + "/x.flac");
    const Stereo output = readStereo(directory + "/y.flac");
    Stereo tpReduction = readStereo(directory + "/tpgr.flac");
    tpReduction.scale(reductionScale);

    Traces traces;
    traces.reductionDb = readStereo(directory + "/gr.flac");
    traces.reductionDb.scale(reductionScale);
    traces.tpReductionDb = tpReduction.left;
    traces.latency = static_cast<int>(arguments["latency"].num);
    traces.cpuSeconds = 1.0;

    std::optional<std::vector<int64_t>> onsets;
    if (arguments.has("onsets"))
        onsets = readOnsets(arguments["onsets"]);
    std::vector<Probe> probes;
    if (arguments.has("probes"))
        probes = readProbes(arguments["probes"]);
    return measure(input, output, traces, fs, onsets, probes);
}

template <class HandleCase>
void forEachStoredCase(const std::string& directory, HandleCase handle) {
    const Json stored = Json::load(directory + "/expected.json");
    for (const auto& [name, entry] : stored["cases"].obj)
        handle(name, entry["expected"],
               measureCase(directory + "/" + name, entry["args"], stored["fs"].num, stored["gr_scale"].num));
}

int dumpStoredCases(const std::string& directory) {
    forEachStoredCase(directory, [](const std::string& name, const Json&, const Metrics& metrics) {
        for (const auto& [metric, value] : metrics)
            std::printf("%s %s %.17g\n", name.c_str(), metric.c_str(), value);
    });
    return 0;
}

// `expected` is null where the metric has no value (NaN).
bool matches(const Json& expected, double value, double tolerance) {
    if (expected.type == Json::Null)
        return std::isnan(value);
    return std::abs(value - expected.num) <= tolerance * std::max(1.0, std::abs(expected.num));
}

int checkStoredCases(const std::string& directory, double tolerance) {
    int failures = 0, checked = 0;
    forEachStoredCase(directory, [&](const std::string& name, const Json& expected, const Metrics& metrics) {
        for (const auto& [metric, expectedValue] : expected.obj) {
            ++checked;
            const auto found = metrics.find(metric);
            if (found == metrics.end()) {
                std::printf("FAIL %s: %s missing\n", name.c_str(), metric.c_str());
                ++failures;
            } else if (!matches(expectedValue, found->second, tolerance)) {
                const std::string text = expectedValue.type == Json::Null ? "NaN" : expectedValue.str;
                std::printf("FAIL %s: %s = %.12g, expected %s\n", name.c_str(), metric.c_str(), found->second,
                            text.c_str());
                ++failures;
            }
        }
    });
    std::printf("%s: %d of %d metric values differ from the stored results (tol %g)\n", failures ? "FAILED" : "ok",
                failures, checked, tolerance);
    return failures ? 1 : 0;
}

// ---- one pair of files ----

std::vector<int64_t> parseOnsets(const std::string& text) {
    std::vector<int64_t> onsets;
    if (text == "none")
        return onsets;
    for (const std::string& position : splitList(text))
        onsets.push_back(static_cast<int64_t>(parseNumber("--onsets", position)));
    return onsets;
}

// "name:hz:referenceHz"
Probe parseProbe(const std::string& text) {
    const std::vector<std::string> parts = splitList(text, ':');
    if (parts.size() != 3)
        throw std::runtime_error("--probe: expected name:frequency:reference, got '" + text + "'");
    return {parts[0], parseNumber("--probe", parts[1]), parseNumber("--probe", parts[2])};
}

int analyzeFiles(Arguments args) {
    double sampleRate = 0;
    const Stereo input = readStereo(args.next());
    const Stereo output = readStereo(args.next(), &sampleRate);
    Traces traces;
    traces.reductionDb = Stereo(output.frames());
    traces.tpReductionDb = Signal(output.frames());
    std::optional<std::vector<int64_t>> onsets;
    std::vector<Probe> probes;
    while (!args.done()) {
        const std::string option = args.next();
        if (option == "--gr")
            traces.reductionDb = readStereo(args.value());
        else if (option == "--tpgr")
            traces.tpReductionDb = readStereo(args.value()).left;
        else if (option == "--latency")
            traces.latency = args.integer();
        else if (option == "--cpu")
            traces.cpuSeconds = args.number();
        else if (option == "--onsets")
            onsets = parseOnsets(args.value());
        else if (option == "--probe")
            probes.push_back(parseProbe(args.value()));
        else
            args.unknown();
    }
    const int64_t frames = output.frames();
    if (input.frames() != frames || traces.reductionDb.frames() != frames || traces.tpReductionDb.size() != frames)
        throw std::runtime_error("the input, output and gain-reduction files must be equally long");

    for (const auto& [metric, value] : measure(input, output, traces, sampleRate, onsets, probes))
        std::printf("%s %.17g\n", metric.c_str(), value);
    return 0;
}

int run(int argc, char** argv) {
    const std::string mode = argv[1];
    if (mode == "--dump")
        return dumpStoredCases(argv[2]);
    if (mode != "--check")
        return analyzeFiles(Arguments(argc, argv, 1));

    double tolerance = 1e-6;
    Arguments args(argc, argv, 3);
    while (!args.done()) {
        if (args.next() != "--tol")
            args.unknown();
        tolerance = args.number();
    }
    return checkStoredCases(argv[2], tolerance);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: osl_analyze in.wav out.wav --gr gr.wav --tpgr tpgr.wav [...]\n");
        return 1;
    }
    return runTool([&] { return run(argc, argv); });
}
