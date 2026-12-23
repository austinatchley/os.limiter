// osl_shootout: loudness-matched shootout between limiter plugins (ours, Pro-L 2, Ozone, any VST3/AU), hosted
// in-process.
//
//   osl_shootout shootout.json [--corpus '~/mixes/*.wav' ...] [--target -9] [--out shootout_out]
//               [--subtype PCM_24|PCM_16|FLOAT] [--only name ...] [--fixtures fixtures/corpus]
//
// Every contender is driven, per file, to the same integrated loudness by bisecting its own gain
// parameter, rendered through the real plugin binary, then measured black-box from input and output.
// Renders land in the layout listening/blind_test.html reads; every render also goes to
// prints/<mix>__<contender>.wav. Without --corpus the synthetic mixes come from the corpus fixtures.
// The config format is shootouts/*.json; "host" is ignored, since plugins load in this process.
#include <cstring>

#include "HostCommon.h"
#include "osl/offline/CommandLine.h"
#include "osl/offline/Corpus.h"

using namespace osl;

namespace {

// ---- command line ----

struct Options {
    std::string configPath, outputDir = "shootout_out", fixturesDir = "fixtures/corpus";
    std::vector<std::string> corpus, only;
    double targetLufs = -9.0;
    int printBits = 24;
};

int bitsOf(const std::string& subtype) {
    if (subtype == "FLOAT")
        return 32;
    if (subtype == "PCM_24")
        return 24;
    if (subtype == "PCM_16")
        return 16;
    throw std::runtime_error("unsupported --subtype " + subtype + " (FLOAT, PCM_24, PCM_16)");
}

Options parseOptions(int argc, char** argv) {
    Options options;
    Arguments args(argc, argv, 1);
    options.configPath = args.next();
    std::vector<std::string>* list = nullptr;  // where plain arguments go: after --corpus or --only
    while (!args.done()) {
        const std::string option = args.next();
        if (!startsWith(option, "--")) {
            if (!list)
                throw std::runtime_error("unexpected argument " + option);
            list->push_back(option);
            continue;
        }
        list = nullptr;
        if (option == "--corpus")
            list = &options.corpus;
        else if (option == "--only")
            list = &options.only;
        else if (option == "--target")
            options.targetLufs = args.number();
        else if (option == "--out")
            options.outputDir = args.value();
        else if (option == "--subtype")
            options.printBits = bitsOf(args.value());
        else if (option == "--fixtures")
            options.fixturesDir = args.value();
        else
            args.unknown();
    }
    return options;
}

// ---- contenders ----

using Parameters = std::vector<std::pair<std::string, std::string>>;

struct Contender {
    std::string name, plugin;
    Parameters parameters;
    // The gain parameter used to match loudness, set to format(offset + dB * scale)
    std::string drive, driveFormat = "{:.2f}";
    double driveScale = 1, driveOffset = 0;
};

void setParameter(Parameters& parameters, const std::string& name, const std::string& value) {
    for (auto& [existing, existingValue] : parameters)
        if (existing == name) {
            existingValue = value;
            return;
        }
    parameters.push_back({name, value});
}

Contender readContender(const std::string& name, const Json& json) {
    Contender contender;
    contender.name = name;
    contender.plugin = json["plugin"].str;
    contender.drive = json["drive"].str;
    if (const Json* format = json.find("drive_fmt"))
        contender.driveFormat = format->str;
    if (const Json* scale = json.find("drive_scale"))
        contender.driveScale = scale->asNumber();
    if (const Json* offset = json.find("drive_offset"))
        contender.driveOffset = offset->asNumber();
    if (const Json* parameters = json.find("params"))
        for (const auto& [parameter, value] : parameters->obj)
            setParameter(contender.parameters, parameter, value.text());
    return contender;
}

// One contender per combination of the "sweep" values; the last parameter varies fastest.
std::vector<Contender> expandSweep(const Contender& base, const Json& sweep) {
    struct Partial {
        Contender contender;
        std::string label;
    };
    std::vector<Partial> partials{{base, ""}};
    for (const auto& [parameter, values] : sweep.obj) {
        std::vector<Partial> extended;
        for (const Partial& partial : partials)
            for (const Json& value : values.arr) {
                const std::string text = value.text();
                // plain text is a display text, which needs the "#" mark
                const bool marked = value.type == Json::Number || startsWith(text, "#") || startsWith(text, "@");
                Partial next = partial;
                setParameter(next.contender.parameters, parameter, marked ? text : "#" + text);
                next.label += (next.label.empty() ? "" : ",") + parameter + "=" + text;
                extended.push_back(next);
            }
        partials = extended;
    }
    std::vector<Contender> contenders;
    for (Partial& partial : partials) {
        if (!partial.label.empty())
            partial.contender.name += "[" + partial.label + "]";
        contenders.push_back(partial.contender);
    }
    return contenders;
}

std::vector<Contender> loadContenders(const Options& options) {
    const Json config = Json::load(options.configPath);
    std::vector<Contender> contenders;
    for (const auto& [name, json] : config["contenders"].obj) {
        const Json* sweep = json.find("sweep");
        for (const Contender& contender : expandSweep(readContender(name, json), sweep ? *sweep : Json()))
            if (options.only.empty() || containsAny(contender.name, options.only))
                contenders.push_back(contender);
    }
    return contenders;
}

// Python's str.format for one float field: "{}", "{:.2f}", "#{:+.2f} dB", "{:g}" ...
std::string pythonFormat(const std::string& format, double value) {
    const size_t open = format.find('{'), close = format.find('}', open);
    if (open == std::string::npos || close == std::string::npos)
        return format;
    std::string spec = format.substr(open + 1, close - open - 1);
    std::string number;
    if (spec.empty()) {
        number = shortestNumber(value);
    } else {
        if (!std::isalpha(static_cast<unsigned char>(spec.back())))
            spec += 'g';
        if (spec[0] != ':' || !std::strchr("fgeFGE", spec.back()))
            throw std::runtime_error("unsupported drive_fmt " + format);
        number = formatted(("%" + spec.substr(1)).c_str(), value);
    }
    return format.substr(0, open) + number + format.substr(close + 1);
}

// ---- rendering ----

juce::AudioBuffer<float> toBuffer(const Stereo& audio) {
    juce::AudioBuffer<float> buffer(2, static_cast<int>(audio.frames()));
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < buffer.getNumSamples(); ++i)
            buffer.setSample(ch, i, static_cast<float>(audio.channel(ch)[i]));
    return buffer;
}

Stereo toStereo(const juce::AudioBuffer<float>& buffer) {
    Stereo audio(buffer.getNumSamples());
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < buffer.getNumSamples(); ++i)
            audio.channel(ch)[i] = buffer.getSample(ch, i);
    return audio;
}

// A fresh instance per render, so no state carries over.
Stereo renderPlugin(oslhost::PluginFile& file, const Stereo& audio, const Parameters& parameters) {
    const auto plugin = file.create(kCorpusRate);
    for (const auto& [name, value] : parameters)
        oslhost::setParameter(*plugin, name, value);
    return toStereo(oslhost::render(*plugin, toBuffer(audio), kCorpusRate));
}

// How many samples `output` is behind `input` (-maxLag..maxLag): the peak of their cross-correlation, summed
// over both channels.
int64_t measureLag(const Stereo& output, const Stereo& input, int64_t maxLag) {
    size_t size = 1;
    while (size < static_cast<size_t>(output.frames() + input.frames()))
        size <<= 1;
    const auto transform = [size](const Signal& signal) {
        std::vector<Complex> bins(size);
        std::copy(signal.begin(), signal.end(), bins.begin());
        fftRadix2(bins);
        return bins;
    };
    std::vector<Complex> correlation(size);
    for (int ch = 0; ch < 2; ++ch) {
        const std::vector<Complex> outputBins = transform(output.channel(ch)), inputBins = transform(input.channel(ch));
        for (size_t k = 0; k < size; ++k)
            correlation[k] += outputBins[k] * std::conj(inputBins[k]);
    }
    fftRadix2(correlation, true);

    const int64_t length = static_cast<int64_t>(size);
    const auto at = [&](int64_t lag) {
        return correlation[static_cast<size_t>((lag + length) % length)].real();
    };
    int64_t best = -maxLag;
    for (int64_t lag = -maxLag; lag <= maxLag; ++lag)
        if (at(lag) > at(best))
            best = lag;
    return best;
}

// Renders with silence at both ends and removes any latency the plugin did not report.
Stereo renderAligned(oslhost::PluginFile& file, const Stereo& audio, const Parameters& parameters) {
    const int64_t padding = static_cast<int64_t>(0.25 * kCorpusRate);
    Stereo padded(audio.frames() + 2 * padding);
    for (int ch = 0; ch < 2; ++ch)
        std::copy(audio.channel(ch).begin(), audio.channel(ch).end(), padded.channel(ch).begin() + padding);
    const Stereo rendered = renderPlugin(file, padded, parameters);

    const int64_t lag = measureLag(rendered, padded, padding);
    const int64_t start = std::abs(lag) < padding ? padding + lag : padding;
    Stereo aligned(audio.frames());
    for (int ch = 0; ch < 2; ++ch)
        std::copy_n(rendered.channel(ch).begin() + start, audio.frames(), aligned.channel(ch).begin());
    return aligned;
}

struct MatchedRender {
    double driveDb = 0;
    Stereo output;
    double lufs = 0;
};

// Bisects the contender's drive until the output has the target loudness.
MatchedRender renderAtLoudness(oslhost::PluginFile& file, const Contender& contender, const Stereo& audio,
                               double targetLufs) {
    constexpr int kMaxRenders = 9;
    constexpr double kToleranceLu = 0.05;
    double low = -6.0, high = 24.0;
    MatchedRender result;
    for (int attempt = 0; attempt < kMaxRenders; ++attempt) {
        result.driveDb = 0.5 * (low + high);
        Parameters parameters = contender.parameters;
        const double drive = contender.driveOffset + result.driveDb * contender.driveScale;
        setParameter(parameters, contender.drive, pythonFormat(contender.driveFormat, drive));
        result.output = renderAligned(file, audio, parameters);
        result.lufs = integratedLufs(result.output, kCorpusRate);
        if (std::abs(result.lufs - targetLufs) < kToleranceLu)
            break;
        (result.lufs < targetLufs ? low : high) = result.driveDb;
    }
    return result;
}

// ---- black-box measurements ----

// RMS over 1 ms around each sample.
Signal slidingRms(const Signal& signal) {
    const int64_t width = static_cast<int64_t>(1e-3 * kCorpusRate), frames = signal.size();
    Signal energy(frames + 1);  // of the first i samples
    for (int64_t i = 0; i < frames; ++i)
        energy[i + 1] = energy[i] + signal[i] * signal[i];
    Signal rms(frames);
    for (int64_t i = 0; i < frames; ++i) {
        const int64_t begin = std::max<int64_t>(0, i - width / 2), end = std::min(frames, i + (width - 1) / 2 + 1);
        rms[i] = std::sqrt(std::max(0.0, energy[end] - energy[begin]) / static_cast<double>(width)) + 1e-9;
    }
    return rms;
}

// Gain reduction per channel (dB) from the ratio of short RMS levels.
Stereo estimateReduction(const Stereo& input, const Stereo& output) {
    Stereo reduction(input.frames());
    for (int ch = 0; ch < 2; ++ch) {
        const Signal in = slidingRms(input.channel(ch)), out = slidingRms(output.channel(ch));
        for (int64_t i = 0; i < input.frames(); ++i)
            if (in[i] >= 1e-4)
                reduction.channel(ch)[i] = std::clamp(levelDb(in[i]) - levelDb(out[i]), 0.0, 40.0);
    }
    return reduction;
}

// In the order of the report. *Est: estimated from input and output.
struct Measurements {
    double driveDb, lufs, truePeak4x, truePeak16x, peakToLoudness, punch, imageWanderEst, modulationLowEst,
        modulationHighEst;

    std::vector<double> values() const {
        return {driveDb, lufs,           truePeak4x,       truePeak16x,      peakToLoudness,
                punch,   imageWanderEst, modulationLowEst, modulationHighEst};
    }
};
const std::vector<std::string> kMeasurementNames = {"drive_db", "lufs_out",         "tp4",         "tp16",       "plr",
                                                    "punch",    "image_wander_est", "gmod_lf_est", "gmod_hf_est"};

Measurements measureRender(const CorpusItem& item, const MatchedRender& render) {
    Stereo input = item.audio;
    input.scale(dbToGain(render.driveDb));
    const Stereo& output = render.output;
    const Stereo reduction = estimateReduction(input, output);
    std::vector<double> larger;
    for (int64_t i = 0; i < reduction.frames(); ++i)
        larger.push_back(std::max(reduction.left[i], reduction.right[i]));
    const GainModulation modulation = gainModulation(larger, kCorpusRate);

    Measurements m;
    m.driveDb = render.driveDb;
    m.lufs = render.lufs;
    m.truePeak4x = truePeakDb(output);
    m.truePeak16x = truePeakRefDb(output);
    m.peakToLoudness = m.truePeak4x - m.lufs;
    m.punch = punch(input, output, kCorpusRate, item.onsets ? *item.onsets : detectOnsets(input, kCorpusRate));
    m.imageWanderEst = imageWander(reduction);
    m.modulationLowEst = modulation.lowDb;
    m.modulationHighEst = modulation.highDb;
    return m;
}

// ---- report ----

struct Result {
    std::string contender, signal;
    Measurements measurements;
    bool matched;  // reached the target loudness
};

void writeCsv(const std::string& path, const std::vector<Result>& results) {
    std::ofstream file(path);
    if (results.empty())
        return;
    for (const std::string& name : kMeasurementNames)
        file << name << ",";
    file << "contender,signal,matched\n";
    for (const Result& result : results) {
        for (const double value : result.measurements.values())
            file << shortestNumber(value) << ",";
        file << csvField(result.contender) << "," << csvField(result.signal) << ","
             << (result.matched ? "True" : "False") << "\n";
    }
}

// Means per contender in alphabetical order, then the worst 16x true peak and the share of matched files.
std::string summaryTable(const std::vector<Result>& results) {
    std::map<std::string, std::vector<const Result*>> byContender;
    for (const Result& result : results)
        byContender[result.contender].push_back(&result);

    std::vector<std::string> columns;
    if (!results.empty())
        columns = kMeasurementNames;
    columns.insert(columns.end(), {"matched", "tp16_worst", "matched_pct"});
    std::vector<TableRow> rows;
    for (const auto& [contender, contenderResults] : byContender) {
        const double count = static_cast<double>(contenderResults.size());
        std::vector<double> means(kMeasurementNames.size(), 0.0);
        double matched = 0, worstPeak = -std::numeric_limits<double>::infinity();
        for (const Result* result : contenderResults) {
            const std::vector<double> values = result->measurements.values();
            for (size_t j = 0; j < values.size(); ++j)
                means[j] += values[j];
            matched += result->matched ? 1.0 : 0.0;
            worstPeak = std::max(worstPeak, result->measurements.truePeak16x);
        }
        for (double& mean : means)
            mean /= count;
        means.insert(means.end(), {matched / count, worstPeak, 100 * (matched / count)});
        rows.push_back({contender, means});
    }
    return markdownTable("contender", columns, rows);
}

void writeReport(const Options& options, const std::vector<Result>& results) {
    writeCsv(options.outputDir + "/shootout.csv", results);
    const std::string table = summaryTable(results);
    std::ofstream file(options.outputDir + "/shootout.md");
    file << "Matched to " << shortestNumber(options.targetLufs)
         << " LUFS-I. *_est metrics are black-box estimates from input/output.\n\n"
         << table;
    const char* folder = options.outputDir.c_str();
    std::printf("%s\n\nrenders: %s/renders\nlisten:  listening/listen.py \"%s\"\n", table.c_str(), folder, folder);
}

// ---- the shootout ----

std::vector<CorpusItem> loadSignals(const Options& options) {
    std::vector<CorpusItem> items;
    if (!options.corpus.empty())
        items = loadFiles(options.corpus, "real");
    else
        for (CorpusItem& item : loadFixtures(options.fixturesDir))
            if (startsWith(item.name, "mix_"))
                items.push_back(std::move(item));
    normalise(items);
    return items;
}

std::string safeFileName(const std::string& name) {
    std::string safe;
    for (const char c : name)
        safe += std::isalnum(static_cast<unsigned char>(c)) || std::strchr("-_.=,", c) ? c : '_';
    return safe;
}

void writeSignal(const std::string& folder, const std::string& name, const Stereo& audio, int bits = 32) {
    std::filesystem::create_directories(folder);
    writeStereo(folder + "/" + name + ".wav", audio, kCorpusRate, bits);
}

Result runContender(oslhost::PluginFile& file, const Contender& contender, const CorpusItem& item,
                    const Options& options) {
    const MatchedRender render = renderAtLoudness(file, contender, item.audio, options.targetLufs);
    const std::string safeName = safeFileName(contender.name);
    writeSignal(options.outputDir + "/renders/" + safeName, item.name, render.output);
    writeSignal(options.outputDir + "/prints", item.name + "__" + safeName, render.output, options.printBits);

    Result result{contender.name, item.name, measureRender(item, render),
                  std::abs(render.lufs - options.targetLufs) < 0.25};
    if (!result.matched)
        std::printf(
            "  WARNING %s on %s: reached %.2f LUFS, not %s (drive range exhausted). "
            "Not a fair loudness match: compare it separately.\n",
            contender.name.c_str(), item.name.c_str(), render.lufs, shortestNumber(options.targetLufs).c_str());
    std::printf("  %-24s %-14s drive %+6.2f dB  LUFS %6.2f  TP %+.2f/%+.2f\n", item.name.c_str(),
                contender.name.c_str(), render.driveDb, render.lufs, result.measurements.truePeak4x,
                result.measurements.truePeak16x);
    std::fflush(stdout);
    return result;
}

int runShootout(const Options& options) {
    const std::vector<Contender> contenders = loadContenders(options);
    std::map<std::string, std::unique_ptr<oslhost::PluginFile>> plugins;
    for (const Contender& contender : contenders)
        if (!plugins.count(contender.plugin))
            plugins[contender.plugin] = std::make_unique<oslhost::PluginFile>(contender.plugin);

    std::vector<Result> results;
    for (const CorpusItem& item : loadSignals(options)) {
        writeSignal(options.outputDir + "/inputs", item.name, item.audio);
        Stereo reference = item.audio;  // the unlimited input at the same loudness
        reference.scale(dbToGain(options.targetLufs - integratedLufs(item.audio, kCorpusRate)));
        writeSignal(options.outputDir + "/renders/_reference", item.name, reference);
        for (const Contender& contender : contenders)
            results.push_back(runContender(*plugins[contender.plugin], contender, item, options));
    }
    std::filesystem::create_directories(options.outputDir);
    writeReport(options, results);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    const juce::ScopedJuceInitialiser_GUI juceInitialiser;
    if (argc < 2) {
        std::fprintf(stderr,
                     "usage: osl_shootout config.json [--corpus globs...] [--target -9] [--out dir] [--subtype "
                     "PCM_24] [--only names...] [--fixtures dir]\n");
        return 1;
    }
    return runTool([&] { return runShootout(parseOptions(argc, argv)); });
}
