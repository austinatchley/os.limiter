// The physical parts of the panel: knobs, keys, displays and milled panels, from pictures rendered in 3D (art/).
// The light on them stays still. What moves or glows (pointers, lamps, text) is drawn on top.
#pragma once
#include <PanelArt.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <cmath>
#include <map>
#include <memory>
#include <tuple>

#include "Colours.h"

namespace ui {

// A picture that is scaled once per size, with every pixel of the original counted: no shimmer on small knobs.
class Picture {
public:
    Picture(const char* data, int size) : original_(juce::ImageFileFormat::loadFrom(data, static_cast<size_t>(size))) {}

    // Draws the `source` part of the picture into `target`.
    void draw(juce::Graphics& g, juce::Rectangle<int> source, juce::Rectangle<float> target) {
        const float pixels = g.getInternalContext().getPhysicalPixelScaleFactor();
        const int width = juce::jmax(1, juce::roundToInt(target.getWidth() * pixels));
        const int height = juce::jmax(1, juce::roundToInt(target.getHeight() * pixels));
        const auto key =
            std::make_tuple(source.getX(), source.getY(), source.getWidth(), source.getHeight(), width, height);
        auto found = scaled_.find(key);
        if (found == scaled_.end()) {
            if (scaled_.size() > 400)  // after many window sizes
                scaled_.clear();
            found = scaled_.emplace(key, shrink(original_.getClippedImage(source), width, height)).first;
        }
        g.drawImage(found->second, target);
    }

    // As a frame: the corners keep their shape, the rest is stretched. `corner` is in points, `density` in pixels per point.
    void drawFrame(juce::Graphics& g, juce::Rectangle<float> target, float corner, float density) {
        const int w = original_.getWidth(), h = original_.getHeight();
        const int c = juce::roundToInt(corner * density);
        const int xs[] = {0, c, w - c, w}, ys[] = {0, c, h - c, h};
        const float left[] = {target.getX(), target.getX() + corner, target.getRight() - corner, target.getRight()};
        const float top[] = {target.getY(), target.getY() + corner, target.getBottom() - corner, target.getBottom()};
        for (int row = 0; row < 3; ++row)
            for (int column = 0; column < 3; ++column)
                draw(
                    g, juce::Rectangle<int>::leftTopRightBottom(xs[column], ys[row], xs[column + 1], ys[row + 1]),
                    juce::Rectangle<float>::leftTopRightBottom(left[column], top[row], left[column + 1], top[row + 1]));
    }

    juce::Rectangle<int> bounds() const { return original_.getBounds(); }

private:
    static juce::Image shrink(juce::Image image, int width, int height) {
        image = image.convertedToFormat(juce::Image::ARGB);
        while (image.getWidth() >= 2 * width && image.getHeight() >= 2 * height)
            image =
                image.rescaled(image.getWidth() / 2, image.getHeight() / 2, juce::Graphics::mediumResamplingQuality);
        return image.rescaled(width, height, juce::Graphics::highResamplingQuality);
    }

    juce::Image original_;
    std::map<std::tuple<int, int, int, int, int, int>, juce::Image> scaled_;
};

struct Parts {
    Picture smallKnob{PanelArt::knobsmall_png, PanelArt::knobsmall_pngSize};
    Picture largeKnob{PanelArt::knoblarge_png, PanelArt::knoblarge_pngSize};
    Picture keyUp{PanelArt::keyup_png, PanelArt::keyup_pngSize};
    Picture keyDown{PanelArt::keydown_png, PanelArt::keydown_pngSize};
    Picture keyLit{PanelArt::keylit_png, PanelArt::keylit_pngSize};
    Picture panel{PanelArt::panel_png, PanelArt::panel_pngSize};
    Picture display{PanelArt::display_png, PanelArt::display_pngSize};
    Picture screw{PanelArt::screw_png, PanelArt::screw_pngSize};
    Picture faceplate{PanelArt::faceplate_jpg, PanelArt::faceplate_jpgSize};
};
using SharedParts = juce::SharedResourcePointer<Parts>;  // one set for all open windows, held by the LookAndFeel

// A window with glass over it, for numbers and meters. `area` is the glass; the bezel lies outside.
inline void drawDisplay(juce::Graphics& g, juce::Rectangle<float> area) {
    SharedParts parts;
    parts->display.drawFrame(g, area.expanded(3), 9, 4);
}

// A lamp's light: a hot core in a soft glow.
inline void drawGlow(juce::Graphics& g, const juce::Path& path, float thickness, juce::Colour colour, float strength) {
    using Stroke = juce::PathStrokeType;
    const auto stroke = [&](float width, float alpha, juce::Colour c) {
        g.setColour(c.withAlpha(alpha));
        g.strokePath(path, Stroke(width, Stroke::curved, Stroke::rounded));
    };
    stroke(thickness * 4.2f, 0.07f * strength, colour);
    stroke(thickness * 2.6f, 0.16f * strength, colour);
    stroke(thickness, 0.95f, colour);
    stroke(thickness * 0.4f, 0.75f * strength, colour.brighter(1.2f));
}

// A section milled into the plate.
inline void drawPanel(juce::Graphics& g, juce::Rectangle<float> area) {
    SharedParts parts;
    parts->panel.drawFrame(g, area.expanded(3), 16, 4);
}

// The metal itself, `area` from its top left corner, with a screw in each corner.
inline void drawFaceplate(juce::Graphics& g, juce::Rectangle<int> area) {
    SharedParts parts;
    parts->faceplate.draw(g, {2 * area.getWidth(), 2 * area.getHeight()}, area.toFloat());
    g.setColour(juce::Colours::white.withAlpha(0.13f));  // the light on the upper edge
    g.fillRect(area.toFloat().removeFromTop(1));
    for (const int x : {area.getX() + 10, area.getRight() - 10})
        for (const int y : {area.getY() + 10, area.getBottom() - 10})
            parts->screw.draw(g, parts->screw.bounds(), juce::Rectangle<int>(17, 17).withCentre({x, y}).toFloat());
}

// The flat top of a key cap, which sits lower when it is down
inline juce::Rectangle<float> keyTop(juce::Rectangle<float> area, bool down) {
    const float h = area.getHeight();
    const float y = (down ? 0.155f : 0.125f) * h;
    return {area.getX() + 3.5f, area.getY() + y, area.getWidth() - 7, 0.68f * h};
}

inline void paintScale(juce::Graphics& g, juce::Point<float> centre, float reach, float from, float to, bool large) {
    const int count = large ? 21 : 11;
    for (int i = 0; i < count; ++i) {
        const float angle = from + (to - from) * static_cast<float>(i) / static_cast<float>(count - 1);
        const bool major = i % 5 == 0;
        g.setColour(col::text.withAlpha(major ? 0.60f : 0.30f));
        g.drawLine({centre.getPointOnCircumference(reach * (major ? 0.95f : 0.965f), angle),
                    centre.getPointOnCircumference(reach, angle)},
                   major ? 1.3f : 0.9f);
    }
}

// A light pipe set into the panel around the knob
inline void paintRing(juce::Graphics& g, juce::Point<float> centre, float radius, float from, float to, float start,
                      float angle, bool over) {
    const juce::PathStrokeType round(3.6f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded);
    juce::Path groove, light;
    groove.addCentredArc(centre.x, centre.y, radius, radius, 0, from, to, true);
    g.setColour(juce::Colours::white.withAlpha(0.09f));
    g.strokePath(groove, round, juce::AffineTransform::translation(0, 0.8f));
    g.setColour(juce::Colour(0xff050607));
    g.strokePath(groove, round);
    if (std::abs(angle - start) < 0.001f)
        return;
    light.addCentredArc(centre.x, centre.y, radius, radius, 0, juce::jmin(start, angle), juce::jmax(start, angle),
                        true);
    drawGlow(g, light, 2.4f, col::accent, over ? 1.5f : 1.0f);
}

// `radius` is that of the knob's foot. The numbers describe the 3D models in art/parts.html.
inline void paintKnob(juce::Graphics& g, juce::Point<float> centre, float radius, float angle, bool large, bool over) {
    constexpr int kTurns = 8;  // pictures from one tooth of the grip to the next
    constexpr float kPictureSize = 2.9f, kPictureCentre = 0.12f, kLean = 0.34f, kCapRadius = 0.828f;
    const float teeth = large ? 64 : 36, height = large ? 0.50f : 0.72f;
    SharedParts parts;
    auto& picture = large ? parts->largeKnob : parts->smallKnob;
    const float inTeeth = angle / juce::MathConstants<float>::twoPi * teeth;
    const int turn = static_cast<int>((inTeeth - std::floor(inTeeth)) * kTurns) % kTurns;
    const int side = picture.bounds().getHeight();
    const float rise = kLean * height * radius;  // seen from above, the cap sits higher than the foot
    const auto foot = centre.translated(0, 0.35f * rise);
    const auto target = juce::Rectangle<float>(kPictureSize * radius, kPictureSize * radius)
                            .withCentre(foot.translated(0, -kPictureCentre * radius));
    picture.draw(g, {turn * side, 0, side, side}, target);

    const auto cap = foot.translated(0, -rise);
    if (over) {
        g.setColour(juce::Colours::white.withAlpha(0.05f));
        g.fillEllipse(juce::Rectangle<float>(2 * kCapRadius * radius, 2 * kCapRadius * radius).withCentre(cap));
    }
    // The pointer: a lamp in a slot milled into the cap
    juce::Path slot;
    slot.startNewSubPath(cap.getPointOnCircumference(radius * 0.40f, angle));
    slot.lineTo(cap.getPointOnCircumference(radius * 0.70f, angle));
    const float width = juce::jmax(1.8f, radius * 0.055f);
    g.setColour(juce::Colours::black.withAlpha(0.75f));
    g.strokePath(slot, juce::PathStrokeType(width * 1.9f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    drawGlow(g, slot, width, col::accent.brighter(0.25f), over ? 1.4f : 1.0f);
}

// A key in its slot, with a lamp in the cap
inline void paintKey(juce::Graphics& g, juce::Rectangle<float> area, bool on, bool over, bool down, bool lamp = true) {
    SharedParts parts;
    auto& cap = on ? parts->keyLit : down ? parts->keyDown : parts->keyUp;
    const float density = static_cast<float>(cap.bounds().getHeight()) / 30;
    cap.drawFrame(g, area, 8, density);
    const auto top = keyTop(area, on || down);
    g.setGradientFill({juce::Colours::white.withAlpha(over ? 0.13f : 0.08f), 0, top.getY(),
                       juce::Colours::black.withAlpha(0.16f), 0, top.getBottom(), false});
    g.fillRoundedRectangle(top, 2.5f);

    if (!lamp)
        return;
    // The lamp: a slot in the cap
    const float width = juce::jlimit(12.0f, 44.0f, 0.3f * area.getWidth());
    const float lampY = top.getY() + 0.19f * top.getHeight();
    juce::Path slot;
    slot.startNewSubPath(area.getCentreX() - width / 2, lampY);
    slot.lineTo(area.getCentreX() + width / 2, lampY);
    const juce::PathStrokeType round(3.2f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded);
    g.setColour(juce::Colours::black.withAlpha(0.6f));
    g.strokePath(slot, round);
    if (on)
        drawGlow(g, slot, 2.0f, col::accent, 1);
}

}  // namespace ui
