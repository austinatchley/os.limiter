// The panel that all os plugins share: brushed metal, milled sections, and the name at the top left.
#pragma once
#include "Theme.h"

namespace ui {

// Holds everything on a panel that never changes, drawn once per window size.
class Plate {
public:
    template <typename PaintSurfaces>
    void draw(juce::Graphics& g, juce::Rectangle<int> area, PaintSurfaces&& paintSurfaces) {
        const float pixels = g.getInternalContext().getPhysicalPixelScaleFactor();
        const int width = juce::roundToInt(pixels * static_cast<float>(area.getWidth()));
        const int height = juce::roundToInt(pixels * static_cast<float>(area.getHeight()));
        if (image_.getWidth() != width || image_.getHeight() != height) {
            image_ = juce::Image(juce::Image::RGB, width, height, false);
            juce::Graphics plate(image_);
            plate.addTransform(juce::AffineTransform::scale(pixels));
            drawFaceplate(plate, area);
            paintSurfaces(plate);
        }
        g.drawImage(image_, area.toFloat());
    }

private:
    juce::Image image_;
};

inline void drawSection(juce::Graphics& g, juce::Rectangle<int> bounds, const juce::String& name) {
    drawPanel(g, bounds.toFloat());
    legend(g, name, bounds.toFloat().reduced(12, 8).removeFromTop(14), col::dim.brighter(0.25f),
           juce::Justification::left, 10.f);
}

// Where a plugin's own mark goes
inline juce::Rectangle<float> markArea() {
    return {20, 14, 30, 30};
}

// "os.<name>" and the version, next to the mark
inline void drawName(juce::Graphics& g, const juce::String& name, const juce::String& version) {
    juce::Rectangle<float> line(64, 12, 400, 34);
    const auto write = [&](const juce::String& text, juce::Font font, juce::Colour colour, float gap) {
        g.setFont(font.withExtraKerningFactor(0.04f));
        g.setColour(colour);
        const float width = juce::GlyphArrangement::getStringWidth(g.getCurrentFont(), text);
        g.drawText(text, line.removeFromLeft(width + gap), juce::Justification::centredLeft);
    };
    write("os.", sans(22, true), col::accent, 1);
    write(name, sans(22), col::text, 16);
    g.setFont(sans(10.5f));
    g.setColour(col::dim);
    g.drawText("by os.10  /  v" + version, line.translated(0, 3), juce::Justification::centredLeft);
}

}  // namespace ui
