// osl_plugin_selftest: presets, A/B compare and state round-trips on the real processor.
#include "../Source/PluginProcessor.h"

static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++fails; } } while (0)

static float val(OsLimiterProcessor& p, const char* id) {
    auto* r = p.apvts.getParameter(id); return r->convertFrom0to1(r->getValue());
}
static void set(OsLimiterProcessor& p, const char* id, float v) {
    auto* r = p.apvts.getParameter(id); r->setValueNotifyingHost(r->convertTo0to1(v));
}

int main() {
    juce::ScopedJuceInitialiser_GUI gui;
    auto tmp = juce::File::createTempFile("oslpresets"); tmp.createDirectory();
    {
        OsLimiterProcessor p;
        p.presets.setUserDirForTests(tmp);
        p.prepareToPlay(48000, 512);

        // factory presets: values land, input gain untouched, host program API agrees
        set(p, "input_gain", 5.f);
        int punchy = -1;
        for (int i = 0; i < p.getNumPrograms(); ++i) if (p.getProgramName(i) == "Punchy") punchy = i;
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
        set(p, "character", 90.f); set(p, "link", 2.f); set(p, "input_gain", 1.f);
        p.ab.select(0);
        CHECK(std::abs(val(p, "character") - 33.f) < 0.11f && val(p, "link") < 0.5f && std::abs(val(p, "input_gain") - 5.f) < 0.01f);
        p.ab.select(1);
        CHECK(std::abs(val(p, "character") - 90.f) < 0.11f && val(p, "link") > 1.5f && std::abs(val(p, "input_gain") - 1.f) < 0.01f);
        p.ab.copyToOther();   // B -> A
        p.ab.select(0);
        CHECK(std::abs(val(p, "character") - 90.f) < 0.11f);
        set(p, "character", 10.f);

        // full state round trip, including A/B slots and the preset name
        juce::MemoryBlock mb; p.getStateInformation(mb);
        OsLimiterProcessor q; q.presets.setUserDirForTests(tmp);
        q.setStateInformation(mb.getData(), (int)mb.getSize());
        CHECK(std::abs(val(q, "character") - 10.f) < 0.11f);
        CHECK(q.ab.active() == 0);
        q.ab.select(1);
        CHECK(std::abs(val(q, "character") - 90.f) < 0.11f);

        // legacy state (bare parameter tree) still loads
        auto legacy = p.apvts.copyState(); legacy.getChildWithProperty("id", "character").setProperty("value", 42.0, nullptr);
        juce::MemoryBlock lb; if (auto x = legacy.createXml()) juce::AudioProcessor::copyXmlToBinary(*x, lb);
        OsLimiterProcessor r; r.setStateInformation(lb.getData(), (int)lb.getSize());
        CHECK(std::abs(val(r, "character") - 42.f) < 0.11f);

        // delete
        CHECK(p.presets.deleteUser(mine));
        CHECK(!tmp.getChildFile("My Master.oslpreset").exists());
    }
    tmp.deleteRecursively();
    std::printf(fails ? "%d FAILED\n" : "selftest: all passed\n", fails);
    return fails ? 1 : 0;
}
