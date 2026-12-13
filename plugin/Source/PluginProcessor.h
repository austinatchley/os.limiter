#pragma once
#include <juce_audio_processors/juce_audio_processors.h>

#include <atomic>
#include <memory>

#include "zl/Limiter.h"

// Engine swap: structural changes (component types) build a fresh, fully prepared zl::Limiter on
// the message thread and hand it to the audio thread through an atomic pointer. The audio thread
// never allocates or frees; retired engines are deleted on the message thread.
class ZLLimiterProcessor : public juce::AudioProcessor,
                           private juce::AudioProcessorValueTreeState::Listener,
                           private juce::AsyncUpdater,
                           private juce::Timer {
public:
    ZLLimiterProcessor();
    ~ZLLimiterProcessor() override;

    void prepareToPlay(double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported(const BusesLayout&) const override;
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    using AudioProcessor::processBlock;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "ZL Limiter"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}
    void getStateInformation(juce::MemoryBlock&) override;
    void setStateInformation(const void*, int) override;

    juce::AudioProcessorValueTreeState apvts;
    std::atomic<float> meterGrDb{0}, meterTpGrDb{0}, meterOutDb{-100};

    static juce::AudioProcessorValueTreeState::ParameterLayout createLayout();

private:
    void parameterChanged(const juce::String& id, float) override;
    void handleAsyncUpdate() override;            // message thread: rebuild engine
    void timerCallback() override;
    zl::Config buildConfig() const;
    void applyLiveParams(zl::Limiter&);

    std::unique_ptr<zl::Limiter> active_;         // owned by audio thread while playing
    std::atomic<zl::Limiter*> pending_{nullptr};  // message -> audio
    std::atomic<zl::Limiter*> retired_{nullptr};  // audio -> message
    double fs_ = 48000; int maxBlock_ = 512;
    std::atomic<bool> liveDirty_{true};
    float lastChar_ = -1, lastGain_ = -1000, lastCeil_ = -1000; int lastLink_ = -1;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ZLLimiterProcessor)
};
