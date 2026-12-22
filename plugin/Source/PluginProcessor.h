#pragma once
#include <juce_audio_processors/juce_audio_processors.h>

#include <atomic>
#include <memory>

#include "osl/Limiter.h"
#include "osl/Meters.h"
#include "OutputStage.h"
#include "Presets.h"

// Engine swap: structural changes (component types) build a fresh, fully prepared osl::Limiter on
// the message thread and hand it to the audio thread through an atomic pointer. The audio thread
// never allocates or frees; retired engines are deleted on the message thread.
class OsLimiterProcessor : public juce::AudioProcessor,
                           private juce::AudioProcessorValueTreeState::Listener,
                           private juce::AsyncUpdater,
                           private juce::Timer {
public:
    OsLimiterProcessor();
    ~OsLimiterProcessor() override;

    void prepareToPlay(double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported(const BusesLayout&) const override;
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    using AudioProcessor::processBlock;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "os.limiter"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }
    // host program list = factory presets
    int getNumPrograms() override { return presets.numFactory(); }
    int getCurrentProgram() override { return juce::jlimit(0, presets.numFactory() - 1, presets.current()); }
    void setCurrentProgram(int i) override {
        if (i >= 0 && i < presets.numFactory())
            presets.load(i);
    }
    const juce::String getProgramName(int i) override {
        return i >= 0 && i < presets.numFactory() ? presets.get(i).name : juce::String();
    }
    void changeProgramName(int, const juce::String&) override {}
    void getStateInformation(juce::MemoryBlock&) override;
    void setStateInformation(const void*, int) override;

    juce::AudioProcessorValueTreeState apvts;
    PresetManager presets{apvts};
    ABCompare ab{apvts};
    // Meter feed: audio thread folds peaks in (max-hold), the editor takes and resets them, so no
    // transient is lost between UI frames regardless of block size.
    struct PeakAtom {
        std::atomic<float> v;
        explicit PeakAtom(float floor) : v(floor), floor_(floor) {}
        void hold(float x) {
            float c = v.load(std::memory_order_relaxed);
            while (x > c && !v.compare_exchange_weak(c, x)) {
            }
        }
        float take() { return v.exchange(floor_); }
        float floor_;
    };
    PeakAtom grDb{0.f}, tpGrDb{0.f}, inDb{-100.f}, outTpDb{-100.f};
    PeakAtom limTpDb{-100.f};         // true peak before Output / Gain Match: what the ceiling applies to
    std::atomic<float> outGainDb{0};  // Output and Gain Match combined, as applied now
    std::atomic<float> lufsM{-100}, lufsS{-100}, lufsI{-100}, corr{1}, linkLambda{0}, windowMs{0};
    std::atomic<bool> resetLoudness{false};
    double sampleRate() const { return fs_; }
    osl::Config buildConfig() const;

    static juce::AudioProcessorValueTreeState::ParameterLayout createLayout();

private:
    void parameterChanged(const juce::String& id, float) override;
    void handleAsyncUpdate() override;  // message thread: rebuild engine
    void timerCallback() override;
    void applyLiveParams(osl::Limiter&);

    std::unique_ptr<osl::Limiter> active_;         // owned by audio thread while playing
    std::atomic<osl::Limiter*> pending_{nullptr};  // message -> audio
    std::atomic<osl::Limiter*> retired_{nullptr};  // audio -> message
    double fs_ = 48000;
    int maxBlock_ = 512;
    std::atomic<bool> liveDirty_{true};
    OutputStage out_;
    osl::LoudnessMeter loud_;
    osl::TruePeakMeter tpMeter_;
    float lastChar_ = -1, lastGain_ = -1000, lastCeil_ = -1000;
    int lastLink_ = -1;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(OsLimiterProcessor)
};
