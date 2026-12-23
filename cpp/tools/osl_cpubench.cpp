// osl_cpubench: CPU cost of every component, with a regression check (#12).
//
//   osl_cpubench [--audio fixtures/corpus/mix_edm.wav] [--preset presets/recommended.json] [--reps 7]
//                [--write cpu.json] [--check fixtures/expected/cpu.json] [--tolerance 1.5] [--slack 0.02]
//                [--min-rt 10]
//
// Renders one file through the plugin's default chain (the preset) at +12 dB of Input in 512-sample
// blocks, then once per component with that component swapped into its slot (as `bench ofat` does).
// The engine is built with OSL_PROFILE_SLOTS, so Limiter::process times each slot; best of --reps.
// Reports, per component, the time its slot takes as a share of the default chain's total time.
// The share is what is stored and checked: it varies far less between machines than absolute speed.
//
// --check fails (exit 1) when a component's share exceeds stored x --tolerance + --slack, or when the
// default chain runs slower than --min-rt x realtime. Getting faster never fails.
// Regenerate the stored file after an intended change: osl_cpubench --write fixtures/expected/cpu.json
#include <numeric>

#include "osl/offline/CommandLine.h"
#include "osl/offline/Presets.h"
#include "osl/offline/Render.h"
#include "osl/offline/Text.h"

using namespace osl;

namespace {

struct Options {
    std::string audioPath = "fixtures/corpus/mix_edm.wav";
    std::string presetPath = "presets/recommended.json";
    std::string writePath, checkPath;
    int repetitions = 7;
    double tolerance = 1.5, slack = 0.02, minRealtime = 10;
};

Options parseOptions(int argc, char** argv) {
    Options options;
    Arguments args(argc, argv, 1);
    while (!args.done()) {
        const std::string option = args.next();
        if (option == "--audio")
            options.audioPath = args.value();
        else if (option == "--preset")
            options.presetPath = args.value();
        else if (option == "--reps")
            options.repetitions = args.integer();
        else if (option == "--write")
            options.writePath = args.value();
        else if (option == "--check")
            options.checkPath = args.value();
        else if (option == "--tolerance")
            options.tolerance = args.number();
        else if (option == "--slack")
            options.slack = args.number();
        else if (option == "--min-rt")
            options.minRealtime = args.number();
        else
            args.unknown();
    }
    if (options.repetitions < 1)
        throw std::runtime_error("--reps must be at least 1");
    return options;
}

// Seconds per part of Limiter::process, best of all repetitions (each part separately).
struct Timing {
    double total = 1e30;
    double part[Limiter::kSlotTimes];

    // Part 0 is the input gain; the slots follow in the order of the chain.
    double slot(const std::string& name) const {
        const auto found = std::find(std::begin(kSlots), std::end(kSlots), name);
        return part[1 + (found - std::begin(kSlots))];
    }
};

Timing timeChain(const Config& config, const Stereo& audio, double fs, int repetitions) {
    constexpr int kBlockSize = 512;
    Timing best;
    std::fill(std::begin(best.part), std::end(best.part), 1e30);
    for (int repetition = 0; repetition < repetitions; ++repetition) {
        std::vector<float> left = toFloat(audio.left), right = toFloat(audio.right);
        Limiter limiter;
        limiter.prepare(fs, kBlockSize, config);
        const auto start = std::chrono::steady_clock::now();
        processInBlocks(limiter, left, right, kBlockSize);
        const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - start;
        best.total = std::min(best.total, elapsed.count());
        for (int k = 0; k < Limiter::kSlotTimes; ++k)
            best.part[k] = std::min(best.part[k], limiter.slotNs()[k] * 1e-9);
    }
    return best;
}

struct Cost {
    std::string label;  // "input" or "slot=component"
    double share;       // of the default chain's time
};

struct Report {
    double realtimeFactor = 0;  // of the default chain
    std::vector<Cost> costs;
};

// Times every component in its slot of the default chain and prints the table.
Report measureCosts(const Options& options) {
    double sampleRate = 0;
    const Stereo audio = readStereo(options.audioPath, &sampleRate);
    const double seconds = static_cast<double>(audio.frames()) / sampleRate;
    const double nsPerSample = 1e9 / static_cast<double>(audio.frames());
    Config defaults;
    mergePresetFile(defaults, options.presetPath);
    defaults.inputGainDb = 12;

    const Timing chain = timeChain(defaults, audio, sampleRate, options.repetitions);
    Report report;
    report.realtimeFactor = seconds / chain.total;
    std::printf("Default chain: x%.0f realtime\n\n", report.realtimeFactor);
    std::printf("| slot | component | share of the default chain | ns per sample |\n|---|---|---|---|\n");
    const auto add = [&](const std::string& label, const std::string& slot, const std::string& name, double time) {
        report.costs.push_back({label, time / chain.total});
        std::printf("| %s | %s | %.1f %% | %.1f |\n", slot.c_str(), name.c_str(), 100 * time / chain.total,
                    time * nsPerSample);
    };
    add("input", "input", "gain", chain.part[0]);
    for (const ComponentInfo& component : allComponents()) {
        const std::string label = component.slot + "=" + component.name;
        Config config = defaults;
        SlotConfig* slot = config.slot(component.slot);
        if (slot->type == component.name) {
            add(label, component.slot, component.name + " (default)", chain.slot(component.slot));
        } else {
            slot->setType(component.name);
            const Timing swapped = timeChain(config, audio, sampleRate, options.repetitions);
            add(label, component.slot, component.name, swapped.slot(component.slot));
        }
    }
    return report;
}

void writeReport(const std::string& path, const Report& report) {
    std::ofstream file(path);
    if (!file)
        throw std::runtime_error("cannot write " + path);
    file << "{\n \"_doc\": \"osl_cpubench: time each component takes in its slot of the plugin default chain, as a "
            "share of that chain's total time (mix_edm, +12 dB, 512-sample blocks). Regenerate with "
            "osl_cpubench --write.\",\n"
         << " \"default_realtime\": " << static_cast<int>(report.realtimeFactor) << ",\n \"share\": {";
    const char* separator = "\n";
    for (const Cost& cost : report.costs) {
        file << separator << "  \"" << cost.label << "\": " << formatted("%.4f", cost.share);
        separator = ",\n";
    }
    file << "\n }\n}\n";
    std::printf("\nwrote %s\n", path.c_str());
}

int checkReport(const Options& options, const Report& report) {
    const Json stored = Json::load(options.checkPath);
    int failures = 0;
    if (report.realtimeFactor < options.minRealtime) {
        std::printf("FAIL default chain runs at x%.1f realtime, below the floor x%.0f\n", report.realtimeFactor,
                    options.minRealtime);
        ++failures;
    }
    for (const Cost& cost : report.costs) {
        const Json* storedShare = stored["share"].find(cost.label);
        if (!storedShare) {
            std::printf("note: %s has no stored share\n", cost.label.c_str());
            continue;
        }
        const double limit = storedShare->num * options.tolerance + options.slack;
        if (cost.share > limit) {
            std::printf("FAIL %s takes %.1f %% of the default chain's time; stored %.1f %%, limit %.1f %%\n",
                        cost.label.c_str(), 100 * cost.share, 100 * storedShare->num, 100 * limit);
            ++failures;
        }
    }
    std::printf("\n%s: %d check(s) failed (limit: stored share x %.2f + %.0f %% of the chain)\n",
                failures ? "FAILED" : "ok", failures, options.tolerance, 100 * options.slack);
    return failures ? 1 : 0;
}

int run(const Options& options) {
    const Report report = measureCosts(options);
    if (!options.writePath.empty())
        writeReport(options.writePath, report);
    return options.checkPath.empty() ? 0 : checkReport(options, report);
}

}  // namespace

int main(int argc, char** argv) {
    return runTool([&] { return run(parseOptions(argc, argv)); });
}
