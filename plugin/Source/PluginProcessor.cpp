#include "PluginProcessor.h"

#include "PluginEditor.h"

namespace ids {
static const juce::String gain = "input_gain", ceiling = "ceiling", character = "character", link = "link",
                          smoother = "dev_smoother", release = "dev_release", window = "dev_window";
}
static const juce::StringArray kLink{"Auto", "Dual Mono", "Full"};
static const juce::StringArray kSmoother{"Cascade 3 (C2)", "Cascade 2 (C1)", "Smoothstep", "Slew/Jerk"};
static const char* kSmootherIds[] = {"cascade", "cascade", "smoothstep", "slew_jerk"};
static const juce::StringArray kRelease{"One-pole", "Dual", "Crest"};
static const char* kReleaseIds[] = {"one_pole", "dual", "crest"};
static const juce::StringArray kWindow{"LF tracked", "None", "Fixed"};
static const char* kWindowIds[] = {"lf_tracked", "none", "fixed"};

juce::AudioProcessorValueTreeState::ParameterLayout ZLLimiterProcessor::createLayout() {
    using namespace juce;
    std::vector<std::unique_ptr<RangedAudioParameter>> p;
    p.push_back(std::make_unique<AudioParameterFloat>(ParameterID{ids::gain, 1}, "Input", NormalisableRange<float>(-12.f, 24.f, 0.01f), 0.f,
                                                      AudioParameterFloatAttributes().withLabel("dB")));
    p.push_back(std::make_unique<AudioParameterFloat>(ParameterID{ids::ceiling, 1}, "Ceiling", NormalisableRange<float>(-3.f, 0.f, 0.01f), -0.6f,
                                                      AudioParameterFloatAttributes().withLabel("dBTP")));
    p.push_back(std::make_unique<AudioParameterFloat>(ParameterID{ids::character, 1}, "Character", NormalisableRange<float>(0.f, 100.f, 0.1f), 50.f,
                                                      AudioParameterFloatAttributes().withLabel("%")));
    p.push_back(std::make_unique<AudioParameterChoice>(ParameterID{ids::link, 1}, "Stereo Link", kLink, 0));
    // Development A/B switches (not automatable; changing them rebuilds the engine off-thread)
    auto dev = AudioParameterChoiceAttributes().withAutomatable(false);
    p.push_back(std::make_unique<AudioParameterChoice>(ParameterID{ids::smoother, 1}, "Dev: Smoother", kSmoother, 0, dev));
    p.push_back(std::make_unique<AudioParameterChoice>(ParameterID{ids::release, 1}, "Dev: Release", kRelease, 0, dev));
    p.push_back(std::make_unique<AudioParameterChoice>(ParameterID{ids::window, 1}, "Dev: Window", kWindow, 0, dev));
    return {p.begin(), p.end()};
}

ZLLimiterProcessor::ZLLimiterProcessor()
    : AudioProcessor(BusesProperties().withInput("Input", juce::AudioChannelSet::stereo(), true)
                                      .withOutput("Output", juce::AudioChannelSet::stereo(), true)),
      apvts(*this, nullptr, "ZL", createLayout()) {
    for (auto* id : {&ids::smoother, &ids::release, &ids::window}) apvts.addParameterListener(*id, this);
    startTimerHz(4);   // message-thread garbage collection of retired engines
}

void ZLLimiterProcessor::timerCallback() { delete retired_.exchange(nullptr, std::memory_order_acq_rel); }

ZLLimiterProcessor::~ZLLimiterProcessor() {
    stopTimer();
    for (auto* id : {&ids::smoother, &ids::release, &ids::window}) apvts.removeParameterListener(*id, this);
    delete pending_.exchange(nullptr);
    delete retired_.exchange(nullptr);
}

bool ZLLimiterProcessor::isBusesLayoutSupported(const BusesLayout& l) const {
    auto out = l.getMainOutputChannelSet();
    return (out == juce::AudioChannelSet::stereo() || out == juce::AudioChannelSet::mono()) && out == l.getMainInputChannelSet();
}

zl::Config ZLLimiterProcessor::buildConfig() const {
    zl::Config c;
    auto choice = [&](const juce::String& id) { return static_cast<int>(apvts.getRawParameterValue(id)->load()); };
    c.detector = {"peak", {}};
    c.linker = {"correlation", {{"min", 0.5}, {"max", 1.0}}};   // keys primed -> live link changes are RT-safe
    int sm = choice(ids::smoother);
    c.smoother = {kSmootherIds[sm], {}};
    if (sm <= 1) c.smoother.v["order"] = sm == 0 ? 3 : 2;
    c.release = {kReleaseIds[choice(ids::release)], {}};
    c.window = {kWindowIds[choice(ids::window)], {}};
    c.tp = {"lookahead_hann", {}};
    c.character = apvts.getRawParameterValue(ids::character)->load() / 100.0;
    c.inputGainDb = apvts.getRawParameterValue(ids::gain)->load();
    c.ceilingDb = apvts.getRawParameterValue(ids::ceiling)->load();
    return c;
}

void ZLLimiterProcessor::prepareToPlay(double sampleRate, int samplesPerBlock) {
    fs_ = sampleRate; maxBlock_ = std::max(16, samplesPerBlock);
    delete pending_.exchange(nullptr);
    active_ = std::make_unique<zl::Limiter>();
    active_->prepare(fs_, maxBlock_, buildConfig());
    lastChar_ = -1; lastGain_ = lastCeil_ = -1000; lastLink_ = -1;
    setLatencySamples(active_->latency());    // identical for every engine variant (TP stage only)
}

void ZLLimiterProcessor::parameterChanged(const juce::String&, float) { triggerAsyncUpdate(); }

void ZLLimiterProcessor::handleAsyncUpdate() {
    delete retired_.exchange(nullptr);
    auto fresh = std::make_unique<zl::Limiter>();
    fresh->prepare(fs_, maxBlock_, buildConfig());
    delete pending_.exchange(fresh.release());   // if one was still pending, drop it
}

void ZLLimiterProcessor::applyLiveParams(zl::Limiter& lim) {
    float ch = apvts.getRawParameterValue(ids::character)->load();
    float g = apvts.getRawParameterValue(ids::gain)->load();
    float c = apvts.getRawParameterValue(ids::ceiling)->load();
    int lk = static_cast<int>(apvts.getRawParameterValue(ids::link)->load());
    if (g != lastGain_) { lim.setInputGainDb(g); lastGain_ = g; }
    if (c != lastCeil_) { lim.setCeilingDb(c); lastCeil_ = c; }
    if (lk != lastLink_) {
        double mn = lk == 0 ? 0.5 : (lk == 1 ? 0.0 : 1.0), mx = lk == 1 ? 0.0 : 1.0;
        lim.setSlotParam("linker", "min", mn); lim.setSlotParam("linker", "max", mx); lastLink_ = lk;
    }
    if (ch != lastChar_) { lim.setCharacter(ch / 100.0); lastChar_ = ch; }
}

void ZLLimiterProcessor::processBlock(juce::AudioBuffer<float>& buf, juce::MidiBuffer&) {
    juce::ScopedNoDenormals noDenormals;
    // pick up a rebuilt engine only when the retired slot is free: the audio thread never frees
    if (retired_.load(std::memory_order_acquire) == nullptr)
        if (auto* p = pending_.exchange(nullptr)) {
            retired_.store(active_.release(), std::memory_order_release);
            active_.reset(p);
            lastChar_ = -1; lastGain_ = lastCeil_ = -1000; lastLink_ = -1;
        }
    if (!active_) return;
    applyLiveParams(*active_);
    const int n = buf.getNumSamples();
    float* L = buf.getWritePointer(0);
    float* R = buf.getNumChannels() > 1 ? buf.getWritePointer(1) : L;
    for (int s = 0; s < n; s += maxBlock_) active_->process(L + s, R + s, std::min(maxBlock_, n - s));

    meterGrDb.store(static_cast<float>(active_->maxGr()));
    meterTpGrDb.store(static_cast<float>(active_->maxTpGr()));
    float pk = buf.getMagnitude(0, n);
    meterOutDb.store(juce::Decibels::gainToDecibels(pk, -100.f));
    active_->resetMeters();
}

void ZLLimiterProcessor::getStateInformation(juce::MemoryBlock& dest) {
    if (auto xml = apvts.copyState().createXml()) copyXmlToBinary(*xml, dest);
}

void ZLLimiterProcessor::setStateInformation(const void* data, int size) {
    if (auto xml = getXmlFromBinary(data, size))
        if (xml->hasTagName(apvts.state.getType())) apvts.replaceState(juce::ValueTree::fromXml(*xml));
    triggerAsyncUpdate();
}

juce::AudioProcessorEditor* ZLLimiterProcessor::createEditor() { return new ZLLimiterEditor(*this); }

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new ZLLimiterProcessor(); }
