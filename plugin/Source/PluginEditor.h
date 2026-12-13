#pragma once
#include "PluginProcessor.h"

class ZLLimiterEditor : public juce::AudioProcessorEditor, private juce::Timer {
public:
    explicit ZLLimiterEditor(ZLLimiterProcessor&);
    void paint(juce::Graphics&) override;
    void resized() override;

private:
    void timerCallback() override;
    struct Knob { juce::Slider s; juce::Label l; std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> a; };
    struct Choice { juce::ComboBox c; juce::Label l; std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> a; };
    void setupKnob(Knob&, const juce::String& id, const juce::String& name);
    void setupChoice(Choice&, const juce::String& id, const juce::String& name);

    ZLLimiterProcessor& proc;
    Knob gain, ceiling, character;
    Choice link, devSmoother, devRelease, devWindow;
    float grDisp = 0, tpDisp = 0, outDisp = -100;
};
