#include "PluginEditor.h"

ZLLimiterEditor::ZLLimiterEditor(ZLLimiterProcessor& p) : AudioProcessorEditor(&p), proc(p) {
    setupKnob(gain, "input_gain", "INPUT");
    setupKnob(ceiling, "ceiling", "CEILING");
    setupKnob(character, "character", "CHARACTER");
    setupChoice(link, "link", "STEREO LINK");
    setupChoice(devSmoother, "dev_smoother", "dev: smoother");
    setupChoice(devRelease, "dev_release", "dev: release");
    setupChoice(devWindow, "dev_window", "dev: window");
    setSize(560, 300);
    startTimerHz(30);
}

void ZLLimiterEditor::setupKnob(Knob& k, const juce::String& id, const juce::String& name) {
    k.s.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
    k.s.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 80, 18);
    k.l.setText(name, juce::dontSendNotification);
    k.l.setJustificationType(juce::Justification::centred);
    addAndMakeVisible(k.s); addAndMakeVisible(k.l);
    k.a = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(proc.apvts, id, k.s);
}

void ZLLimiterEditor::setupChoice(Choice& c, const juce::String& id, const juce::String& name) {
    if (auto* prm = dynamic_cast<juce::AudioParameterChoice*>(proc.apvts.getParameter(id)))
        c.c.addItemList(prm->choices, 1);
    c.l.setText(name, juce::dontSendNotification);
    c.l.setFont(juce::FontOptions(11.0f));
    addAndMakeVisible(c.c); addAndMakeVisible(c.l);
    c.a = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment>(proc.apvts, id, c.c);
}

void ZLLimiterEditor::timerCallback() {
    // peak-hold with ~300 ms decay for readability
    auto hold = [](float& d, float v, float fall) { d = v > d ? v : d - fall; };
    hold(grDisp, proc.meterGrDb.load(), 0.15f);
    hold(tpDisp, proc.meterTpGrDb.load(), 0.15f);
    outDisp = proc.meterOutDb.load();
    repaint();   // cheap at this size; keeps latency label current
}

void ZLLimiterEditor::paint(juce::Graphics& g) {
    g.fillAll(juce::Colour(0xff15171a));
    g.setColour(juce::Colours::white.withAlpha(0.85f));
    g.setFont(juce::FontOptions(15.0f, juce::Font::bold));
    g.drawText("ZL LIMITER  -  zero-lookahead", 14, 8, 300, 20, juce::Justification::left);
    g.setFont(juce::FontOptions(11.0f));
    g.setColour(juce::Colours::white.withAlpha(0.5f));
    g.drawText("latency " + juce::String(proc.getLatencySamples()) + " smp", 14, 26, 200, 14, juce::Justification::left);

    // meters: stage-1 GR and TP-stage GR (0..6 dB, top-down), output peak
    auto area = getLocalBounds().removeFromRight(110).reduced(12, 16);
    auto bar = [&](juce::Rectangle<int> r, float db, juce::Colour c, const juce::String& lbl) {
        g.setColour(juce::Colours::black.withAlpha(0.5f)); g.fillRect(r);
        float h = juce::jlimit(0.f, 1.f, db / 6.f) * r.getHeight();
        g.setColour(c); g.fillRect(r.withHeight(static_cast<int>(h)));
        g.setColour(juce::Colours::white.withAlpha(0.7f));
        g.drawText(lbl, r.withY(r.getBottom() + 2).withHeight(14), juce::Justification::centred);
        g.drawText(juce::String(db, 1), r.withY(r.getBottom() + 14).withHeight(14), juce::Justification::centred);
    };
    auto meters = area.withTrimmedBottom(34);
    int w = meters.getWidth() / 2 - 4;
    bar(meters.removeFromLeft(w), grDisp, juce::Colour(0xffe0a030), "GR");
    meters.removeFromLeft(8);
    bar(meters.removeFromLeft(w), tpDisp, juce::Colour(0xffd04040), "TP");
}

void ZLLimiterEditor::resized() {
    auto r = getLocalBounds().reduced(12);
    r.removeFromTop(36);
    r.removeFromRight(110);
    auto dev = r.removeFromBottom(44);
    auto top = r;
    int kw = top.getWidth() / 4;
    for (auto* k : {&gain, &ceiling, &character}) {
        auto c = top.removeFromLeft(kw);
        k->l.setBounds(c.removeFromTop(18));
        k->s.setBounds(c.reduced(4));
    }
    auto lc = top.removeFromLeft(kw).reduced(4);
    link.l.setBounds(lc.removeFromTop(18));
    link.c.setBounds(lc.removeFromTop(26));
    int dw = dev.getWidth() / 3;
    for (auto* c : {&devSmoother, &devRelease, &devWindow}) {
        auto a = dev.removeFromLeft(dw).reduced(3, 0);
        c->l.setBounds(a.removeFromTop(16));
        c->c.setBounds(a.removeFromTop(24));
    }
}
