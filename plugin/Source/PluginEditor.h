#pragma once
#include "PluginProcessor.h"
#include "ui/Panel.h"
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

    static constexpr int kW = 980, kH = 520, kFramesPerSecond = 60;
    void tick() { timerCallback(); }  // drive meters deterministically (UI snapshot tool)

private:
    struct Body : juce::Component {
        explicit Body(OsLimiterProcessor&);
        void paint(juce::Graphics&) override;
        void resized() override;
        void paintSurfaces(juce::Graphics&);
        void paintHeader(juce::Graphics&);
        void paintFooter(juce::Graphics&);
        void paintChips(juce::Graphics&);
        OsLimiterProcessor& proc;
        ui::Knob gain{"Input"}, ceiling{"Ceiling"}, output{"Output"}, character{"", "TRANSIENT", "SUB-SAFE"};
        juce::TextButton match{"GAIN MATCH"};
        std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> matchAtt;
        std::unique_ptr<ui::KeySelector> link;
        ui::PresetBar presetBar{proc.presets};
        ui::ABBar abBar{proc.ab};
        ui::Lcd lcd;
        ui::History history;
        ui::ResponseScope scope;
        ui::Meter mIn{"In", ui::Meter::Level, -36, 6, ui::col::level},
            mGr{"GR", ui::Meter::Reduction, 0, 12, ui::col::gr}, mTp{"TP", ui::Meter::Reduction, 0, 6, ui::col::tp},
            mOut{"Out", ui::Meter::Level, -36, 6, ui::col::accent};
        juce::ComboBox dither;
        std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> ditherAtt;
        juce::ComboBox devSm, devRel, devWin, devDet, devTp;
        std::vector<std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment>> devAtt;
        juce::Rectangle<int> secGain, secLoud, secChar, secLink, secMeter, footer;
        ui::Plate plate;
    };

    void timerCallback() override;
    void updateResponse();
    void updateMatchButton();
    float parameter(const char* id) const { return proc.apvts.getRawParameterValue(id)->load(); }
    juce::String responseKey;
    int shownLatency = -1;

    OsLimiterProcessor& proc;
    ui::LookAndFeel lnf;
    Body body;
    juce::TooltipWindow tips{this, 600};

    // What a meter shows: jumps up at once, falls at a fixed rate; the peak mark waits before it falls.
    struct Ballistics {
        static constexpr float kFrame = 1.f / kFramesPerSecond;
        static constexpr int kHoldFrames = 90;

        float shown, peak, highest;  // highest: since the last reset
        float fall;                  // dB per frame
        int holdFrames = 0;

        Ballistics(float floor, float fallPerSecond)
            : shown(floor), peak(floor), highest(floor), fall(fallPerSecond * kFrame) {}
        void update(float value) {
            highest = std::max(highest, value);
            shown = std::max(value, shown - fall);
            if (shown >= peak) {
                peak = shown;
                holdFrames = kHoldFrames;
            } else if (holdFrames > 0) {
                --holdFrames;
            } else {
                peak -= fall;
            }
        }
    };
    Ballistics input{-100.f, 24.f}, output{-100.f, 24.f}, reduction{0.f, 18.f}, tpReduction{0.f, 18.f};
    Ballistics limiterPeak{-100.f, 24.f};   // before Output and Gain Match
    float correlation = 1, linkAmount = 0;  // smoothed
};
