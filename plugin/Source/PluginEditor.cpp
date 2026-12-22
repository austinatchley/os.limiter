#include "PluginEditor.h"

using namespace ui;

OsLimiterEditor::Body::Body(OsLimiterProcessor& p) : proc(p) {
    auto& st = proc.apvts;
    gain.attach(st, "input_gain", 0.0,
                "Input gain into the limiter. Glides over 20 ms, so it can be automated without zipper noise.");
    gain.slider.getProperties().set("bipolarFrom", 0.0);
    ceiling.attach(st, "ceiling", -0.6,
                   "Output ceiling in dBTP. Held by a separate oversampled true-peak stage "
                   "(0.5 ms lookahead, Hann-shaped gain), checked against a 16x reference meter.");
    character.attach(
        st, "character", 50.0,
        "Sets how peaks are handled.\n"
        "Left: loud. Short peaks are shaved and the rest of the mix stays up.\n"
        "Right: clean lows. The hold tracks the bass wavelength (5-20 ms) so subs are not modulated within a cycle.");
    output.attach(st, "output_gain", 0.0,
                  "Level after the limiter. Changes loudness only: the limiting stays the same.");
    output.slider.getProperties().set("bipolarFrom", 0.0);  // arc shows the cut: empty at 0 dB
    for (auto* k : {&gain, &ceiling, &output, &character})
        addAndMakeVisible(k);
    match.setClickingTogglesState(true);
    match.setTooltip(
        "Turns the output down by as much as Input is turned up, so you hear what the limiting does "
        "without the added loudness. Adds to Output. Switch it off for the final master.");
    matchAtt = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(st, "gain_match", match);
    addAndMakeVisible(match);

    link = std::make_unique<KeySelector>(
        *st.getParameter("link"), juce::StringArray{"AUTO", "DUAL", "FULL"},
        juce::StringArray{"Correlation-weighted link: the more correlated L and R are, the more the gain is shared "
                          "(50-100 %). Keeps the centre stable without collapsing wide material.",
                          "Independent left/right gain. Most transparent on wide material, but the image can move.",
                          "Fully linked gain: the image never moves, but one side can duck the other."});
    addAndMakeVisible(*link);
    addAndMakeVisible(lcd);
    addAndMakeVisible(history);
    addAndMakeVisible(scope);
    addAndMakeVisible(presetBar);
    addAndMakeVisible(abBar);
    lcd.onReset = [this] {
        proc.resetLoudness.store(true);
    };
    for (auto* m : {&mIn, &mGr, &mTp, &mOut})
        addAndMakeVisible(m);
    mIn.ticks = mOut.ticks = {0, -6, -12, -24, -36};
    mGr.ticks = {0, 3, 6, 9, 12};
    mTp.ticks = {0, 2, 4, 6};
    mIn.setTooltip("Input sample peak, after the Input gain.");
    mGr.setTooltip("Gain reduction of the zero-lookahead stage (peak of both channels).");
    mTp.setTooltip(
        "Extra gain reduction from the true-peak stage. Ideally near zero: it only catches "
        "inter-sample overs the first stage cannot see.");
    mOut.setTooltip(
        "Output true peak (4x oversampled). The mint tick marks the ceiling, moved down by Output and Gain Match.\n"
        "Red: the limiter itself went over its ceiling.");

    auto dev = [&](juce::ComboBox& c, const char* id, const char* tip) {
        if (auto* prm = dynamic_cast<juce::AudioParameterChoice*>(st.getParameter(id)))
            c.addItemList(prm->choices, 1);
        c.setTooltip(tip);
        addAndMakeVisible(c);
        devAtt.push_back(std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment>(st, id, c));
    };
    dev(devSm, "dev_smoother",
        "Gain smoother. Cascade 3 has a continuous second derivative (C2): the gain never changes curvature abruptly.");
    dev(devRel, "dev_release",
        "Release law. A new engine is built off the audio thread and swapped in without a glitch.");
    dev(devWin, "dev_window",
        "Hold window. LF tracked follows the bass half-period; Fixed uses the Character time directly. "
        "LF path adds a second, 500 Hz low-passed detector held 16 ms (x42-dpl style), so bass peaks hold the gain "
        "down a little longer.");
    dev(devDet, "dev_detector",
        "Stage-1 detector. True peak reads 4x-interpolated peaks and adds 10 samples of latency.");
    dev(devTp, "dev_tp",
        "True-peak stage. Soft clip OS clips a 4x oversampled copy first, then the lookahead stage holds the ceiling. "
        "Adds 20 samples of latency.");
}

// footer: five dev switches after the Engine label
static constexpr int kDevX = 90, kDevW = 122, kDevStep = 130;

void OsLimiterEditor::Body::resized() {
    const int top = 60, bot = 440;
    presetBar.setBounds(330, 16, 330, 26);
    abBar.setBounds(kW - 18 - 150, 16, 150, 26);
    secGain = {18, top, 200, bot - top};
    secLoud = {234, top, 396, bot - top};
    secChar = {646, top, 160, 290};
    secLink = {646, top + 302, 160, bot - top - 302};
    secMeter = {822, top, 140, bot - top};
    footer = {18, 452, kW - 36, 52};

    auto inner = [](juce::Rectangle<int> r) {
        return r.reduced(10).withTrimmedTop(18);
    };
    auto g = inner(secGain);
    gain.setBounds(g.removeFromTop(174).reduced(10, 0));
    g.removeFromTop(8);
    auto pair = g.removeFromTop(118);
    ceiling.setBounds(pair.removeFromLeft(pair.getWidth() / 2));
    output.setBounds(pair);
    match.setBounds(g.removeFromBottom(28).withSizeKeepingCentre(150, 28));

    auto l = inner(secLoud);
    lcd.setBounds(l.removeFromTop(142));
    l.removeFromTop(10);
    history.setBounds(l);

    auto c = inner(secChar);
    character.setBounds(c.removeFromTop(176));
    c.removeFromTop(8);
    scope.setBounds(c.withTrimmedBottom(2));
    link->setBounds(inner(secLink).withSizeKeepingCentre(140, 36));

    auto m = inner(secMeter).withTrimmedRight(-4);
    int w = m.getWidth() / 4;
    for (auto* mm : {&mIn, &mGr, &mTp, &mOut})
        mm->setBounds(m.removeFromLeft(w));

    auto f = footer.reduced(16, 0).withTrimmedLeft(kDevX);
    for (auto* c : {&devSm, &devRel, &devWin, &devDet, &devTp}) {
        c->setBounds(f.removeFromLeft(kDevW).withSizeKeepingCentre(kDevW - 14, 22).translated(0, 7));
        f.removeFromLeft(kDevStep - kDevW);
    }
}

static void section(juce::Graphics& g, juce::Rectangle<int> ri, const juce::String& name) {
    auto r = ri.toFloat();
    g.setColour(juce::Colours::black.withAlpha(0.35f));
    g.fillRoundedRectangle(r.translated(0, 2), 8.f);
    juce::ColourGradient face(juce::Colour(0xff202328), r.getX(), r.getY(), juce::Colour(0xff191b1f), r.getX(),
                              r.getBottom(), false);
    g.setGradientFill(face);
    g.fillRoundedRectangle(r, 8.f);
    g.setColour(juce::Colours::white.withAlpha(0.05f));
    g.drawRoundedRectangle(r.reduced(0.5f), 8.f, 1.f);
    g.setColour(juce::Colours::white.withAlpha(0.08f));
    g.drawHorizontalLine((int)r.getY() + 1, r.getX() + 8, r.getRight() - 8);
    legend(g, name, r.reduced(12, 8).removeFromTop(12), col::dim, juce::Justification::left, 10.f);
}

void OsLimiterEditor::Body::paint(juce::Graphics& g) {
    using namespace juce;
    auto r = getLocalBounds().toFloat();
    // faceplate: brushed-metal-ish vertical gradient with a faint horizontal grain
    g.setGradientFill(ColourGradient(col::plateHi, 0, 0, col::plateLo, 0, r.getBottom(), false));
    g.fillAll();
    Random rnd(7);
    for (int y = 0; y < kH; y += 2) {
        g.setColour(Colours::white.withAlpha(0.006f + 0.008f * rnd.nextFloat()));
        g.drawHorizontalLine(y, 0, (float)kW);
    }

    // header: mark + name + engine summary
    auto hdr = Rectangle<float>(18, 12, kW - 36.f, 34);
    auto mark = hdr.removeFromLeft(34).reduced(2);
    g.setColour(col::well);
    g.fillRoundedRectangle(mark, 6.f);
    g.setColour(col::accentDim);
    g.drawRoundedRectangle(mark, 6.f, 1.f);
    Path s;  // the mark: a smoothstep - the shape of a C2 gain transition
    auto mi = mark.reduced(7);
    for (int i = 0; i <= 24; ++i) {
        float t = i / 24.f, y = t * t * t * (t * (t * 6 - 15) + 10);
        Point<float> pt(mi.getX() + t * mi.getWidth(), mi.getBottom() - y * mi.getHeight());
        if (i == 0)
            s.startNewSubPath(pt);
        else
            s.lineTo(pt);
    }
    g.setColour(col::accent);
    g.strokePath(s, PathStrokeType(2.f, PathStrokeType::curved, PathStrokeType::rounded));
    hdr.removeFromLeft(12);
    g.setFont(sans(22.f, true).withExtraKerningFactor(0.04f));
    float wOs = GlyphArrangement::getStringWidth(g.getCurrentFont(), "os.");
    g.setColour(col::accent);
    g.drawText("os.", hdr.removeFromLeft(wOs + 1), Justification::centredLeft);
    g.setColour(col::text);
    g.setFont(sans(22.f).withExtraKerningFactor(0.04f));
    g.drawText("limiter", hdr.removeFromLeft(80), Justification::centredLeft);
    g.setColour(col::dim);
    g.setFont(sans(10.5f));
    g.drawText("by os.10  /  v" JucePlugin_VersionString, hdr.removeFromLeft(120).translated(2, 3),
               Justification::centredLeft);

    section(g, secGain, "Gain");
    section(g, secLoud, "Loudness  /  Gain reduction");
    section(g, secChar, "Character");
    section(g, secLink, "Stereo link");
    section(g, secMeter, "Meters");

    // footer ribbon
    auto f = footer.toFloat();
    g.setColour(Colours::black.withAlpha(0.25f));
    g.fillRoundedRectangle(f, 8.f);
    g.setColour(Colours::white.withAlpha(0.04f));
    g.drawRoundedRectangle(f.reduced(0.5f), 8.f, 1.f);
    legend(g, "Engine", f.withTrimmedLeft(16).removeFromLeft(90).withTrimmedBottom(14), col::dim,
           Justification::centredLeft, 10.f);
    g.setColour(col::faint);
    g.setFont(sans(9.f));
    g.drawText("developer A/B", f.withTrimmedLeft(16).removeFromLeft(90).withTrimmedTop(18),
               Justification::centredLeft);
    int x = 18 + 16 + kDevX;
    for (auto* n : {"Smoother", "Release", "Hold window", "Detector", "TP stage"}) {
        legend(g, n, Rectangle<float>((float)x + 7, f.getY() + 5, (float)kDevW, 12), col::faint, Justification::left,
               8.5f);
        x += kDevStep;
    }
    // latency changes with the Detector and TP stage switches, so it is shown, not a fixed claim
    double fs = proc.sampleRate();
    int lat = proc.getLatencySamples();
    StringArray chips{"LATENCY " + String(lat * 1000.0 / fs, 2) + " ms", String(fs / 1000.0, 1) + " kHz"};
    auto cr = f.reduced(14, 0);
    g.setFont(sans(9.f, true).withExtraKerningFactor(0.08f));
    for (int i = chips.size(); --i >= 0;) {
        float w = GlyphArrangement::getStringWidth(g.getCurrentFont(), chips[i]) + 16;
        auto c = cr.removeFromRight(w).withSizeKeepingCentre(w, 18).translated(0, 6);
        cr.removeFromRight(5);
        g.setColour(col::well);
        g.fillRoundedRectangle(c, 9.f);
        g.setColour(col::wellEdge);
        g.drawRoundedRectangle(c, 9.f, 1.f);
        g.setColour(i == 0 ? col::accent.withAlpha(0.8f) : col::dim);
        g.drawText(chips[i], c, Justification::centred);
    }
}

OsLimiterEditor::OsLimiterEditor(OsLimiterProcessor& p) : AudioProcessorEditor(&p), proc(p), body(p) {
    addAndMakeVisible(body);
    setLookAndFeel(&lnf);  // after adding children so slider text boxes are rebuilt by our L&F
    tips.setLookAndFeel(&lnf);
    body.setBounds(0, 0, kW, kH);
    setResizable(true, true);
    setResizeLimits(kW * 3 / 4, kH * 3 / 4, kW * 2, kH * 2);
    getConstrainer()->setFixedAspectRatio((double)kW / kH);
    setSize(kW, kH);
    startTimerHz(60);
}

OsLimiterEditor::~OsLimiterEditor() {
    tips.setLookAndFeel(nullptr);
    setLookAndFeel(nullptr);
}

void OsLimiterEditor::resized() {
    body.setTransform(juce::AffineTransform::scale((float)getWidth() / kW, (float)getHeight() / kH));
}

void OsLimiterEditor::updateResponse() {
    osl::Config cfg = proc.buildConfig();
    juce::String key;
    for (auto* id : {"character", "dev_smoother", "dev_release", "dev_window", "dev_detector", "dev_tp"})
        key << proc.apvts.getRawParameterValue(id)->load() << ";";
    if (key == responseKey)
        return;
    responseKey = key;

    const double fs = 48000;
    const int n = (int)(0.14 * fs), burst = (int)(0.07 * fs), fade = (int)(0.004 * fs);
    cfg.inputGainDb = 0;
    cfg.ceilingDb = -0.6;
    osl::Limiter lim;
    lim.prepare(fs, n, cfg);
    std::vector<float> L((size_t)n), R((size_t)n), wave((size_t)n), gr((size_t)n);
    const double amp = std::pow(10.0, (cfg.ceilingDb + 3.0) / 20.0);
    for (int i = 0; i < n; ++i) {
        double env = i >= burst ? 0.0 : std::min({1.0, (double)i / fade, (double)(burst - i) / fade});
        env = 0.5 - 0.5 * std::cos(juce::MathConstants<double>::pi * env);
        double v = amp * env * std::sin(2 * juce::MathConstants<double>::pi * 55.0 * i / fs);
        L[(size_t)i] = R[(size_t)i] = (float)v;
        wave[(size_t)i] = (float)(v / amp);
    }
    lim.process(L.data(), R.data(), n);
    const double* g = lim.grTrace(0);
    for (int i = 0; i < n; ++i)
        gr[(size_t)i] = (float)g[i];
    body.scope.setData(std::move(wave), std::move(gr), 140.f);
}

void OsLimiterEditor::timerCallback() {
    updateResponse();
    constexpr float dt = 1.f / 60.f, fallLevel = 24.f * dt, fallGr = 18.f * dt;
    static constexpr int holdFrames = 90;  // static: MSVC will not capture a constexpr local
    auto ballistic = [](float& disp, float v, float fall) {
        disp = v > disp ? v : std::max(v, disp - fall);
    };
    auto peakHold = [](float& pk, int& hold, float v, float fall) {
        if (v >= pk) {
            pk = v;
            hold = holdFrames;
        } else if (hold > 0)
            --hold;
        else
            pk -= fall;
    };
    float in = proc.inDb.take(), out = proc.outTpDb.take(), gr = proc.grDb.take(), tp = proc.tpGrDb.take(),
          lim = proc.limTpDb.take();
    ballistic(inD, in, fallLevel);
    ballistic(outD, out, fallLevel);
    ballistic(grD, gr, fallGr);
    ballistic(tpD, tp, fallGr);
    peakHold(inPk, inHold, inD, fallLevel);
    peakHold(outPk, outHold, outD, fallLevel);
    peakHold(grPk, grHold, grD, fallGr);
    peakHold(tpPk, tpHold, tpD, fallGr);
    peakHold(limPk, limHold, lim, fallLevel);
    if (proc.resetLoudness.load())
        outTpMax = limTpMax = -100;
    outTpMax = std::max(outTpMax, out);
    limTpMax = std::max(limTpMax, lim);

    // The ceiling is checked on the limiter's own output; the panels draw it where it lands after
    // Output and Gain Match.
    const float limCeil = proc.apvts.getRawParameterValue("ceiling")->load(), trim = proc.outGainDb.load();
    const float ceil = limCeil + trim;
    const bool over = limPk > limCeil + 0.05f;
    const bool matching = proc.apvts.getRawParameterValue("gain_match")->load() > 0.5f;
    const float matchDb = std::max(0.f, proc.apvts.getRawParameterValue("input_gain")->load());
    body.match.setButtonText(matching && matchDb > 0.05f ? "MATCH  -" + juce::String(matchDb, 1) + " dB"
                                                         : juce::String("GAIN MATCH"));
    corrS += 0.15f * (proc.corr.load() - corrS);
    lamS += 0.25f * (proc.linkLambda.load() - lamS);

    Readings r;
    r.lufsM = proc.lufsM.load();
    r.lufsS = proc.lufsS.load();
    r.lufsI = proc.lufsI.load();
    r.grNow = grD;
    r.grPeak = grPk;
    r.tpGrNow = tpD;
    r.outTpNow = outD;
    r.outTpMax = outTpMax;
    r.inNow = inD;
    r.overCeiling = limTpMax > limCeil + 0.05f;
    r.windowMs = proc.windowMs.load();
    r.lambda = lamS;
    r.corr = corrS;
    body.lcd.set(r);
    body.presetBar.refresh();
    body.abBar.refresh();
    body.history.push(inD, outD, grD, tpD, ceil, trim < -0.05f);
    body.mIn.set(inD, inPk);
    body.mGr.set(grD, grPk);
    body.mTp.set(tpD, tpPk);
    body.mOut.set(outD, outPk, ceil, over);
    if (const int lat = proc.getLatencySamples(); lat != shownLatency) {
        shownLatency = lat;
        body.repaint();
    }  // footer chip
}
