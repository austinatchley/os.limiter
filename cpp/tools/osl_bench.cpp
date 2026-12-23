// osl_bench: the component bench.
//   osl_bench ofat                                    # swap one slot at a time vs baseline
//   osl_bench grid --grid grids/x.json                # full product of listed variants
//   osl_bench preset presets/a.json presets/b.json    # compare named presets
//   osl_bench list                                    # every component, with a description
//   osl_bench settings                                # every component as "slot.type=name", for scripts
//   common: --fixtures fixtures/corpus --corpus 'mixes/*.wav' --stems 'stems/**/*.wav'
//           --character 0.5[,1] --only a,b --over 2 --iso --render N --out bench_out --base p.json
// Writes results_<mode>.csv and leaderboard_<mode>.md to --out. The synthetic corpus comes from
// fixtures/corpus (frozen); real files can be WAV, FLAC or AIFF.
#include "bench/Combos.h"
#include "bench/Leaderboard.h"
#include "osl/offline/CommandLine.h"
#include "osl/offline/Corpus.h"
#include "osl/offline/Render.h"

using namespace osl;
using namespace osl::bench;

namespace {

struct Options {
    std::string mode;
    std::vector<std::string> presets, corpus, stems;
    std::string gridPath, basePath;
    std::string outputDir = "bench_out", fixturesDir = "fixtures/corpus";
    std::vector<double> characters;  // empty: 0.5, or the preset's own
    std::vector<std::string> only;   // keep the signals whose name contains one of these
    double overDb = 2.0;             // input peak above the ceiling
    bool isoLoudness = false;        // drive every combo to the same output loudness
    bool useFixtures = true;
    int rendersToKeep = 0;
};

Options parseOptions(int argc, char** argv) {
    Options options;
    Arguments args(argc, argv, 1);
    options.mode = args.next();
    std::vector<std::string>* files = &options.presets;  // where plain arguments go
    while (!args.done()) {
        const std::string option = args.next();
        if (option == "--grid")
            options.gridPath = args.value();
        else if (option == "--base")
            options.basePath = args.value();
        else if (option == "--character")
            for (const std::string& character : splitList(args.value()))
                options.characters.push_back(parseNumber(option, character));
        else if (option == "--only")
            options.only = splitList(args.value());
        else if (option == "--over")
            options.overDb = args.number();
        else if (option == "--iso")
            options.isoLoudness = true;
        else if (option == "--render")
            options.rendersToKeep = args.integer();
        else if (option == "--out")
            options.outputDir = args.value();
        else if (option == "--fixtures")
            options.fixturesDir = args.value();
        else if (option == "--no-fixtures")
            options.useFixtures = false;
        else if (option == "--corpus")
            files = &options.corpus;
        else if (option == "--stems")
            files = &options.stems;
        else if (startsWith(option, "--"))
            args.unknown();
        else
            files->push_back(option);
    }
    return options;
}

// ---- what to run ----

std::vector<Combo> combosFor(const Options& options, const Config& base) {
    if (options.mode == "ofat")
        return oneFactorCombos(base);
    if (options.mode == "grid")
        return gridCombos(base, Json::load(options.gridPath));
    if (options.mode == "preset")
        return presetCombos(base, options.presets);
    throw std::runtime_error("unknown mode " + options.mode);
}

// The mode's combos, once per Character value.
std::vector<Combo> buildCombos(const Options& options) {
    Config base;
    if (!options.basePath.empty())
        mergePresetFile(base, options.basePath);
    if (options.characters.empty()) {
        base.character = 0.5;
        return combosFor(options, base);
    }
    std::vector<Combo> all;
    for (const double character : options.characters) {
        base.character = character;
        for (Combo& combo : combosFor(options, base)) {
            combo.config.character = character;  // over a preset's own
            if (options.characters.size() > 1)
                combo.label += " @c" + std::to_string(static_cast<int>(character * 100));
            all.push_back(combo);
        }
    }
    return all;
}

std::vector<CorpusItem> loadSignals(const Options& options) {
    std::vector<CorpusItem> items;
    const auto add = [&](std::vector<CorpusItem> more) {
        for (CorpusItem& item : more)
            if (options.only.empty() || containsAny(item.name, options.only))
                items.push_back(std::move(item));
    };
    if (options.useFixtures)
        add(loadFixtures(options.fixturesDir));
    add(loadFiles(options.corpus, "mix"));
    add(loadFiles(options.stems, "stem"));
    normalise(items, -0.6, options.overDb);
    return items;
}

// ---- running ----

struct DrivenRender {
    Render render;
    double driveDb;  // input gain used
};

// Finds the input gain that brings the output to `targetLufs` (secant search, at most four renders).
DrivenRender renderAtLoudness(Config config, const Stereo& audio, double targetLufs) {
    constexpr int kMaxRenders = 4;
    double gain = config.inputGainDb, previousGain = 0, previousError = 0;
    DrivenRender result;
    for (int attempt = 0; attempt < kMaxRenders; ++attempt) {
        config.inputGainDb = gain;
        result = {render(config, audio, kCorpusRate), gain};
        const double error = targetLufs - integratedLufs(result.render.output, kCorpusRate);
        if (std::abs(error) < 0.02)
            break;
        const bool haveSlope = attempt > 0 && error != previousError;
        const double step = haveSlope ? -error * (gain - previousGain) / (error - previousError) : error * 1.2;
        previousGain = gain;
        previousError = error;
        gain = std::clamp(gain + step, -6.0, 12.0);
    }
    return result;
}

using LoudnessTargets = std::map<std::string, double>;  // LUFS by signal; empty: do not match loudness

LoudnessTargets measureTargets(Config reference, const std::vector<CorpusItem>& items) {
    reference.character = 0.5;
    LoudnessTargets targets;
    for (const CorpusItem& item : items)
        targets[item.name] = integratedLufs(render(reference, item.audio, kCorpusRate).output, kCorpusRate);
    return targets;
}

// A folder name from a combo's label.
std::string folderName(const std::string& label) {
    std::string name;
    for (const char c : label)
        if (c != ' ')
            name += c == '|' ? '_' : c == ':' ? '-' : c;
    return name;
}

// Runs every combo on every signal. With `renderDir`, the outputs are kept there.
std::vector<Result> runCombos(const std::vector<Combo>& combos, const std::vector<CorpusItem>& items,
                              const LoudnessTargets& targets, const std::string& renderDir = "") {
    std::vector<Result> results;
    for (const Combo& combo : combos) {
        const std::string folder = renderDir + "/" + folderName(combo.label);
        if (!renderDir.empty())
            std::filesystem::create_directories(folder);
        for (const CorpusItem& item : items) {
            const bool matchLoudness = !targets.empty() && !item.isProbe();
            const DrivenRender run =
                matchLoudness ? renderAtLoudness(combo.config, item.audio, targets.at(item.name))
                              : DrivenRender{render(combo.config, item.audio, kCorpusRate), combo.config.inputGainDb};
            Result result;
            result.combo = combo.label;
            result.signal = item.name;
            result.kind = item.kind;
            result.metrics =
                measure(run.render.input, run.render.output, run.render.traces, kCorpusRate, item.onsets, item.probes);
            result.metrics["drive_db"] = run.driveDb;
            for (const Probe& probe : item.probes)
                result.probes.push_back(probe.name);
            result.tpOk = result.metrics["tp_out"] <= combo.config.ceilingDb + 0.01;
            results.push_back(result);
            if (!renderDir.empty())
                writeStereo(folder + "/" + item.name + ".wav", run.render.output, kCorpusRate);
        }
        std::printf("  done %s\n", combo.label.c_str());
        std::fflush(stdout);
    }
    return results;
}

// For listening: the inputs, the inputs at the outputs' loudness (_reference), and the best combos' renders.
void writeRenders(const Options& options, const std::vector<Combo>& combos, const std::vector<CorpusItem>& items,
                  const LoudnessTargets& targets, const std::vector<Standing>& standings) {
    const std::string inputDir = options.outputDir + "/inputs", renderDir = options.outputDir + "/renders";
    const std::string referenceDir = renderDir + "/_reference";
    std::filesystem::create_directories(inputDir);
    std::filesystem::create_directories(referenceDir);
    for (const CorpusItem& item : items) {
        writeStereo(inputDir + "/" + item.name + ".wav", item.audio, kCorpusRate);
        const double target =
            !targets.empty() && !item.isProbe()
                ? targets.at(item.name)
                : integratedLufs(render(combos[0].config, item.audio, kCorpusRate).output, kCorpusRate);
        Stereo reference = item.audio;
        reference.scale(dbToGain(target - integratedLufs(item.audio, kCorpusRate)));
        writeStereo(referenceDir + "/" + item.name + ".wav", reference, kCorpusRate);
    }
    std::vector<Combo> best;
    const size_t count = std::min(standings.size(), static_cast<size_t>(options.rendersToKeep));
    for (size_t i = 0; i < count; ++i)
        for (const Combo& combo : combos)
            if (combo.label == standings[i].combo)
                best.push_back(combo);
    runCombos(best, items, targets, renderDir);
}

int runBench(const Options& options) {
    const std::vector<Combo> combos = buildCombos(options);
    if (combos.empty())
        throw std::runtime_error("nothing to compare");
    const std::vector<CorpusItem> items = loadSignals(options);
    std::filesystem::create_directories(options.outputDir);
    std::printf("%zu combos x %zu signals\n", combos.size(), items.size());

    LoudnessTargets targets;
    if (options.isoLoudness) {
        targets = measureTargets(combos[0].config, items);
        std::printf("iso-loudness targets from %s\n", combos[0].label.c_str());
    }
    const std::vector<Result> results = runCombos(combos, items, targets);
    const std::vector<Standing> standings = rankCombos(results);
    writeCsv(options.outputDir + "/results_" + options.mode + ".csv", results);
    writeLeaderboard(options.outputDir + "/leaderboard_" + options.mode + ".md", standings);
    printLeaderboard(standings);
    if (options.rendersToKeep > 0)
        writeRenders(options, combos, items, targets, standings);
    return 0;
}

// ---- the lists ----

int printComponents() {
    std::string slot;
    for (const ComponentInfo& component : allComponents()) {
        if (component.slot != slot)
            std::printf("[%s]\n", component.slot.c_str());
        slot = component.slot;
        std::printf("  %-16s %s\n", component.name.c_str(), component.doc.c_str());
    }
    return 0;
}

int printSettings() {
    for (const ComponentInfo& component : allComponents())
        std::printf("%s\n", component.setting().c_str());
    return 0;
}

int run(const Options& options) {
    if (options.mode == "list")
        return printComponents();
    if (options.mode == "settings")
        return printSettings();
    return runBench(options);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: osl_bench ofat|grid|preset|list|settings [presets...] [options]\n");
        return 1;
    }
    return runTool([&] { return run(parseOptions(argc, argv)); });
}
