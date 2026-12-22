// osl_plugin_selftest: presets, A/B compare and state round-trips on the real processor.
#include "../Source/PluginProcessor.h"

static int fails = 0;
#define CHECK(c)                                                     \
    do {                                                             \
        if (!(c)) {                                                  \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); \
            ++fails;                                                 \
        }                                                            \
    } while (0)

static float val(OsLimiterProcessor& p, const char* id) {
    auto* r = p.apvts.getParameter(id);
    return r->convertFrom0to1(r->getValue());
}
static void set(OsLimiterProcessor& p, const char* id, float v) {
    auto* r = p.apvts.getParameter(id);
    r->setValueNotifyingHost(r->convertTo0to1(v));
}

// Renders 1 s of a loud two-tone signal (48 kHz) with the processor's current settings.
static juce::AudioBuffer<float> renderLoud(OsLimiterProcessor& p, int channels = 2, int switchAt = -1,
                                           std::function<void()> onSwitch = {}) {
    p.enableAllBuses();
    p.setPlayConfigDetails(channels, channels, 48000, 480);
    p.prepareToPlay(48000, 480);
    juce::AudioBuffer<float> out(channels, 48000), b(channels, 480);
    juce::MidiBuffer midi;
    for (int s = 0; s < 48000; s += 480) {
        if (s == switchAt)
            onSwitch();
        for (int c = 0; c < channels; ++c)
            for (int i = 0; i < 480; ++i) {
                const double t = (s + i) / 48000.0;
                b.setSample(c, i,
                            (float)(0.5 * std::sin(2 * juce::MathConstants<double>::pi * 60 * t) +
                                    (0.3 + 0.1 * c) * std::sin(2 * juce::MathConstants<double>::pi * 1900 * t)));
            }
        p.processBlock(b, midi);
        for (int c = 0; c < channels; ++c)
            out.copyFrom(c, s, b, c, 0, 480);
    }
    return out;
}
// Largest |a * gain - b|
static double worstDiff(const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b, double gain) {
    double w = 0;
    for (int c = 0; c < a.getNumChannels(); ++c)
        for (int i = 0; i < a.getNumSamples(); ++i)
            w = std::max(w, std::abs(a.getSample(c, i) * gain - b.getSample(c, i)));
    return w;
}

static void testOutputStage() {
    auto db = [](double d) {
        return std::pow(10.0, d / 20.0);
    };
    for (int ch : {2, 1}) {
        OsLimiterProcessor p;
        set(p, "input_gain", 8.f);
        const auto ref = renderLoud(p, ch);

        // Output and Gain Match scale the limited signal and change nothing else
        set(p, "output_gain", -10.f);
        p.limTpDb.take();
        p.outTpDb.take();
        CHECK(worstDiff(ref, renderLoud(p, ch), db(-10)) < 1e-6);
        const float lim = p.limTpDb.take(), out = p.outTpDb.take();
        CHECK(lim > -1.5f && lim < -0.55f);         // ceiling check still sees the limiter
        CHECK(std::abs(lim - 10.f - out) < 0.01f);  // output meter reads after Output
        CHECK(std::abs(p.outGainDb.load() + 10.f) < 0.01f);
        set(p, "output_gain", 0.f);
        set(p, "gain_match", 1.f);
        CHECK(worstDiff(ref, renderLoud(p, ch), db(-8)) < 1e-6);
        set(p, "output_gain", -3.f);
        CHECK(worstDiff(ref, renderLoud(p, ch), db(-11)) < 1e-6);
        // back to the defaults: bit-identical
        set(p, "output_gain", 0.f);
        set(p, "gain_match", 0.f);
        CHECK(worstDiff(ref, renderLoud(p, ch), 1.0) == 0.0);

        // Gain Match never boosts: with Input turned down it does nothing
        set(p, "input_gain", -6.f);
        const auto low = renderLoud(p, ch);
        set(p, "gain_match", 1.f);
        CHECK(worstDiff(low, renderLoud(p, ch), 1.0) == 0.0);
    }
    {  // a big Input jump with Gain Match on: no level bump above the unlimited input's peak
        OsLimiterProcessor p;
        set(p, "input_gain", 0.f);
        set(p, "gain_match", 1.f);
        const auto y = renderLoud(p, 2, 24000, [&] { set(p, "input_gain", 18.f); });
        CHECK(y.getMagnitude(0, 24000) > 0.5f);
        CHECK(y.getMagnitude(24000, 24000) <= y.getMagnitude(0, 24000) * 1.06f);
    }
    {  // presets leave both alone; they are saved with the session, and older sessions get the defaults
        OsLimiterProcessor p;
        set(p, "output_gain", -7.f);
        set(p, "gain_match", 1.f);
        p.presets.load(2);
        CHECK(std::abs(val(p, "output_gain") + 7.f) < 0.01f && val(p, "gain_match") > 0.5f);
        juce::MemoryBlock mb;
        p.getStateInformation(mb);
        OsLimiterProcessor q;
        q.setStateInformation(mb.getData(), (int)mb.getSize());
        CHECK(std::abs(val(q, "output_gain") + 7.f) < 0.01f && val(q, "gain_match") > 0.5f);

        p.ab.select(1);
        auto old = p.apvts.copyState();
        auto strip = [](juce::ValueTree t) {
            for (auto* id : {"output_gain", "gain_match"})
                t.removeChild(t.getChildWithProperty("id", id), nullptr);
        };
        strip(old);
        auto ab = p.ab.toTree(old);
        for (auto slot : ab)
            strip(slot);
        old.appendChild(ab, nullptr);
        juce::MemoryBlock ob;
        if (auto x = old.createXml())
            juce::AudioProcessor::copyXmlToBinary(*x, ob);
        q.setStateInformation(ob.getData(), (int)ob.getSize());
        CHECK(std::abs(val(q, "output_gain")) < 1e-4f && val(q, "gain_match") < 0.5f);
        set(q, "output_gain", -5.f);
        q.ab.select(0);  // a slot saved without the parameter
        CHECK(std::abs(val(q, "output_gain")) < 1e-4f);
    }
}

int main() {
    juce::ScopedJuceInitialiser_GUI gui;
    auto tmp = juce::File::createTempFile("oslpresets");
    tmp.createDirectory();
    {
        OsLimiterProcessor p;
        p.presets.setUserDirForTests(tmp);
        p.prepareToPlay(48000, 512);

        // factory presets: values land, input gain untouched, host program API agrees
        set(p, "input_gain", 5.f);
        int punchy = -1;
        for (int i = 0; i < p.getNumPrograms(); ++i)
            if (p.getProgramName(i) == "Punchy")
                punchy = i;
        CHECK(punchy > 0);
        p.setCurrentProgram(punchy);
        CHECK(std::abs(val(p, "character") - 20.f) < 0.11f);
        CHECK(std::abs(val(p, "input_gain") - 5.f) < 0.01f);
        CHECK(p.getCurrentProgram() == punchy);
        CHECK(!p.presets.isModified());
        set(p, "character", 33.f);
        CHECK(p.presets.isModified());

        // user preset save / rescan / load
        CHECK(p.presets.saveUser("My Master"));
        CHECK(tmp.getChildFile("My Master.oslpreset").existsAsFile());
        CHECK(p.presets.currentName() == "My Master" && !p.presets.isModified());
        int mine = p.presets.current();
        p.presets.load(0);
        CHECK(std::abs(val(p, "character") - 50.f) < 0.11f);
        p.presets.load(mine);
        CHECK(std::abs(val(p, "character") - 33.f) < 0.11f);

        // A/B: B starts as a copy, switching restores each side exactly (input gain included)
        CHECK(p.ab.active() == 0);
        p.ab.select(1);
        CHECK(std::abs(val(p, "character") - 33.f) < 0.11f);
        set(p, "character", 90.f);
        set(p, "link", 2.f);
        set(p, "input_gain", 1.f);
        p.ab.select(0);
        CHECK(std::abs(val(p, "character") - 33.f) < 0.11f && val(p, "link") < 0.5f &&
              std::abs(val(p, "input_gain") - 5.f) < 0.01f);
        p.ab.select(1);
        CHECK(std::abs(val(p, "character") - 90.f) < 0.11f && val(p, "link") > 1.5f &&
              std::abs(val(p, "input_gain") - 1.f) < 0.01f);
        p.ab.copyToOther();  // B -> A
        p.ab.select(0);
        CHECK(std::abs(val(p, "character") - 90.f) < 0.11f);
        set(p, "character", 10.f);

        // full state round trip, including A/B slots and the preset name
        juce::MemoryBlock mb;
        p.getStateInformation(mb);
        OsLimiterProcessor q;
        q.presets.setUserDirForTests(tmp);
        q.setStateInformation(mb.getData(), (int)mb.getSize());
        CHECK(std::abs(val(q, "character") - 10.f) < 0.11f);
        CHECK(q.ab.active() == 0);
        q.ab.select(1);
        CHECK(std::abs(val(q, "character") - 90.f) < 0.11f);

        // legacy state (bare parameter tree) still loads
        auto legacy = p.apvts.copyState();
        legacy.getChildWithProperty("id", "character").setProperty("value", 42.0, nullptr);
        juce::MemoryBlock lb;
        if (auto x = legacy.createXml())
            juce::AudioProcessor::copyXmlToBinary(*x, lb);
        OsLimiterProcessor r;
        r.setStateInformation(lb.getData(), (int)lb.getSize());
        CHECK(std::abs(val(r, "character") - 42.f) < 0.11f);

        // delete
        CHECK(p.presets.deleteUser(mine));
        CHECK(!tmp.getChildFile("My Master.oslpreset").exists());
    }
    testOutputStage();
    tmp.deleteRecursively();
    std::printf(fails ? "%d FAILED\n" : "selftest: all passed\n", fails);
    return fails ? 1 : 0;
}
