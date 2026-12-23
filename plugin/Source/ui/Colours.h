#pragma once
#include <juce_graphics/juce_graphics.h>

namespace ui {

namespace col {
inline const juce::Colour plateHi{0xff23272c}, plateLo{0xff16181b}, bg{0xff0e0f11};
inline const juce::Colour well{0xff0a0b0c}, wellEdge{0xff2b3036}, groove{0xff050506};
inline const juce::Colour text{0xffd3d7dc}, dim{0xff7c858f}, faint{0xff464c53}, engrave{0xff5b636c};
inline const juce::Colour accent{0xff6fe3c6}, accentDim{0xff2a5a50};  // phosphor mint
inline const juce::Colour gr{0xfff0b25a}, tp{0xffff7a59}, over{0xffff4d4d}, ok{0xff7fd88b};
inline const juce::Colour level{0xff9db3c4};  // input level: cool slate, distinct from the output's mint
}  // namespace col

}  // namespace ui
