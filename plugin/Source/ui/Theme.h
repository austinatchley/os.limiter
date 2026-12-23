// Visual language: a dark machined faceplate, turned knobs with engraved scales, recessed displays and one
// phosphor accent. The hardware is pictures (Hardware.h); light, text and curves are drawn live.
#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include <BinaryData.h>

#include "Colours.h"
#include "Hardware.h"

namespace ui {

// Embedded typefaces (plugin/Resources/fonts, SIL OFL): Inter for legends and text, JetBrains Mono
// for every number, so the panel looks the same on macOS, Windows and Linux.
struct Typefaces {
    juce::Typeface::Ptr sans, sansBold, mono, monoBold;
    static const Typefaces& get() {
        static const Typefaces t;
        return t;
    }

private:
    Typefaces()
        : sans(load(BinaryData::InterRegular_ttf, BinaryData::InterRegular_ttfSize)),
          sansBold(load(BinaryData::InterSemiBold_ttf, BinaryData::InterSemiBold_ttfSize)),
          mono(load(BinaryData::JetBrainsMonoRegular_ttf, BinaryData::JetBrainsMonoRegular_ttfSize)),
          monoBold(load(BinaryData::JetBrainsMonoBold_ttf, BinaryData::JetBrainsMonoBold_ttfSize)) {}
    static juce::Typeface::Ptr load(const char* data, int size) {
        return juce::Typeface::createSystemTypefaceFor(data, static_cast<size_t>(size));
    }
};

inline juce::Font sans(float h, bool bold = false) {
    return juce::Font(juce::FontOptions(bold ? Typefaces::get().sansBold : Typefaces::get().sans).withHeight(h));
}
inline juce::Font mono(float h, bool bold = false) {
    return juce::Font(juce::FontOptions(bold ? Typefaces::get().monoBold : Typefaces::get().mono).withHeight(h));
}
// spaced small caps used for engraved panel legends
inline void legend(juce::Graphics& g, const juce::String& s, juce::Rectangle<float> r, juce::Colour c = col::dim,
                   juce::Justification j = juce::Justification::centred, float h = 10.5f) {
    g.setColour(c);
    g.setFont(sans(h, true).withExtraKerningFactor(0.12f));
    g.drawText(s.toUpperCase(), r, j, false);
}

class LookAndFeel : public juce::LookAndFeel_V4 {
public:
    LookAndFeel() {
        setDefaultSansSerifTypeface(Typefaces::get().sans);  // popup menus, text editors, tooltips
        setColour(juce::Slider::textBoxTextColourId, col::text);
        setColour(juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
        setColour(juce::Slider::textBoxBackgroundColourId, juce::Colours::transparentBlack);
        setColour(juce::Slider::textBoxHighlightColourId, col::accentDim);
        setColour(juce::Label::textColourId, col::text);
        setColour(juce::Label::textWhenEditingColourId, col::text);
        setColour(juce::TextEditor::backgroundColourId, col::well);
        setColour(juce::TextEditor::textColourId, col::text);
        setColour(juce::TextEditor::highlightColourId, col::accentDim);
        setColour(juce::TextEditor::outlineColourId, col::wellEdge);
        setColour(juce::TextEditor::focusedOutlineColourId, col::accent);
        setColour(juce::CaretComponent::caretColourId, col::accent);
        setColour(juce::ComboBox::backgroundColourId, col::well);
        setColour(juce::ComboBox::textColourId, col::text);
        setColour(juce::ComboBox::outlineColourId, col::wellEdge);
        setColour(juce::ComboBox::arrowColourId, col::dim);
        setColour(juce::PopupMenu::backgroundColourId, juce::Colour(0xff15171a));
        setColour(juce::PopupMenu::textColourId, col::text);
        setColour(juce::PopupMenu::highlightedBackgroundColourId, col::accentDim);
        setColour(juce::PopupMenu::highlightedTextColourId, juce::Colours::white);
        setColour(juce::TooltipWindow::backgroundColourId, juce::Colour(0xf0101214));
        setColour(juce::TooltipWindow::textColourId, col::text);
        setColour(juce::TooltipWindow::outlineColourId, col::wellEdge);
    }

    juce::Font getLabelFont(juce::Label&) override { return mono(13.f); }
    juce::Font getComboBoxFont(juce::ComboBox&) override { return sans(11.5f); }
    juce::Font getPopupMenuFont() override { return sans(13.f); }
    juce::Font getTextButtonFont(juce::TextButton&, int) override {
        return sans(11.f, true).withExtraKerningFactor(0.1f);
    }

    juce::Slider::SliderLayout getSliderLayout(juce::Slider& s) override {
        juce::Slider::SliderLayout l;
        auto b = s.getLocalBounds();
        l.textBoxBounds = b.removeFromBottom(20).withSizeKeepingCentre(96, 20);
        l.sliderBounds = b;
        return l;
    }

    void drawRotarySlider(juce::Graphics& g, int x, int y, int w, int h, float position, float from, float to,
                          juce::Slider& slider) override {
        const auto area = juce::Rectangle<int>(x, y, w, h).toFloat().reduced(2);
        const float reach = 0.5f * juce::jmin(area.getWidth(), area.getHeight());
        const auto centre = area.getCentre();
        const bool large = reach > 60, over = slider.isMouseOverOrDragging();
        const float angle = from + position * (to - from);
        const auto start = static_cast<float>(slider.valueToProportionOfLength(
            slider.getProperties().getWithDefault("bipolarFrom", slider.getMinimum())));
        paintScale(g, centre, reach, from, to, large);
        paintRing(g, centre, reach * 0.88f, from, to, from + start * (to - from), angle, over);
        paintKnob(g, centre, reach * (large ? 0.70f : 0.72f), angle, large, over);
    }

    juce::Label* createSliderTextBox(juce::Slider& s) override {
        auto* l = LookAndFeel_V4::createSliderTextBox(s);
        l->setColour(juce::Label::outlineColourId, juce::Colours::transparentBlack);
        l->setColour(juce::Label::backgroundColourId, juce::Colours::transparentBlack);
        l->setColour(juce::Label::textColourId, col::accent.brighter(0.2f));
        l->setFont(mono(12.5f, true));
        return l;
    }
    void drawCornerResizer(juce::Graphics& g, int w, int h, bool over, bool drag) override {
        g.setColour(col::dim.withAlpha(over || drag ? 0.8f : 0.35f));
        for (float i = 0.3f; i < 1.0f; i += 0.3f)
            g.drawLine(w * i, (float)h, (float)w, h * i, 1.f);
    }

    void drawComboBox(juce::Graphics& g, int w, int h, bool, int, int, int, int, juce::ComboBox& cb) override {
        const auto glass = juce::Rectangle<int>(w, h).toFloat().reduced(2);
        drawDisplay(g, glass);
        if (cb.hasKeyboardFocus(false) || cb.isMouseOver(true)) {
            g.setColour(col::accentDim);
            g.drawRoundedRectangle(glass, 4.f, 1.f);
        }
        juce::Path arrow;
        float ax = w - 12.f, ay = h * 0.5f;
        arrow.addTriangle(ax - 3.5f, ay - 1.8f, ax + 3.5f, ay - 1.8f, ax, ay + 2.4f);
        g.setColour(col::dim);
        g.fillPath(arrow);
    }
    void positionComboBoxText(juce::ComboBox& cb, juce::Label& l) override {
        l.setBounds(6, 0, cb.getWidth() - 22, cb.getHeight());
        l.setFont(getComboBoxFont(cb));
    }

    void drawButtonBackground(juce::Graphics& g, juce::Button& button, const juce::Colour&, bool over,
                              bool down) override {
        paintKey(g, button.getLocalBounds().toFloat(), button.getToggleState(), over, down);
    }
    void drawButtonText(juce::Graphics& g, juce::TextButton& button, bool, bool down) override {
        const bool on = button.getToggleState();
        const auto top =
            keyTop(button.getLocalBounds().toFloat(), on || down).withTrimmedTop(0.30f * button.getHeight() * 0.68f);
        g.setFont(getTextButtonFont(button, button.getHeight()));
        const auto text = button.getButtonText();
        g.setColour(juce::Colours::black.withAlpha(0.7f));
        g.drawText(text, top.translated(0, -0.8f), juce::Justification::centred, false);
        g.setColour(on ? col::accent.brighter(0.5f) : col::text.withAlpha(0.72f));
        g.drawText(text, top, juce::Justification::centred, false);
    }

    juce::Rectangle<int> getTooltipBounds(const juce::String& tip, juce::Point<int> pos,
                                          juce::Rectangle<int> parent) override {
        juce::AttributedString s;
        s.append(tip, sans(12.5f), col::text);
        juce::TextLayout tl;
        tl.createLayoutWithBalancedLineLengths(s, 300.f);
        int w = (int)tl.getWidth() + 18, h = (int)tl.getHeight() + 14;
        return juce::Rectangle<int>(pos.x > parent.getCentreX() ? pos.x - (w + 12) : pos.x + 12,
                                    pos.y > parent.getCentreY() ? pos.y - (h + 6) : pos.y + 18, w, h)
            .constrainedWithin(parent);
    }
    void drawTooltip(juce::Graphics& g, const juce::String& tip, int w, int h) override {
        auto r = juce::Rectangle<float>(0, 0, (float)w, (float)h);
        g.setColour(findColour(juce::TooltipWindow::backgroundColourId));
        g.fillRoundedRectangle(r, 4.f);
        g.setColour(col::accentDim);
        g.drawRoundedRectangle(r.reduced(0.5f), 4.f, 1.f);
        juce::AttributedString s;
        s.append(tip, sans(12.5f), col::text);
        juce::TextLayout tl;
        tl.createLayoutWithBalancedLineLengths(s, 300.f);
        tl.draw(g, r.reduced(9, 7));
    }

private:
    SharedParts parts_;  // keeps the pictures loaded for as long as the window is open
};

}  // namespace ui
