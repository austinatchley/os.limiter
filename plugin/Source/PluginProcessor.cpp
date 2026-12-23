#include "PluginProcessor.h"

#include "PluginEditor.h"

namespace ids {
static const juce::String gain = "input_gain", ceiling = "ceiling", character = "character", link = "link",
                          smoother = "dev_smoother", release = "dev_release", window = "dev_window",
                          detector = "dev_detector", tp = "dev_tp", output = "output_gain", match = "gain_match",
                          dither = "dither";
// Changing one of these rebuilds the engine.
static const juce::String* const engine[] = {&smoother, &release, &window, &detector, &tp};
}  // namespace ids

// ---- the choice parameters ----

namespace {

// The component a dev switch selects, and optionally one of its parameters.
struct EngineChoice {
    const char* label;
    const char* component;
    const char* param = nullptr;
    double value = 0;

    osl::SlotConfig slot() const {
        osl::SlotConfig config{component, {}};
        if (param)
            config.params[param] = value;
        return config;
    }
};

// Saved sessions store the index: add new choices at the end.
const std::vector<EngineChoice> kSmoothers{{"Cascade 3 (C2)", "cascade", "order", 3},
                                           {"Cascade 2 (C1)", "cascade", "order", 2},
                                           {"Smoothstep", "smoothstep"},
                                           {"Slew/Jerk", "slew_jerk"}};
const std::vector<EngineChoice> kReleases{{"One-pole", "one_pole"}, {"Dual", "dual"}, {"Crest", "crest"}};
const std::vector<EngineChoice> kWindows{{"LF tracked", "lf_tracked"},
                                         {"None", "none"},
                                         {"Fixed", "fixed"},
                                         {"LF + LF path", "lf_tracked", "lf_path", 1}};  // issue #21
// Listening options for issue #9. Both change the plugin's latency (reported to the host on rebuild):
// true_peak adds 10 samples (45 at 48 kHz), softclip_os 20 (55).
const std::vector<EngineChoice> kDetectors{{"Bass-aware", "bass_aware"}, {"True peak", "true_peak"}};
const std::vector<EngineChoice> kTruePeakStages{{"Lookahead Hann", "lookahead_hann"}, {"Soft clip OS", "softclip_os"}};

juce::StringArray labels(const std::vector<EngineChoice>& choices) {
    juce::StringArray out;
    for (const auto& choice : choices)
        out.add(choice.label);
    return out;
}

// Range of the correlation linker's amount for each Stereo Link choice.
struct LinkRange {
    const char* label;
    double min, max;
};
constexpr LinkRange kLinkRanges[] = {{"Auto", 0.5, 1.0}, {"Dual Mono", 0.0, 0.0}, {"Full", 1.0, 1.0}};

// Bit depth for each Dither choice.
struct DitherChoice {
    const char* label;
    int bits;
};
constexpr DitherChoice kDithers[] = {{"Off", osl::Dither::kOff}, {"24-bit", 24}, {"16-bit", 16}};

}  // namespace

juce::AudioProcessorValueTreeState::ParameterLayout OsLimiterProcessor::createLayout() {
    using namespace juce;
    AudioProcessorValueTreeState::ParameterLayout layout;
    const auto addFloat = [&](const ParameterID& id, const char* name, NormalisableRange<float> range, float initial,
                              const char* unit, std::function<String(float)> toText) {
        const auto attributes = AudioParameterFloatAttributes().withLabel(unit).withStringFromValueFunction(
            [toText](float value, int) { return toText(value); });
        layout.add(std::make_unique<AudioParameterFloat>(id, name, range, initial, attributes));
    };
    // Development A/B switches (not automatable; changing them rebuilds the engine off-thread)
    const auto addSwitch = [&](const String& id, const char* name, const std::vector<EngineChoice>& choices) {
        layout.add(std::make_unique<AudioParameterChoice>(ParameterID{id, 1}, name, labels(choices), 0,
                                                          AudioParameterChoiceAttributes().withAutomatable(false)));
    };

    addFloat({ids::gain, 1}, "Input", {-12.f, 24.f, 0.01f}, 0.f, "dB",
             [](float v) { return (v > 0 ? "+" : "") + String(v, 1) + " dB"; });
    addFloat({ids::ceiling, 1}, "Ceiling", {-3.f, 0.f, 0.01f}, -0.6f, "dBTP",
             [](float v) { return String(v, 2) + " dBTP"; });
    addFloat({ids::character, 1}, "Character", {0.f, 100.f, 0.1f}, 50.f, "%",
             [](float v) { return String(roundToInt(v)) + " %"; });
    StringArray links;
    for (const auto& range : kLinkRanges)
        links.add(range.label);
    layout.add(std::make_unique<AudioParameterChoice>(ParameterID{ids::link, 1}, "Stereo Link", links, 0));
    addSwitch(ids::smoother, "Dev: Smoother", kSmoothers);
    addSwitch(ids::release, "Dev: Release", kReleases);
    addSwitch(ids::window, "Dev: Window", kWindows);
    addSwitch(ids::detector, "Dev: Detector", kDetectors);
    addSwitch(ids::tp, "Dev: TP Stage", kTruePeakStages);
    // Added after 0.2.0: kept last so the index of every older parameter stays the same for hosts that use it.
    addFloat({ids::output, 2}, "Output", {-24.f, 0.f, 0.01f}, 0.f, "dB", [](float v) { return String(v, 1) + " dB"; });
    layout.add(std::make_unique<AudioParameterBool>(ParameterID{ids::match, 2}, "Gain Match", false));
    StringArray dithers;
    for (const auto& choice : kDithers)
        dithers.add(choice.label);
    layout.add(std::make_unique<AudioParameterChoice>(ParameterID{ids::dither, 3}, "Dither", dithers, 0,
                                                      AudioParameterChoiceAttributes().withAutomatable(false)));
    return layout;
}

OsLimiterProcessor::OsLimiterProcessor()
    : AudioProcessor(BusesProperties()
                         .withInput("Input", juce::AudioChannelSet::stereo(), true)
                         .withOutput("Output", juce::AudioChannelSet::stereo(), true)),
      // "ZL" is the saved-state tag: changing it breaks existing DAW sessions.
      apvts(*this, nullptr, "ZL", createLayout()) {
    for (const auto* id : ids::engine)
        apvts.addParameterListener(*id, this);
    startTimerHz(4);  // message-thread garbage collection of retired engines
}

OsLimiterProcessor::~OsLimiterProcessor() {
    stopTimer();
    for (const auto* id : ids::engine)
        apvts.removeParameterListener(*id, this);
    delete pending_.exchange(nullptr);
    delete retired_.exchange(nullptr);
}

bool OsLimiterProcessor::isBusesLayoutSupported(const BusesLayout& layout) const {
    const auto out = layout.getMainOutputChannelSet();
    return (out == juce::AudioChannelSet::stereo() || out == juce::AudioChannelSet::mono()) &&
           out == layout.getMainInputChannelSet();
}

// ---- engine (message thread) ----

osl::Config OsLimiterProcessor::buildConfig() const {
    const auto chosen = [this](const juce::String& id, const std::vector<EngineChoice>& choices) {
        return choices[static_cast<size_t>(parameter(id))].slot();
    };
    osl::Config config;
    config.detector = chosen(ids::detector, kDetectors);
    config.linker = {"correlation", {{"min", 0.5}, {"max", 1.0}}};  // set here -> live link changes are RT-safe
    config.window = chosen(ids::window, kWindows);
    config.release = chosen(ids::release, kReleases);
    config.smoother = chosen(ids::smoother, kSmoothers);
    config.tp = chosen(ids::tp, kTruePeakStages);
    config.character = parameter(ids::character) / 100.0;
    config.inputGainDb = parameter(ids::gain);
    config.ceilingDb = parameter(ids::ceiling);
    return config;
}

void OsLimiterProcessor::prepareToPlay(double sampleRate, int samplesPerBlock) {
    sampleRate_ = sampleRate;
    maxBlock_ = std::max(16, samplesPerBlock);
    delete pending_.exchange(nullptr);
    active_ = std::make_unique<osl::Limiter>();
    active_->prepare(sampleRate_, maxBlock_, buildConfig());
    live_ = {};
    setLatencySamples(active_->latency());
    outputStage_.prepare(sampleRate_);
    dither_.reset();
    loudness_.prepare(sampleRate_);
    truePeak_.prepare(sampleRate_);
}

void OsLimiterProcessor::parameterChanged(const juce::String&, float) {
    triggerAsyncUpdate();
}

void OsLimiterProcessor::handleAsyncUpdate() {
    delete retired_.exchange(nullptr);
    auto fresh = std::make_unique<osl::Limiter>();
    fresh->prepare(sampleRate_, maxBlock_, buildConfig());
    const int latency = fresh->latency();
    delete pending_.exchange(fresh.release());  // if one was still pending, drop it
    if (latency != getLatencySamples())
        setLatencySamples(latency);  // dev detector/TP switches change it
}

void OsLimiterProcessor::timerCallback() {
    delete retired_.exchange(nullptr, std::memory_order_acq_rel);
}

// ---- audio thread ----

void OsLimiterProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) {
    juce::ScopedNoDenormals noDenormals;
    adoptPendingEngine();
    if (!active_)
        return;
    applyLiveParams();
    const int frames = buffer.getNumSamples();
    float* left = buffer.getWritePointer(0);
    float* right = buffer.getNumChannels() > 1 ? buffer.getWritePointer(1) : left;

    meterInput(buffer);
    for (int start = 0; start < frames; start += maxBlock_)
        active_->process(left + start, right + start, std::min(maxBlock_, frames - start));
    meterLimiter(left, right, frames);
    applyOutputStage(left, right, frames);
    dither_.setBits(kDithers[static_cast<int>(parameter(ids::dither))].bits);
    dither_.process(left, right, frames);  // last: any change after it would undo it
}

// Picks up a rebuilt engine only when the retired slot is free: the audio thread never frees.
void OsLimiterProcessor::adoptPendingEngine() {
    if (retired_.load(std::memory_order_acquire) != nullptr)
        return;
    if (auto* fresh = pending_.exchange(nullptr)) {
        retired_.store(active_.release(), std::memory_order_release);
        active_.reset(fresh);
        live_ = {};
    }
}

void OsLimiterProcessor::applyLiveParams() {
    // True if the parameter differs from what the engine has (always while that is NaN), and stores it.
    const auto changed = [this](const juce::String& id, float& current) {
        const float value = parameter(id);
        const bool differs = !(value == current);
        current = value;
        return differs;
    };
    if (changed(ids::gain, live_.inputDb))
        active_->setInputGainDb(live_.inputDb);
    if (changed(ids::ceiling, live_.ceilingDb))
        active_->setCeilingDb(live_.ceilingDb);
    if (changed(ids::link, live_.link)) {
        const LinkRange& range = kLinkRanges[static_cast<int>(live_.link)];
        active_->setSlotParam("linker", "min", range.min);
        active_->setSlotParam("linker", "max", range.max);
    }
    if (changed(ids::character, live_.character))
        active_->setCharacter(live_.character / 100.0);
}

// Sample peak after the input gain (what the limiter is actually fed), and the L/R correlation.
void OsLimiterProcessor::meterInput(const juce::AudioBuffer<float>& buffer) {
    const int frames = buffer.getNumSamples();
    const float* left = buffer.getReadPointer(0);
    const float* right = buffer.getReadPointer(buffer.getNumChannels() > 1 ? 1 : 0);
    double cross = 0, leftPower = 0, rightPower = 0;
    for (int i = 0; i < frames; ++i) {
        cross += left[i] * right[i];
        leftPower += left[i] * left[i];
        rightPower += right[i] * right[i];
    }
    inDb.hold(juce::Decibels::gainToDecibels(buffer.getMagnitude(0, frames), -100.f) + live_.inputDb);
    if (leftPower > 1e-12 && rightPower > 1e-12)
        corr.store(static_cast<float>(cross / std::sqrt(leftPower * rightPower)));
}

// What the limiter did, and its true peak: the ceiling is checked here, where the limiter enforces it.
void OsLimiterProcessor::meterLimiter(const float* left, const float* right, int frames) {
    truePeak_.resetHold();
    for (int i = 0; i < frames; ++i)
        truePeak_.push(left[i], right[i]);
    limTpDb.hold(static_cast<float>(truePeak_.heldDb()));
    grDb.hold(static_cast<float>(active_->maxGr()));
    tpGrDb.hold(static_cast<float>(active_->maxTpGr()));
    linkAmount.store(static_cast<float>(active_->lastLinkAmount()));
    windowMs.store(static_cast<float>(active_->lastWindowMs()));
    active_->resetMeters();
}

// Output and Gain Match: level only, after the limiter. Loudness and output peak are metered after them.
void OsLimiterProcessor::applyOutputStage(float* left, float* right, int frames) {
    outputStage_.setTargets(parameter(ids::output), live_.inputDb, parameter(ids::match) > 0.5f);
    const double largestGain = outputStage_.process(left, right, frames);
    outGainDb.store(static_cast<float>(osl::gainToDb(outputStage_.gain())));
    outTpDb.hold(static_cast<float>(truePeak_.heldDb() + osl::gainToDb(largestGain)));

    if (resetLoudness.exchange(false))
        loudness_.resetIntegrated();
    for (int i = 0; i < frames; ++i)
        loudness_.push(left[i], right[i]);
    lufsM.store(static_cast<float>(loudness_.momentary()));
    lufsS.store(static_cast<float>(loudness_.shortTerm()));
    lufsI.store(static_cast<float>(loudness_.integrated()));
}

// ---- state ----

// State = the parameter tree, plus the preset name and both A/B slots as extra children. Older
// states (the bare parameter tree) load unchanged.
void OsLimiterProcessor::getStateInformation(juce::MemoryBlock& dest) {
    auto live = apvts.copyState();
    auto root = live.createCopy();
    root.setProperty("preset", presets.isModified() ? juce::String() : presets.currentName(), nullptr);
    root.appendChild(ab.toTree(live), nullptr);
    if (auto xml = root.createXml())
        copyXmlToBinary(*xml, dest);
}

void OsLimiterProcessor::setStateInformation(const void* data, int size) {
    if (auto xml = getXmlFromBinary(data, size))
        if (xml->hasTagName(apvts.state.getType())) {
            auto root = juce::ValueTree::fromXml(*xml);
            auto abTree = root.getChildWithName("AB");
            if (abTree.isValid()) {
                ab.fromTree(abTree.createCopy());
                root.removeChild(abTree, nullptr);
            }
            auto name = root.getProperty("preset").toString();
            root.removeProperty("preset", nullptr);
            apvts.replaceState(root);
            presets.setCurrentByName(name);
        }
    triggerAsyncUpdate();
}

juce::AudioProcessorEditor* OsLimiterProcessor::createEditor() {
    return new OsLimiterEditor(*this);
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() {
    return new OsLimiterProcessor();
}
