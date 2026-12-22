// Visual language: a dark machined faceplate, matte knobs with engraved scales, recessed
// instrument panels and one phosphor accent. All vector-drawn so it scales cleanly.
#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include <BinaryData.h>

namespace ui {

namespace col {
inline const juce::Colour plateHi{0xff23272c}, plateLo{0xff16181b}, bg{0xff0e0f11};
inline const juce::Colour well{0xff0a0b0c}, wellEdge{0xff2b3036}, groove{0xff050506};
inline const juce::Colour text{0xffd3d7dc}, dim{0xff7c858f}, faint{0xff464c53}, engrave{0xff5b636c};
inline const juce::Colour accent{0xff6fe3c6}, accentDim{0xff2a5a50};  // phosphor mint
inline const juce::Colour gr{0xfff0b25a}, tp{0xffff7a59}, over{0xffff4d4d}, ok{0xff7fd88b};
inline const juce::Colour level{0xff9db3c4};  // input level: cool slate, distinct from the output's mint
}  // namespace col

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

// Recessed panel ("well") with an inner shadow and a lit lower edge.
inline void drawWell(juce::Graphics& g, juce::Rectangle<float> r, float rad = 6.f) {
    g.setColour(col::groove);
    g.fillRoundedRectangle(r.expanded(1.5f), rad + 1.5f);
    g.setColour(col::well);
    g.fillRoundedRectangle(r, rad);
    juce::ColourGradient sh(juce::Colours::black.withAlpha(0.55f), r.getX(), r.getY(), juce::Colours::transparentBlack,
                            r.getX(), r.getY() + 10, false);
    g.setGradientFill(sh);
    g.fillRoundedRectangle(r, rad);
    g.setColour(juce::Colours::white.withAlpha(0.06f));
    g.drawLine(r.getX() + rad, r.getBottom() + 1.0f, r.getRight() - rad, r.getBottom() + 1.0f, 1.0f);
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

    void drawRotarySlider(juce::Graphics& g, int x, int y, int w, int h, float pos, float a0, float a1,
                          juce::Slider& s) override {
        using namespace juce;
        auto area = Rectangle<float>((float)x, (float)y, (float)w, (float)h).reduced(4);
        float d = jmin(area.getWidth(), area.getHeight());
        auto c = area.getCentre();
        float rScale = d * 0.5f, rBody = rScale * 0.72f;
        bool small = d < 100;

        // engraved scale: ticks with a major every 5th, and a value arc in a groove
        int nt = small ? 11 : 21;
        for (int i = 0; i < nt; ++i) {
            float t = (float)i / (nt - 1), ang = a0 + t * (a1 - a0);
            bool major = (i % (small ? 5 : 5)) == 0;
            float r0 = rScale * (major ? 0.86f : 0.89f), r1 = rScale * 0.97f;
            g.setColour(major ? col::engrave.brighter(0.3f) : col::engrave);
            g.drawLine(Line<float>(c.getPointOnCircumference(r0, ang), c.getPointOnCircumference(r1, ang)),
                       major ? 1.4f : 0.9f);
        }
        float rArc = rScale * 0.80f;
        Path groove;
        groove.addCentredArc(c.x, c.y, rArc, rArc, 0, a0, a1, true);
        g.setColour(col::groove);
        g.strokePath(groove, PathStrokeType(3.5f, PathStrokeType::curved, PathStrokeType::rounded));
        double from = s.getProperties().getWithDefault("bipolarFrom", s.getMinimum());
        float p0 = (float)s.valueToProportionOfLength(from), aFrom = a0 + p0 * (a1 - a0), aTo = a0 + pos * (a1 - a0);
        if (std::abs(aTo - aFrom) > 0.001f) {
            Path arc;
            arc.addCentredArc(c.x, c.y, rArc, rArc, 0, jmin(aFrom, aTo), jmax(aFrom, aTo), true);
            float glowA = s.isMouseOverOrDragging() ? 0.32f : 0.18f;
            g.setColour(col::accent.withAlpha(glowA));
            g.strokePath(arc, PathStrokeType(7.f, PathStrokeType::curved, PathStrokeType::rounded));
            g.setColour(col::accent);
            g.strokePath(arc, PathStrokeType(2.6f, PathStrokeType::curved, PathStrokeType::rounded));
        }

        // body: drop shadow, knurled skirt, matte cap with a soft top-left key light
        auto body = Rectangle<float>(rBody * 2, rBody * 2).withCentre(c);
        g.setColour(Colours::black.withAlpha(0.55f));
        g.fillEllipse(body.translated(0, rBody * 0.08f).expanded(rBody * 0.06f));
        ColourGradient skirt(Colour(0xff32363c), c.x, body.getY(), Colour(0xff0d0e10), c.x, body.getBottom(), false);
        g.setGradientFill(skirt);
        g.fillEllipse(body);
        int nk = 48;
        g.setColour(Colours::black.withAlpha(0.35f));
        for (int i = 0; i < nk; ++i) {
            float ang = MathConstants<float>::twoPi * i / nk;
            g.drawLine(Line<float>(c.getPointOnCircumference(rBody * 0.86f, ang),
                                   c.getPointOnCircumference(rBody * 0.99f, ang)),
                       0.8f);
        }
        auto cap = body.reduced(rBody * 0.14f);
        ColourGradient capG(Colour(0xff2c3035), cap.getX() + cap.getWidth() * 0.3f, cap.getY(), Colour(0xff121315),
                            cap.getRight(), cap.getBottom(), true);
        g.setGradientFill(capG);
        g.fillEllipse(cap);
        g.setColour(Colours::white.withAlpha(0.07f));
        g.drawEllipse(cap.reduced(0.5f), 1.f);
        g.setColour(Colours::black.withAlpha(0.6f));
        g.drawEllipse(body, 1.f);

        // pointer: a lit line on the cap
        float rp0 = rBody * 0.25f, rp1 = rBody * 0.78f;
        Line<float> ptr(c.getPointOnCircumference(rp0, aTo), c.getPointOnCircumference(rp1, aTo));
        g.setColour(col::accent.withAlpha(0.25f));
        g.drawLine(ptr, 5.f);
        g.setColour(s.isEnabled() ? col::accent.brighter(0.3f) : col::dim);
        g.drawLine(ptr, 2.f);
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
        auto r = juce::Rectangle<float>(0, 0, (float)w, (float)h).reduced(0.5f);
        g.setColour(col::well);
        g.fillRoundedRectangle(r, 3.f);
        g.setColour(cb.hasKeyboardFocus(false) ? col::accentDim : col::wellEdge);
        g.drawRoundedRectangle(r, 3.f, 1.f);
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

    // Illuminated square keys (link selector, footer toggles)
    void drawButtonBackground(juce::Graphics& g, juce::Button& b, const juce::Colour&, bool over, bool down) override {
        auto r = b.getLocalBounds().toFloat().reduced(1.f);
        bool on = b.getToggleState();
        g.setColour(juce::Colours::black.withAlpha(0.6f));
        g.fillRoundedRectangle(r.translated(0, 1.f), 3.f);
        juce::ColourGradient face(juce::Colour(on ? 0xff1d2a28 : 0xff24282d), r.getX(), r.getY(),
                                  juce::Colour(on ? 0xff122020 : 0xff17191c), r.getX(), r.getBottom(), false);
        g.setGradientFill(face);
        g.fillRoundedRectangle(r, 3.f);
        if (on) {
            g.setColour(col::accent.withAlpha(0.10f));
            g.fillRoundedRectangle(r, 3.f);
            auto led = r.removeFromTop(3.f).reduced(r.getWidth() * 0.28f, 0).translated(0, 3.f);
            g.setColour(col::accent.withAlpha(0.3f));
            g.fillRoundedRectangle(led.expanded(2.f, 1.5f), 2.f);
            g.setColour(col::accent);
            g.fillRoundedRectangle(led, 1.5f);
        }
        g.setColour(on ? col::accent.withAlpha(0.55f) : (over ? col::dim : col::wellEdge));
        g.drawRoundedRectangle(b.getLocalBounds().toFloat().reduced(1.f), 3.f, down ? 1.6f : 1.f);
    }
    void drawButtonText(juce::Graphics& g, juce::TextButton& b, bool, bool) override {
        g.setFont(getTextButtonFont(b, b.getHeight()));
        g.setColour(b.getToggleState() ? col::accent.brighter(0.4f) : col::dim);
        g.drawText(b.getButtonText(), b.getLocalBounds().withTrimmedTop(4), juce::Justification::centred, false);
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
};

}  // namespace ui
