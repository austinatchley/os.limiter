// osl_plugin_selftest: presets, A/B compare, state round-trips and the Output stage on the real processor.
#define DOCTEST_CONFIG_IMPLEMENT
#include <doctest/doctest.h>

#include "../Source/PluginProcessor.h"

namespace {

float value(OsLimiterProcessor& processor, const char* id) {
    const auto* parameter = processor.apvts.getParameter(id);
    return parameter->convertFrom0to1(parameter->getValue());
}
void set(OsLimiterProcessor& processor, const char* id, float newValue) {
    auto* parameter = processor.apvts.getParameter(id);
    parameter->setValueNotifyingHost(parameter->convertTo0to1(newValue));
}

// Within one step of the parameter's range.
bool characterIs(OsLimiterProcessor& processor, float expected) {
    return std::abs(value(processor, "character") - expected) < 0.11f;
}
bool gainIs(OsLimiterProcessor& processor, const char* id, float expectedDb) {
    return std::abs(value(processor, id) - expectedDb) < 0.01f;
}

juce::MemoryBlock saveState(OsLimiterProcessor& processor) {
    juce::MemoryBlock state;
    processor.getStateInformation(state);
    return state;
}
void loadState(OsLimiterProcessor& processor, const juce::MemoryBlock& state) {
    processor.setStateInformation(state.getData(), static_cast<int>(state.getSize()));
}
// A session's saved state from a parameter tree.
juce::MemoryBlock stateFrom(const juce::ValueTree& tree) {
    juce::MemoryBlock state;
    juce::AudioProcessor::copyXmlToBinary(*tree.createXml(), state);
    return state;
}

// A processor whose user presets live in a temporary folder.
struct PresetFixture {
    juce::File folder = juce::File::createTempFile("oslpresets");
    OsLimiterProcessor processor;

    PresetFixture() {
        folder.createDirectory();
        processor.presets.setUserDirForTests(folder);
        processor.prepareToPlay(48000, 512);
    }
    ~PresetFixture() { folder.deleteRecursively(); }
};

constexpr int kSecond = 48000;

// Renders 1 s of a loud two-tone signal with the processor's current settings. `halfway` runs after 0.5 s.
juce::AudioBuffer<float> renderLoud(OsLimiterProcessor& processor, int channels,
                                    const std::function<void()>& halfway = {}) {
    constexpr int kBlockSize = 480;
    constexpr double kTwoPi = juce::MathConstants<double>::twoPi;
    processor.enableAllBuses();
    processor.setPlayConfigDetails(channels, channels, kSecond, kBlockSize);
    processor.prepareToPlay(kSecond, kBlockSize);
    juce::AudioBuffer<float> audio(channels, kSecond);
    for (int ch = 0; ch < channels; ++ch)
        for (int i = 0; i < kSecond; ++i) {
            const double t = i / static_cast<double>(kSecond);
            const double sample = 0.5 * std::sin(kTwoPi * 60 * t) + (0.3 + 0.1 * ch) * std::sin(kTwoPi * 1900 * t);
            audio.setSample(ch, i, static_cast<float>(sample));
        }
    juce::MidiBuffer midi;
    for (int start = 0; start < kSecond; start += kBlockSize) {
        if (halfway && start == kSecond / 2)
            halfway();
        juce::AudioBuffer<float> block(audio.getArrayOfWritePointers(), channels, start, kBlockSize);
        processor.processBlock(block, midi);
    }
    return audio;
}

// Largest |reference * gain - audio|
double worstDifference(const juce::AudioBuffer<float>& reference, double gainDb,
                       const juce::AudioBuffer<float>& audio) {
    const double gain = gainDb == 0 ? 1.0 : osl::dbToGain(gainDb);
    double worst = 0;
    for (int ch = 0; ch < audio.getNumChannels(); ++ch)
        for (int i = 0; i < audio.getNumSamples(); ++i)
            worst = std::max(worst, std::abs(reference.getSample(ch, i) * gain - audio.getSample(ch, i)));
    return worst;
}

}  // namespace

// ---- presets ----

TEST_CASE_FIXTURE(PresetFixture, "a factory preset loads through the host's program list and leaves Input alone") {
    set(processor, "input_gain", 5.f);
    int punchy = -1;
    for (int i = 0; i < processor.getNumPrograms(); ++i)
        if (processor.getProgramName(i) == "Punchy")
            punchy = i;
    REQUIRE(punchy > 0);
    processor.setCurrentProgram(punchy);
    CHECK(processor.getCurrentProgram() == punchy);
    CHECK(characterIs(processor, 20));
    CHECK(gainIs(processor, "input_gain", 5));

    CHECK_FALSE(processor.presets.isModified());
    set(processor, "character", 33.f);
    CHECK(processor.presets.isModified());
}

TEST_CASE_FIXTURE(PresetFixture, "a user preset can be saved, loaded and deleted") {
    const auto file = folder.getChildFile("My Master.oslpreset");
    set(processor, "character", 33.f);
    REQUIRE(processor.presets.saveUser("My Master"));
    CHECK(file.existsAsFile());
    CHECK(processor.presets.currentName() == juce::String("My Master"));
    CHECK_FALSE(processor.presets.isModified());

    const int mine = processor.presets.current();
    processor.presets.load(0);
    CHECK(characterIs(processor, 50));
    processor.presets.load(mine);
    CHECK(characterIs(processor, 33));

    CHECK(processor.presets.deleteUser(mine));
    CHECK_FALSE(file.exists());
}

TEST_CASE("presets leave Output and Gain Match alone") {
    OsLimiterProcessor processor;
    set(processor, "output_gain", -7.f);
    set(processor, "gain_match", 1.f);
    processor.presets.load(2);
    CHECK(gainIs(processor, "output_gain", -7));
    CHECK(value(processor, "gain_match") > 0.5f);
}

// ---- A/B ----

TEST_CASE("A/B keeps two complete settings") {
    OsLimiterProcessor processor;
    set(processor, "character", 33.f);
    set(processor, "input_gain", 5.f);
    CHECK(processor.ab.active() == 0);
    processor.ab.select(1);
    CHECK(characterIs(processor, 33));  // B starts as a copy of A

    set(processor, "character", 90.f);
    set(processor, "link", 2.f);
    set(processor, "input_gain", 1.f);
    processor.ab.select(0);
    CHECK(characterIs(processor, 33));
    CHECK(value(processor, "link") < 0.5f);
    CHECK(gainIs(processor, "input_gain", 5));
    processor.ab.select(1);
    CHECK(characterIs(processor, 90));
    CHECK(value(processor, "link") > 1.5f);
    CHECK(gainIs(processor, "input_gain", 1));

    processor.ab.copyToOther();
    processor.ab.select(0);
    CHECK(characterIs(processor, 90));
}

// ---- saved sessions ----

TEST_CASE("a session keeps the settings, both A/B slots, Output and Gain Match") {
    OsLimiterProcessor saved;
    set(saved, "character", 90.f);
    saved.ab.select(1);
    saved.ab.select(0);
    set(saved, "character", 10.f);
    set(saved, "output_gain", -7.f);
    set(saved, "gain_match", 1.f);

    OsLimiterProcessor loaded;
    loadState(loaded, saveState(saved));
    CHECK(characterIs(loaded, 10));
    CHECK(gainIs(loaded, "output_gain", -7));
    CHECK(value(loaded, "gain_match") > 0.5f);
    CHECK(loaded.ab.active() == 0);
    loaded.ab.select(1);
    CHECK(characterIs(loaded, 90));
}

TEST_CASE("a session from before A/B loads (the bare parameter tree)") {
    OsLimiterProcessor saved;
    auto tree = saved.apvts.copyState();
    tree.getChildWithProperty("id", "character").setProperty("value", 42.0, nullptr);
    OsLimiterProcessor loaded;
    loadState(loaded, stateFrom(tree));
    CHECK(characterIs(loaded, 42));
}

TEST_CASE("a session from before Output and Gain Match loads their defaults") {
    const auto withoutNewParameters = [](juce::ValueTree tree) {
        for (const auto* id : {"output_gain", "gain_match"})
            tree.removeChild(tree.getChildWithProperty("id", id), nullptr);
        return tree;
    };
    OsLimiterProcessor saved;
    set(saved, "output_gain", -7.f);
    set(saved, "gain_match", 1.f);
    saved.ab.select(1);
    auto tree = withoutNewParameters(saved.apvts.copyState());
    auto slots = saved.ab.toTree(tree);
    for (auto slot : slots)
        withoutNewParameters(slot);
    tree.appendChild(slots, nullptr);

    OsLimiterProcessor loaded;
    set(loaded, "output_gain", -7.f);
    set(loaded, "gain_match", 1.f);
    loadState(loaded, stateFrom(tree));
    CHECK(std::abs(value(loaded, "output_gain")) < 1e-4f);
    CHECK(value(loaded, "gain_match") < 0.5f);
    set(loaded, "output_gain", -5.f);
    loaded.ab.select(0);  // this slot was saved without the parameter
    CHECK(std::abs(value(loaded, "output_gain")) < 1e-4f);
}

// ---- Output stage ----

TEST_CASE("Output and Gain Match scale the limited signal and change nothing else") {
    constexpr double kRounding = 1e-6;
    for (const int channels : {2, 1}) {
        CAPTURE(channels);
        OsLimiterProcessor processor;
        set(processor, "input_gain", 8.f);
        const auto reference = renderLoud(processor, channels);

        set(processor, "output_gain", -10.f);
        CHECK(worstDifference(reference, -10, renderLoud(processor, channels)) < kRounding);
        set(processor, "output_gain", 0.f);
        set(processor, "gain_match", 1.f);
        CHECK(worstDifference(reference, -8, renderLoud(processor, channels)) < kRounding);
        set(processor, "output_gain", -3.f);
        CHECK(worstDifference(reference, -11, renderLoud(processor, channels)) < kRounding);

        set(processor, "output_gain", 0.f);
        set(processor, "gain_match", 0.f);
        CHECK(worstDifference(reference, 0, renderLoud(processor, channels)) == 0.0);
    }
}

TEST_CASE("the ceiling is metered before Output, the output level after it") {
    OsLimiterProcessor processor;
    set(processor, "input_gain", 8.f);
    set(processor, "output_gain", -10.f);
    renderLoud(processor, 2);
    const float limiterPeakDb = processor.limTpDb.take();
    CHECK(limiterPeakDb > -1.5f);
    CHECK(limiterPeakDb < -0.55f);
    CHECK(std::abs(limiterPeakDb - 10.f - processor.outTpDb.take()) < 0.01f);
    CHECK(std::abs(processor.outGainDb.load() + 10.f) < 0.01f);
}

TEST_CASE("Gain Match never boosts: with Input turned down it does nothing") {
    for (const int channels : {2, 1}) {
        CAPTURE(channels);
        OsLimiterProcessor processor;
        set(processor, "input_gain", -6.f);
        const auto unmatched = renderLoud(processor, channels);
        set(processor, "gain_match", 1.f);
        CHECK(worstDifference(unmatched, 0, renderLoud(processor, channels)) == 0.0);
    }
}

TEST_CASE("a big Input jump with Gain Match on makes no level bump") {
    OsLimiterProcessor processor;
    set(processor, "input_gain", 0.f);
    set(processor, "gain_match", 1.f);
    const auto audio = renderLoud(processor, 2, [&] { set(processor, "input_gain", 18.f); });
    const float before = audio.getMagnitude(0, kSecond / 2), after = audio.getMagnitude(kSecond / 2, kSecond / 2);
    CHECK(before > 0.5f);
    CHECK(after <= before * 1.06f);
}

TEST_CASE("Dither rounds the output to its bit depth, and only when it is on") {
    OsLimiterProcessor processor;
    set(processor, "input_gain", 8.f);
    set(processor, "output_gain", -3.f);
    const auto undithered = renderLoud(processor, 2);
    for (const auto& [choice, bits] : {std::pair(1.f, 24), std::pair(2.f, 16)}) {
        CAPTURE(bits);
        set(processor, "dither", choice);
        const auto dithered = renderLoud(processor, 2);
        const double steps = std::pow(2.0, bits - 1);
        const double difference = worstDifference(undithered, 0, dithered);
        CHECK(difference > 0);
        CHECK(difference <= 1.5 / steps);
        bool exact = true;
        for (int i = 0; i < kSecond; ++i) {
            const double inSteps = dithered.getSample(0, i) * steps;
            exact = exact && inSteps == std::round(inSteps);
        }
        CHECK(exact);
    }
    set(processor, "dither", 0.f);
    CHECK(worstDifference(undithered, 0, renderLoud(processor, 2)) == 0.0);
}

TEST_CASE("Dither is saved with the session, and A/B and presets leave it alone") {
    OsLimiterProcessor saved;
    saved.ab.select(1);  // A is stored with Dither off
    set(saved, "dither", 1.f);
    saved.ab.select(0);
    saved.presets.load(2);
    CHECK(value(saved, "dither") == 1.f);
    OsLimiterProcessor loaded;
    loadState(loaded, saveState(saved));
    CHECK(value(loaded, "dither") == 1.f);
}

int main(int argc, char** argv) {
    const juce::ScopedJuceInitialiser_GUI juceInitialiser;
    return doctest::Context(argc, argv).run();
}
