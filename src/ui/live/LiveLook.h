#pragma once

#include <algorithm>
#include <array>

#include <juce_gui_basics/juce_gui_basics.h>

#include "core/live/Instruments.h"
#include "ui/util/LookAndFeel.h"

// The look of the live window: darker and more colourful than the rest of MaxDaw, for it is
// watched, not worked in.
namespace maxdaw::look {

inline const juce::Colour night{0xff0d0f15};       // the window, at its top
inline const juce::Colour deep{0xff11131b};        // and at its bottom
inline const juce::Colour card{0xff181b25};
inline const juce::Colour cardEdge{0xff272c3b};
inline const juce::Colour raised{0xff262b3a};      // buttons, fields
inline const juce::Colour text{0xffeceef5};
inline const juce::Colour textDim{0xff949bb0};
inline const juce::Colour textFaint{0xff636a80};
inline const juce::Colour violet{0xff8f7cf7};
inline const juce::Colour cyan{0xff45c8f0};
inline const juce::Colour record{0xffff5a6e};
inline const juce::Colour solo{0xffffc857};
inline const juce::Colour mute{0xff6d9bff};
inline const juce::Colour good{0xff56d39b};
inline const juce::Colour waits{0xfff7a745};

inline constexpr float kCorner = 9.0f;

inline juce::Colour familyColour(live::Family family, int which) {
  static const std::array<juce::Colour, 11> colours = {
      juce::Colour(0xffff8fb0), juce::Colour(0xff7fdc9a), juce::Colour(0xffffb35c), juce::Colour(0xff8f9fff), juce::Colour(0xff4fd3c3), juce::Colour(0xffefdc74),
      juce::Colour(0xffc48cff), juce::Colour(0xffff8270), juce::Colour(0xff6cc4ff), juce::Colour(0xffa5aec6), juce::Colour(0xffbcc4d8)};
  const juce::Colour base = colours[std::min(static_cast<std::size_t>(family), colours.size() - 1)];
  // Neighbours of one family are told apart, but it stays one.
  constexpr std::array<float, 3> kBrightness = {1.0f, 0.86f, 0.93f};
  return base.withMultipliedBrightness(kBrightness[static_cast<std::size_t>(which) % kBrightness.size()]);
}

inline void drawCard(juce::Graphics& g, juce::Rectangle<int> bounds, juce::Colour edge = cardEdge) {
  const auto area = bounds.toFloat().reduced(0.5f);
  g.setGradientFill(juce::ColourGradient::vertical(card.brighter(0.045f), area.getY(), card, area.getBottom()));
  g.fillRoundedRectangle(area, kCorner);
  g.setColour(edge);
  g.drawRoundedRectangle(area, kCorner, 1.0f);
}

inline juce::Path arrow(juce::Rectangle<float> box) {
  juce::Path path;
  path.addTriangle(box.getX(), box.getY(), box.getX(), box.getBottom(), box.getRight(), box.getCentreY());
  return path;
}

// Where an agent is at work: a light, and who it is.
void drawHand(juce::Graphics&, juce::Point<float> at, const juce::String& by, juce::Colour, int width);

// Where the names end and the music begins, the same in every row of the picture.
struct TimeScale {
  int names = 0;
  int width = 0;
  double seconds = 1;  // that are shown

  static constexpr int kRest = 8;  // behind the end
  static constexpr int namesIn(int width) { return width < 620 ? 172 : 214; }
  float room() const { return static_cast<float>(std::max(1, width - names - kRest)); }
  float xOf(double at) const { return static_cast<float>(names) + static_cast<float>(at / std::max(seconds, 0.1)) * room(); }
  double secondsAt(int x) const { return std::clamp(static_cast<double>(static_cast<float>(x - names) / room()) * seconds, 0.0, seconds); }
};

// Its buttons, fields and menus.
class LiveLookAndFeel final : public ui::MaxDawLookAndFeel {
 public:
  LiveLookAndFeel();
  void drawButtonBackground(juce::Graphics&, juce::Button&, const juce::Colour& backgroundColour, bool highlighted, bool down) override;
  void drawTextEditorOutline(juce::Graphics&, int width, int height, juce::TextEditor&) override;
  void fillTextEditorBackground(juce::Graphics&, int width, int height, juce::TextEditor&) override;
};

}  // namespace maxdaw::look
