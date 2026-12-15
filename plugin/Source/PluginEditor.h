#pragma once
#include "PluginProcessor.h"
#include "ui/Theme.h"
#include "ui/Widgets.h"
#include "ui/Header.h"

// Fixed-aspect, freely scalable editor: everything is laid out at a 980x520 design size inside
// `Body`, which the editor scales with an affine transform.
class OsLimiterEditor : public juce::AudioProcessorEditor, private juce::Timer {
public:
    explicit OsLimiterEditor(OsLimiterProcessor&);
    ~OsLimiterEditor() override;
    void paint(juce::Graphics&) override {}
    void resized() override;

    static constexpr int kW = 980, kH = 520;
    void tick() { timerCallback(); }   // drive meters deterministically (UI snapshot tool)

private:
    struct Body : juce::Component {
        explicit Body(OsLimiterProcessor&);
        void paint(juce::Graphics&) override;
        void resized() override;
        OsLimiterProcessor& proc;
        ui::Knob gain{"Input"}, ceiling{"Ceiling"}, output{"Output"}, character{"", "TRANSIENT", "SUB-SAFE"};
        juce::TextButton match{"GAIN MATCH"};
        std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> matchAtt;
        std::unique_ptr<ui::KeySelector> link;
        ui::PresetBar presetBar{proc.presets};
        ui::ABBar abBar{proc.ab};
        ui::Lcd lcd; ui::History history; ui::ResponseScope scope;
        ui::Meter mIn{"In", ui::Meter::Level, -36, 6, ui::col::level},
                  mGr{"GR", ui::Meter::Reduction, 0, 12, ui::col::gr},
                  mTp{"TP", ui::Meter::Reduction, 0, 6, ui::col::tp},
                  mOut{"Out", ui::Meter::Level, -36, 6, ui::col::accent};
        juce::ComboBox devSm, devRel, devWin, devDet, devTp;
        std::vector<std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment>> devAtt;
        juce::Rectangle<int> secGain, secLoud, secChar, secLink, secMeter, footer;
    };

    void timerCallback() override;
    void updateResponse();   // message thread: run a private engine on a test burst
    juce::String responseKey;
    int shownLatency = -1;

    OsLimiterProcessor& proc;
    ui::LookAndFeel lnf;
    Body body;
    juce::TooltipWindow tips{this, 600};
    // meter ballistics (UI side)
    float inD = -100, outD = -100, grD = 0, tpD = 0, inPk = -100, outPk = -100, grPk = 0, tpPk = 0, outTpMax = -100, limTpMax = -100, limPk = -100;
    int inHold = 0, outHold = 0, grHold = 0, tpHold = 0, limHold = 0;
    float corrS = 1, lamS = 0;
};
