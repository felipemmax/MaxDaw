#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

namespace maxdaw::ui {

// One of the transport bar's icon buttons; the icon is drawn, not a font glyph.
class TransportButton final : public juce::Button {
 public:
  enum class Icon { Home, Play, Stop, Record, Loop, Metronome };

  TransportButton(Icon icon, const juce::String& tooltip, juce::Colour activeColour);
  void setActive(bool active);

 private:
  void paintButton(juce::Graphics&, bool highlighted, bool down) override;
  Icon icon_;
  juce::Colour activeColour_;
  bool active_ = false;
};

}  // namespace maxdaw::ui
