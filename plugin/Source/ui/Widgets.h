#pragma once
#include <juce_audio_processors/juce_audio_processors.h>

#include <array>
#include <functional>

#include "Theme.h"

namespace ui {

// Everything the instrument panels show, sampled once per UI frame.
struct Readings {
    float lufsM = -100, lufsS = -100, lufsI = -100;
    float grNow = 0, grPeak = 0, tpGrNow = 0, outTpNow = -100, outTpMax = -100, inNow = -100;
    float windowMs = 0, lambda = 0, corr = 1;
    bool overCeiling = false;  // the limiter exceeded its ceiling since the last reset (checked before Output)
    double fs = 48000;
    int latency = 0;
};

inline juce::String fmtLufs(float v) {
    return v <= -70 ? juce::String("--.-") : juce::String(v, 1);
}
inline juce::String fmtDb(float v, int dp = 1) {
    return v <= -99 ? juce::String("-inf") : juce::String(v, dp);
}

// ------------------------------------------------------------------------------------- LCD
class Lcd : public juce::Component, public juce::SettableTooltipClient {
public:
    std::function<void()> onReset;
    Lcd() {
        setTooltip(
            "Loudness (ITU-R BS.1770-4, measured at the output) and engine telemetry.\n"
            "Click: cycle the main readout.  Double-click: reset Integrated and True-peak max.");
    }
    void set(const Readings& r) {
        rd = r;
        repaint();
    }

    void mouseUp(const juce::MouseEvent& e) override {
        if (e.getNumberOfClicks() == 1) {
            mode = (mode + 1) % 3;
            repaint();
        }
    }
    void mouseDoubleClick(const juce::MouseEvent&) override {
        mode = (mode + 2) % 3;
        if (onReset)
            onReset();
    }

    void paint(juce::Graphics& g) override {
        using namespace juce;
        auto r = getLocalBounds().toFloat();
        drawWell(g, r, 7.f);
        auto glass = r.reduced(3.f);
        ColourGradient bg(Colour(0xff0b1312), glass.getX(), glass.getY(), Colour(0xff060908), glass.getX(),
                          glass.getBottom(), false);
        g.setGradientFill(bg);
        g.fillRoundedRectangle(glass, 5.f);
        // faint pixel grid of a backlit display
        g.setColour(col::accent.withAlpha(0.025f));
        for (float y = glass.getY() + 2; y < glass.getBottom(); y += 3)
            g.drawHorizontalLine((int)y, glass.getX() + 4, glass.getRight() - 4);

        auto in = glass.reduced(14.f, 10.f);
        auto tele = in.removeFromBottom(16.f);
        in.removeFromBottom(6.f);
        auto right = in.removeFromRight(in.getWidth() * 0.47f);

        static const char* names[] = {"SHORT-TERM", "MOMENTARY", "INTEGRATED"};
        float main = mode == 0 ? rd.lufsS : mode == 1 ? rd.lufsM : rd.lufsI;
        auto lab = in.removeFromTop(14.f);
        g.setColour(col::accent.withAlpha(0.65f));
        g.setFont(sans(10.f, true).withExtraKerningFactor(0.15f));
        g.drawText(names[mode], lab, Justification::left);
        for (int i = 0; i < 3; ++i) {  // page dots
            g.setColour(i == mode ? col::accent : col::accentDim);
            g.fillEllipse(lab.getRight() - 30 + i * 9.f, lab.getCentreY() - 2, 4, 4);
        }
        auto big = in.withTrimmedRight(4);
        glow(g, fmtLufs(main), big.withTrimmedBottom(10), mono(46.f, true), Justification::centredLeft);
        g.setColour(col::accent.withAlpha(0.6f));
        g.setFont(sans(12.f, true));
        g.drawText("LUFS", big.removeFromBottom(16), Justification::bottomLeft);

        // right column: secondary readouts
        g.setColour(col::accentDim);
        g.drawVerticalLine((int)right.getX() - 8, right.getY() + 2, right.getBottom() - 2);
        float rowH = right.getHeight() / 4.f;
        auto row = [&](const char* k, const String& v, const char* u, Colour c) {
            auto rr = right.removeFromTop(rowH);
            g.setColour(col::accent.withAlpha(0.55f));
            g.setFont(sans(9.5f, true).withExtraKerningFactor(0.12f));
            g.drawText(k, rr.removeFromLeft(rr.getWidth() * 0.42f), Justification::centredLeft);
            auto ur = rr.removeFromRight(36);
            g.setColour(c);
            g.setFont(mono(17.f, true));
            g.drawText(v, rr, Justification::centredRight);
            g.setColour(c.withAlpha(0.55f));
            g.setFont(sans(9.5f));
            g.drawText(u, ur.withTrimmedLeft(4), Justification::centredLeft);
        };
        int other1 = mode == 0 ? 1 : 0, other2 = mode == 2 ? 1 : 2;
        float lv[] = {rd.lufsS, rd.lufsM, rd.lufsI};
        static const char* shortNames[] = {"SHORT", "MOMENT.", "INTEGR."};
        row(shortNames[other1], fmtLufs(lv[other1]), "LUFS", col::accent);
        row(shortNames[other2], fmtLufs(lv[other2]), "LUFS", col::accent);
        row("TP MAX", fmtDb(rd.outTpMax, 2), "dBTP", rd.overCeiling ? col::over : col::accent);
        row("GAIN RED.", String(rd.grPeak, 1), "dB", col::gr);

        // telemetry strip: the engine's live internal state
        g.setColour(col::accentDim);
        g.drawHorizontalLine((int)tele.getY() - 4, tele.getX(), tele.getRight());
        auto chip = [&](const String& k, const String& v, float w) {
            auto c = tele.removeFromLeft(w);
            g.setFont(sans(9.5f, true).withExtraKerningFactor(0.1f));
            g.setColour(col::accent.withAlpha(0.5f));
            float kw = GlyphArrangement::getStringWidth(g.getCurrentFont(), k) + 6;
            g.drawText(k, c.removeFromLeft(kw), Justification::centredLeft);
            g.setFont(mono(11.5f));
            g.setColour(col::accent.withAlpha(0.9f));
            g.drawText(v, c, Justification::centredLeft);
        };
        float cw = tele.getWidth() / 4.f;
        chip("HOLD", rd.windowMs > 0 ? String(rd.windowMs, 1) + " ms" : String("off"), cw);
        chip("LINK", String(roundToInt(rd.lambda * 100)) + " %", cw);
        chip("CORR", (rd.corr >= 0 ? "+" : "") + String(rd.corr, 2), cw);
        chip("TP", rd.tpGrNow > 0.01f ? String("-") + String(rd.tpGrNow, 2) : String("idle"), cw);

        // glass reflection
        ColourGradient refl(Colours::white.withAlpha(0.045f), glass.getX(), glass.getY(), Colours::transparentWhite,
                            glass.getX(), glass.getY() + glass.getHeight() * 0.45f, false);
        g.setGradientFill(refl);
        g.fillRoundedRectangle(glass, 5.f);
    }

private:
    static void glow(juce::Graphics& g, const juce::String& s, juce::Rectangle<float> r, juce::Font f,
                     juce::Justification j) {
        g.setFont(f);
        g.setColour(col::accent.withAlpha(0.10f));
        for (auto d : {juce::Point<float>(-1.5f, 0), {1.5f, 0}, {0, -1.5f}, {0, 1.5f}})
            g.drawText(s, r.translated(d.x, d.y), j, false);
        g.setColour(col::accent.brighter(0.25f));
        g.drawText(s, r, j, false);
    }
    Readings rd;
    int mode = 0;
};

// ------------------------------------------------------------------- scrolling GR history
class History : public juce::Component, public juce::SettableTooltipClient {
public:
    static constexpr int N = 480;  // 8 s at 60 Hz
    static constexpr float kLevelLo = -30.f, kGrRange = 12.f;
    History() {
        setTooltip(
            "Last 8 s. Grey: output true-peak level (input as outline).  Amber, from the top: gain reduction "
            "of the zero-lookahead stage.  Coral: extra reduction applied by the true-peak stage.");
    }
    void push(float inDb, float outDb, float gr, float tpGr, float ceiling, bool trimmed) {
        buf[(size_t)pos] = {inDb, outDb, gr, tpGr};
        pos = (pos + 1) % N;
        ceil = ceiling;
        shifted = trimmed;
        filled = std::min(filled + 1, N);
        repaint();
    }
    void paint(juce::Graphics& g) override {
        using namespace juce;
        auto r = getLocalBounds().toFloat();
        drawWell(g, r, 7.f);
        auto inner = r.reduced(3.f);
        auto plot = inner.withTrimmedRight(28.f).withTrimmedLeft(6.f).withTrimmedBottom(14.f).withTrimmedTop(6.f);
        float W = plot.getWidth(), H = plot.getHeight(), x0 = plot.getX(), y0 = plot.getY();
        auto yLevel = [&](float db) {
            return y0 + H * (1.f - jlimit(0.f, 1.f, (db - kLevelLo) / -kLevelLo));
        };
        auto yGr = [&](float db) {
            return y0 + H * jlimit(0.f, 1.f, db / kGrRange);
        };
        auto colX = [&](int i) {
            return x0 + W * (float)i / (N - 1);
        };
        auto at = [&](int i) -> const Col& {
            return buf[(size_t)((pos + i) % N)];
        };

        // grid: GR scale on the right, time every 2 s along the bottom
        g.setFont(mono(9.f));
        for (int d = 3; d <= 12; d += 3) {
            float y = yGr((float)d);
            g.setColour(Colours::white.withAlpha(0.04f));
            g.drawHorizontalLine((int)y, x0, plot.getRight());
            g.setColour(col::dim.withAlpha(0.8f));
            g.drawText(String(d), Rectangle<float>(plot.getRight() + 5, y - 6, 22, 12), Justification::centredLeft);
        }
        g.setColour(col::gr.withAlpha(0.7f));
        g.setFont(sans(8.5f, true).withExtraKerningFactor(0.08f));
        g.drawText("GR", Rectangle<float>(plot.getRight() + 5, y0 - 1, 22, 10), Justification::centredLeft);
        g.setFont(mono(8.5f));
        for (int s = 2; s <= 6; s += 2) {  // N columns span 8 s
            float x = x0 + W * (1.f - s / 8.f);
            g.setColour(Colours::white.withAlpha(0.035f));
            g.drawVerticalLine((int)x, y0, y0 + H);
            g.setColour(col::faint.brighter(0.2f));
            g.drawText("-" + String(s) + " s", Rectangle<float>(x - 20, y0 + H + 2, 40, 11), Justification::centred);
        }

        const int first = N - filled;  // oldest column that holds data
        if (filled >= 2) {
            Path out, inl, gr, tp, grLine;
            out.startNewSubPath(colX(first), y0 + H);
            gr.startNewSubPath(colX(first), y0);
            for (int i = first; i < N; ++i) {
                auto& c = at(i);
                float x = colX(i);
                out.lineTo(x, yLevel(c.out));
                if (i == first) {
                    inl.startNewSubPath(x, yLevel(c.in));
                    grLine.startNewSubPath(x, yGr(c.gr));
                } else {
                    inl.lineTo(x, yLevel(c.in));
                    grLine.lineTo(x, yGr(c.gr));
                }
                gr.lineTo(x, yGr(c.gr));
                if (i == first)
                    tp.startNewSubPath(x, yGr(c.gr + c.tp));
                else
                    tp.lineTo(x, yGr(c.gr + c.tp));
            }
            for (int i = N - 1; i >= first; --i)
                tp.lineTo(colX(i), yGr(at(i).gr));  // band between the two
            tp.closeSubPath();
            out.lineTo(colX(N - 1), y0 + H);
            out.closeSubPath();
            gr.lineTo(colX(N - 1), y0);
            gr.closeSubPath();

            // output level: quiet slate area with a lit top edge; input as a faint outline
            g.setGradientFill(ColourGradient(Colour(0xff4a535c).withAlpha(0.42f), x0, y0,
                                             Colour(0xff252a2f).withAlpha(0.18f), x0, y0 + H, false));
            g.fillPath(out);
            g.setColour(Colours::white.withAlpha(0.14f));
            g.strokePath(inl, PathStrokeType(0.8f));

            // true-peak stage: the extra reduction as a soft band under the amber line
            g.setColour(col::tp.withAlpha(0.38f));
            g.fillPath(tp);
            // stage-1 gain reduction from the top: soft fill, glowing line
            g.setGradientFill(
                ColourGradient(col::gr.withAlpha(0.34f), x0, y0, col::gr.withAlpha(0.02f), x0, y0 + H * 0.6f, false));
            g.fillPath(gr);
            g.setColour(col::gr.withAlpha(0.18f));
            g.strokePath(grLine, PathStrokeType(4.f, PathStrokeType::curved, PathStrokeType::rounded));
            g.setColour(col::gr);
            g.strokePath(grLine, PathStrokeType(1.4f, PathStrokeType::curved, PathStrokeType::rounded));
        }

        // ceiling reference with its label in a pill at the right end
        float yc = yLevel(ceil);
        Path dash, line;
        float dl[] = {3.f, 3.f};
        line.startNewSubPath(x0, yc);
        line.lineTo(plot.getRight(), yc);
        PathStrokeType(1.f).createDashedStroke(dash, line, dl, 2);
        g.setColour(col::accent.withAlpha(0.5f));
        g.fillPath(dash);
        g.setFont(mono(9.f, true));
        auto txt = (shifted ? "OUT CEIL " : "CEIL ") + String(ceil, 1);
        float tw = GlyphArrangement::getStringWidth(g.getCurrentFont(), txt) + 10;
        auto pill = Rectangle<float>(plot.getRight() - tw - 4, yc + 3, tw, 13);
        g.setColour(col::well.withAlpha(0.85f));
        g.fillRoundedRectangle(pill, 6.5f);
        g.setColour(col::accent.withAlpha(0.8f));
        g.drawText(txt, pill, Justification::centred);
    }

private:
    struct Col {
        float in = -100, out = -100, gr = 0, tp = 0;
    };
    std::array<Col, N> buf{};
    int pos = 0, filled = 0;
    float ceil = -0.6f;
    bool shifted = false;
};

// ------------------------------------------------------------------------ segmented meter
class Meter : public juce::Component, public juce::SettableTooltipClient {
public:
    enum Kind { Level, Reduction };
    Meter(juce::String t, Kind k, float lo_, float hi_, juce::Colour c)
        : lo(lo_), hi(hi_), title(std::move(t)), kind(k), colour(c) {}
    void set(float v, float peak, float marker = 1e9f, bool isOver = false) {
        val = v;
        pk = peak;
        mark = marker;
        over = isOver;
        repaint();
    }
    float lo, hi;

    void paint(juce::Graphics& g) override {
        using namespace juce;
        auto r = getLocalBounds().toFloat();
        legend(g, title, r.removeFromBottom(14).withTrimmedLeft(6), col::dim, Justification::centred, 9.5f);
        auto num = r.removeFromTop(16);
        g.setColour(over ? col::over : (kind == Reduction ? colour : col::text));
        g.setFont(mono(11.f, true));
        g.drawText(kind == Reduction ? String(pk, 1) : fmtDb(pk, 1), num.withTrimmedLeft(6), Justification::centred);
        r.removeFromTop(3);
        auto well = r.removeFromRight(14.f).translated(-2.f, 0);
        drawWell(g, well, 3.f);
        auto bar = well.reduced(3.f);
        int nseg = jmax(8, (int)(bar.getHeight() / 4.f));
        float sh = bar.getHeight() / nseg;
        auto frac = [&](float v) {
            return jlimit(0.f, 1.f, (v - lo) / (hi - lo));
        };
        float fv = frac(val), fp = frac(pk);
        for (int i = 0; i < nseg; ++i) {
            float t0 = (float)i / nseg, t1 = (float)(i + 1) / nseg;
            // Level fills bottom-up, Reduction fills top-down
            float y = kind == Level ? bar.getBottom() - (i + 1) * sh : bar.getY() + i * sh;
            auto seg = Rectangle<float>(bar.getX(), y + 0.6f, bar.getWidth(), sh - 1.2f);
            float dbAt = lo + (hi - lo) * (t0 + t1) * 0.5f;
            Colour c = colour;
            bool lit = t1 <= fv + 0.5f / nseg;
            bool peakSeg = fp > t0 && fp <= t1;
            // above the marker: lit red only for a real over, not while the bar falls after Output is lowered
            if (kind == Level && dbAt > mark)
                c = over || !(lit || peakSeg) ? col::over : col::gr;
            else if (kind == Level && dbAt > mark - 3)
                c = col::gr;
            // lit segments brighten along the scale, so the bar reads as one gradient
            float shade = 0.62f + 0.38f * (t0 + t1) * 0.5f;
            g.setColour(lit ? c.withMultipliedBrightness(shade) : (peakSeg ? c.brighter(0.15f) : c.withAlpha(0.06f)));
            g.fillRoundedRectangle(seg, 0.8f);
        }
        if (mark < hi && mark > lo) {  // ceiling marker
            float y = bar.getBottom() - frac(mark) * bar.getHeight();
            g.setColour(col::accent);
            g.fillRect(well.getX() - 4, y - 0.75f, well.getWidth() + 6, 1.5f);
        }
        // scale
        g.setFont(mono(8.5f));
        g.setColour(col::dim.withAlpha(0.75f));
        for (float d : ticks) {
            float f = frac(d),
                  y = kind == Level ? bar.getBottom() - f * bar.getHeight() : bar.getY() + f * bar.getHeight();
            g.drawText(String(std::abs((int)d)), Rectangle<float>(well.getX() - 18, y - 5, 15, 10),
                       Justification::centredRight);
        }
    }
    std::vector<float> ticks;

private:
    juce::String title;
    Kind kind;
    juce::Colour colour;
    float val = -100, pk = -100, mark = 1e9f;
    bool over = false;
};

// ------------------------------------------- gain response of the actual engine to a bass burst
class ResponseScope : public juce::Component, public juce::SettableTooltipClient {
public:
    ResponseScope() {
        setTooltip(
            "Gain response, computed by running the current engine on a 55 Hz burst 3 dB over the ceiling. "
            "Short hold: gain ripples inside each bass cycle (distortion). Long hold: one smooth movement.");
    }
    void setData(std::vector<float> wave, std::vector<float> grDb, float msTotal) {
        x = std::move(wave);
        gr = std::move(grDb);
        ms = msTotal;
        repaint();
    }
    void paint(juce::Graphics& g) override {
        using namespace juce;
        auto r = getLocalBounds().toFloat();
        drawWell(g, r, 5.f);
        auto p = r.reduced(6.f, 5.f);
        if (gr.empty())
            return;
        const float range = 6.f;
        size_t n = gr.size();
        auto X = [&](size_t i) {
            return p.getX() + p.getWidth() * (float)i / (float)(n - 1);
        };
        g.setColour(Colours::white.withAlpha(0.04f));
        for (float d = 2; d < range; d += 2)
            g.drawHorizontalLine((int)(p.getY() + p.getHeight() * d / range), p.getX(), p.getRight());
        auto foot = p.removeFromBottom(10.f);
        Path w;
        float mid = p.getCentreY() + p.getHeight() * 0.12f, amp = p.getHeight() * 0.3f;
        for (size_t i = 0; i < n; ++i) {
            float y = mid - amp * x[i];
            if (i == 0)
                w.startNewSubPath(X(i), y);
            else
                w.lineTo(X(i), y);
        }
        g.setColour(Colours::white.withAlpha(0.16f));
        g.strokePath(w, PathStrokeType(1.f));
        Path c, a;
        a.startNewSubPath(p.getX(), p.getY());
        for (size_t i = 0; i < n; ++i) {
            float y = p.getY() + p.getHeight() * jlimit(0.f, 1.f, gr[i] / range);
            if (i == 0)
                c.startNewSubPath(X(i), y);
            else
                c.lineTo(X(i), y);
            a.lineTo(X(i), y);
        }
        a.lineTo(p.getRight(), p.getY());
        a.closeSubPath();
        g.setColour(col::gr.withAlpha(0.22f));
        g.fillPath(a);
        g.setColour(col::gr);
        g.strokePath(c, PathStrokeType(1.4f));
        g.setFont(sans(8.f, true));
        g.setColour(col::faint);
        g.drawText("GAIN RESPONSE", foot, Justification::bottomLeft);
        g.drawText("55 Hz  /  " + String(roundToInt(ms)) + " ms", foot, Justification::bottomRight);
    }

private:
    std::vector<float> x, gr;
    float ms = 0;
};

// ------------------------------------------------------------------------ titled knob
class Knob : public juce::Component {
public:
    juce::Slider slider{juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow};
    Knob(juce::String t, juce::String lc = {}, juce::String rc = {})
        : title(std::move(t)), left(std::move(lc)), right(std::move(rc)) {
        slider.setRotaryParameters(juce::MathConstants<float>::pi * 1.25f, juce::MathConstants<float>::pi * 2.75f,
                                   true);
        slider.setMouseDragSensitivity(220);
        slider.setVelocityBasedMode(false);
        addAndMakeVisible(slider);
    }
    void attach(juce::AudioProcessorValueTreeState& st, const juce::String& id, double resetTo, juce::String tip) {
        att = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(st, id, slider);
        slider.setDoubleClickReturnValue(true, resetTo);
        slider.setTooltip(tip + "\n\nDrag (shift for fine), double-click to reset, click the value to type.");
    }
    void resized() override { slider.setBounds(getLocalBounds().withTrimmedTop(title.isNotEmpty() ? 18 : 0)); }
    void paint(juce::Graphics& g) override {
        if (title.isNotEmpty())
            legend(g, title, getLocalBounds().removeFromTop(14).toFloat(), col::text, juce::Justification::centred,
                   11.f);
        auto tb = slider.getBounds().removeFromBottom(20).withSizeKeepingCentre(84, 19).toFloat();
        drawWell(g, tb, 3.f);
        if (left.isNotEmpty()) {
            auto r = slider.getBounds().toFloat();
            auto row = juce::Rectangle<float>(r.getX(), r.getBottom() - 36, r.getWidth(), 12);
            g.setFont(sans(8.5f, true).withExtraKerningFactor(0.1f));
            g.setColour(col::faint);
            g.drawText(left, row, juce::Justification::left);
            g.drawText(right, row, juce::Justification::right);
        }
    }

private:
    juce::String title, left, right;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> att;
};

// ------------------------------------------------- choice parameter as illuminated keys
class KeySelector : public juce::Component {
public:
    KeySelector(juce::RangedAudioParameter& p, juce::StringArray labels, juce::StringArray tips) {
        for (int i = 0; i < labels.size(); ++i) {
            auto* b = keys.add(new juce::TextButton(labels[i]));
            b->setClickingTogglesState(false);
            b->setTooltip(tips[i]);
            b->onClick = [this, i] {
                att->setValueAsCompleteGesture((float)i);
            };
            addAndMakeVisible(b);
        }
        att = std::make_unique<juce::ParameterAttachment>(p, [this](float v) {
            for (int i = 0; i < keys.size(); ++i)
                keys[i]->setToggleState(juce::roundToInt(v) == i, juce::dontSendNotification);
        });
        att->sendInitialUpdate();
    }
    void resized() override {
        auto r = getLocalBounds();
        int w = r.getWidth() / juce::jmax(1, keys.size());
        for (auto* k : keys)
            k->setBounds(r.removeFromLeft(w).reduced(2, 0));
    }

private:
    juce::OwnedArray<juce::TextButton> keys;
    std::unique_ptr<juce::ParameterAttachment> att;
};

}  // namespace ui
