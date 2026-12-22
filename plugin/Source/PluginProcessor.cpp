#include "PluginProcessor.h"

#include "PluginEditor.h"

namespace ids {
static const juce::String gain = "input_gain", ceiling = "ceiling", character = "character", link = "link",
                          smoother = "dev_smoother", release = "dev_release", window = "dev_window",
                          detector = "dev_detector", tp = "dev_tp", output = "output_gain", match = "gain_match";
}
static const juce::StringArray kLink{"Auto", "Dual Mono", "Full"};
static const juce::StringArray kSmoother{"Cascade 3 (C2)", "Cascade 2 (C1)", "Smoothstep", "Slew/Jerk"};
static const char* kSmootherIds[] = {"cascade", "cascade", "smoothstep", "slew_jerk"};
static const juce::StringArray kRelease{"One-pole", "Dual", "Crest"};
static const char* kReleaseIds[] = {"one_pole", "dual", "crest"};
// "LF + LF path" (issue #21) is lf_tracked with window.lf_path=1. Appended last so saved sessions keep
// their index.
static const juce::StringArray kWindow{"LF tracked", "None", "Fixed", "LF + LF path"};
static const char* kWindowIds[] = {"lf_tracked", "none", "fixed", "lf_tracked"};
// Listening options for issue #9. Both change the plugin's latency (reported to the host on rebuild):
// true_peak adds 10 samples (45 at 48 kHz), softclip_os 20 (55).
static const juce::StringArray kDetector{"Bass-aware", "True peak"};
static const char* kDetectorIds[] = {"bass_aware", "true_peak"};
static const juce::StringArray kTp{"Lookahead Hann", "Soft clip OS"};
static const char* kTpIds[] = {"lookahead_hann", "softclip_os"};

juce::AudioProcessorValueTreeState::ParameterLayout OsLimiterProcessor::createLayout() {
    using namespace juce;
    std::vector<std::unique_ptr<RangedAudioParameter>> p;
    p.push_back(std::make_unique<AudioParameterFloat>(
        ParameterID{ids::gain, 1}, "Input", NormalisableRange<float>(-12.f, 24.f, 0.01f), 0.f,
        AudioParameterFloatAttributes().withLabel("dB").withStringFromValueFunction(
            [](float v, int) { return (v > 0 ? "+" : "") + String(v, 1) + " dB"; })));
    p.push_back(std::make_unique<AudioParameterFloat>(
        ParameterID{ids::ceiling, 1}, "Ceiling", NormalisableRange<float>(-3.f, 0.f, 0.01f), -0.6f,
        AudioParameterFloatAttributes().withLabel("dBTP").withStringFromValueFunction(
            [](float v, int) { return String(v, 2) + " dBTP"; })));
    p.push_back(std::make_unique<AudioParameterFloat>(
        ParameterID{ids::character, 1}, "Character", NormalisableRange<float>(0.f, 100.f, 0.1f), 50.f,
        AudioParameterFloatAttributes().withLabel("%").withStringFromValueFunction(
            [](float v, int) { return String(juce::roundToInt(v)) + " %"; })));
    p.push_back(std::make_unique<AudioParameterChoice>(ParameterID{ids::link, 1}, "Stereo Link", kLink, 0));
    // Development A/B switches (not automatable; changing them rebuilds the engine off-thread)
    auto dev = AudioParameterChoiceAttributes().withAutomatable(false);
    p.push_back(
        std::make_unique<AudioParameterChoice>(ParameterID{ids::smoother, 1}, "Dev: Smoother", kSmoother, 0, dev));
    p.push_back(std::make_unique<AudioParameterChoice>(ParameterID{ids::release, 1}, "Dev: Release", kRelease, 0, dev));
    p.push_back(std::make_unique<AudioParameterChoice>(ParameterID{ids::window, 1}, "Dev: Window", kWindow, 0, dev));
    p.push_back(
        std::make_unique<AudioParameterChoice>(ParameterID{ids::detector, 1}, "Dev: Detector", kDetector, 0, dev));
    p.push_back(std::make_unique<AudioParameterChoice>(ParameterID{ids::tp, 1}, "Dev: TP Stage", kTp, 0, dev));
    // Added after 0.2.0: kept last so the index of every older parameter stays the same for hosts that use it.
    p.push_back(std::make_unique<AudioParameterFloat>(
        ParameterID{ids::output, 2}, "Output", NormalisableRange<float>(-24.f, 0.f, 0.01f), 0.f,
        AudioParameterFloatAttributes().withLabel("dB").withStringFromValueFunction(
            [](float v, int) { return String(v, 1) + " dB"; })));
    p.push_back(std::make_unique<AudioParameterBool>(ParameterID{ids::match, 2}, "Gain Match", false));
    return {p.begin(), p.end()};
}

OsLimiterProcessor::OsLimiterProcessor()
    : AudioProcessor(BusesProperties()
                         .withInput("Input", juce::AudioChannelSet::stereo(), true)
                         .withOutput("Output", juce::AudioChannelSet::stereo(), true)),
      // "ZL" is the saved-state tag: changing it breaks existing DAW sessions.
      apvts(*this, nullptr, "ZL", createLayout()) {
    for (auto* id : {&ids::smoother, &ids::release, &ids::window, &ids::detector, &ids::tp})
        apvts.addParameterListener(*id, this);
    startTimerHz(4);  // message-thread garbage collection of retired engines
}

void OsLimiterProcessor::timerCallback() {
    delete retired_.exchange(nullptr, std::memory_order_acq_rel);
}

OsLimiterProcessor::~OsLimiterProcessor() {
    stopTimer();
    for (auto* id : {&ids::smoother, &ids::release, &ids::window, &ids::detector, &ids::tp})
        apvts.removeParameterListener(*id, this);
    delete pending_.exchange(nullptr);
    delete retired_.exchange(nullptr);
}

bool OsLimiterProcessor::isBusesLayoutSupported(const BusesLayout& l) const {
    auto out = l.getMainOutputChannelSet();
    return (out == juce::AudioChannelSet::stereo() || out == juce::AudioChannelSet::mono()) &&
           out == l.getMainInputChannelSet();
}

osl::Config OsLimiterProcessor::buildConfig() const {
    osl::Config c;
    auto choice = [&](const juce::String& id) {
        return static_cast<int>(apvts.getRawParameterValue(id)->load());
    };
    c.detector = {kDetectorIds[choice(ids::detector)], {}};
    c.linker = {"correlation", {{"min", 0.5}, {"max", 1.0}}};  // keys primed -> live link changes are RT-safe
    int sm = choice(ids::smoother);
    c.smoother = {kSmootherIds[sm], {}};
    if (sm <= 1)
        c.smoother.v["order"] = sm == 0 ? 3 : 2;
    c.release = {kReleaseIds[choice(ids::release)], {}};
    const int win = choice(ids::window);
    c.window = {kWindowIds[win], {}};
    if (win == 3)
        c.window.v["lf_path"] = 1;
    c.tp = {kTpIds[choice(ids::tp)], {}};
    c.character = apvts.getRawParameterValue(ids::character)->load() / 100.0;
    c.inputGainDb = apvts.getRawParameterValue(ids::gain)->load();
    c.ceilingDb = apvts.getRawParameterValue(ids::ceiling)->load();
    return c;
}

void OsLimiterProcessor::prepareToPlay(double sampleRate, int samplesPerBlock) {
    fs_ = sampleRate;
    maxBlock_ = std::max(16, samplesPerBlock);
    delete pending_.exchange(nullptr);
    active_ = std::make_unique<osl::Limiter>();
    active_->prepare(fs_, maxBlock_, buildConfig());
    lastChar_ = -1;
    lastGain_ = lastCeil_ = -1000;
    lastLink_ = -1;
    setLatencySamples(active_->latency());
    out_.prepare(fs_);
    loud_.prepare(fs_);
    tpMeter_.prepare(fs_);  // identical for every engine variant (TP stage only)
}

void OsLimiterProcessor::parameterChanged(const juce::String&, float) {
    triggerAsyncUpdate();
}

void OsLimiterProcessor::handleAsyncUpdate() {
    delete retired_.exchange(nullptr);
    auto fresh = std::make_unique<osl::Limiter>();
    fresh->prepare(fs_, maxBlock_, buildConfig());
    const int lat = fresh->latency();
    delete pending_.exchange(fresh.release());  // if one was still pending, drop it
    if (lat != getLatencySamples())
        setLatencySamples(lat);  // dev detector/TP switches change it
}

void OsLimiterProcessor::applyLiveParams(osl::Limiter& lim) {
    float ch = apvts.getRawParameterValue(ids::character)->load();
    float g = apvts.getRawParameterValue(ids::gain)->load();
    float c = apvts.getRawParameterValue(ids::ceiling)->load();
    int lk = static_cast<int>(apvts.getRawParameterValue(ids::link)->load());
    if (g != lastGain_) {
        lim.setInputGainDb(g);
        lastGain_ = g;
    }
    if (c != lastCeil_) {
        lim.setCeilingDb(c);
        lastCeil_ = c;
    }
    if (lk != lastLink_) {
        double mn = lk == 0 ? 0.5 : (lk == 1 ? 0.0 : 1.0), mx = lk == 1 ? 0.0 : 1.0;
        lim.setSlotParam("linker", "min", mn);
        lim.setSlotParam("linker", "max", mx);
        lastLink_ = lk;
    }
    if (ch != lastChar_) {
        lim.setCharacter(ch / 100.0);
        lastChar_ = ch;
    }
}

void OsLimiterProcessor::processBlock(juce::AudioBuffer<float>& buf, juce::MidiBuffer&) {
    juce::ScopedNoDenormals noDenormals;
    // pick up a rebuilt engine only when the retired slot is free: the audio thread never frees
    if (retired_.load(std::memory_order_acquire) == nullptr)
        if (auto* p = pending_.exchange(nullptr)) {
            retired_.store(active_.release(), std::memory_order_release);
            active_.reset(p);
            lastChar_ = -1;
            lastGain_ = lastCeil_ = -1000;
            lastLink_ = -1;
        }
    if (!active_)
        return;
    applyLiveParams(*active_);
    const int n = buf.getNumSamples();
    float* L = buf.getWritePointer(0);
    float* R = buf.getNumChannels() > 1 ? buf.getWritePointer(1) : L;

    // input meter: sample peak after the input gain (what the limiter is actually fed)
    float inPk = buf.getMagnitude(0, n);
    double sLR = 0, sLL = 0, sRR = 0;
    for (int i = 0; i < n; ++i) {
        sLR += L[i] * R[i];
        sLL += L[i] * L[i];
        sRR += R[i] * R[i];
    }
    inDb.hold(juce::Decibels::gainToDecibels(inPk, -100.f) + lastGain_);
    if (sLL > 1e-12 && sRR > 1e-12)
        corr.store(static_cast<float>(sLR / std::sqrt(sLL * sRR)));

    for (int s = 0; s < n; s += maxBlock_)
        active_->process(L + s, R + s, std::min(maxBlock_, n - s));

    if (resetLoudness.exchange(false)) {
        loud_.resetIntegrated();
        tpMeter_.resetHold();
    }
    tpMeter_.resetHold();
    for (int i = 0; i < n; ++i)
        tpMeter_.push(L[i], R[i]);

    // Output and Gain Match: level only, after the limiter. Loudness and output peak are metered after
    // them; the ceiling is checked before them, where the limiter enforces it.
    out_.setTargets(apvts.getRawParameterValue(ids::output)->load(), lastGain_,
                    apvts.getRawParameterValue(ids::match)->load() > 0.5f);
    const double topGain = out_.process(L, R, n);
    for (int i = 0; i < n; ++i)
        loud_.push(L[i], R[i]);
    outGainDb.store(static_cast<float>(20.0 * std::log10(out_.gain())));
    grDb.hold(static_cast<float>(active_->maxGr()));
    tpGrDb.hold(static_cast<float>(active_->maxTpGr()));
    limTpDb.hold(static_cast<float>(tpMeter_.heldDb()));
    outTpDb.hold(static_cast<float>(tpMeter_.heldDb() + 20.0 * std::log10(topGain)));
    lufsM.store(static_cast<float>(loud_.momentary()));
    lufsS.store(static_cast<float>(loud_.shortTerm()));
    lufsI.store(static_cast<float>(loud_.integrated()));
    linkLambda.store(static_cast<float>(active_->lastLambda()));
    windowMs.store(static_cast<float>(active_->lastWindowMs()));
    active_->resetMeters();
}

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
