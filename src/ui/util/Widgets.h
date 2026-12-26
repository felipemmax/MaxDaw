#pragma once

#include <vector>

#include <juce_gui_basics/juce_gui_basics.h>

namespace maxdaw::ui {

// A small latching button showing one or two letters (M, S, R, FX...), lit in
// `activeColour` when on. It never takes keyboard focus, so Space keeps meaning play.
class ToggleChip final : public juce::Button {
 public:
  ToggleChip(const juce::String& text, juce::Colour activeColour);
  void setActive(bool active);
  bool isActive() const { return active_; }

 private:
  void paintButton(juce::Graphics&, bool highlighted, bool down) override;
  juce::Colour activeColour_;
  bool active_ = false;
};

// A plain text button without keyboard focus.
class FlatButton final : public juce::TextButton {
 public:
  explicit FlatButton(const juce::String& text = {});
};

// A stereo peak meter with fall-back and (optionally) a peak-hold mark. feed() is
// called at the monitor's rate; the component repaints only when something moved.
class LevelMeter final : public juce::Component {
 public:
  explicit LevelMeter(bool peakHold = false);
  void feed(float leftDb, float rightDb);
  void paint(juce::Graphics&) override;
  void mouseDown(const juce::MouseEvent&) override;

 private:
  static constexpr float kFloorDb = -60.0f;
  static constexpr float kCeilingDb = 6.0f;
  static float proportion(float db);

  bool peakHold_;
  float shown_[2] = {-150.0f, -150.0f};
  float held_[2] = {-150.0f, -150.0f};
  int holdTicks_[2] = {0, 0};
  bool clipped_ = false;
};

// Text that breaks into lines at a width.
juce::AttributedString wrappedText(const juce::String& text, const juce::Font& font, juce::Colour colour);
int wrappedHeight(const juce::String& text, const juce::Font& font, int width);

// Paragraphs that wrap, each in its colour. Whoever lays it out asks heightFor(width).
class TextBlock final : public juce::Component {
 public:
  struct Paragraph {
    juce::String text;
    juce::Colour colour;
    bool operator==(const Paragraph&) const = default;
  };
  TextBlock();
  // True when it says something else than before.
  bool set(std::vector<Paragraph> paragraphs);
  int heightFor(int width) const;
  juce::String text() const;  // all of it, for whoever cannot see it
  void paint(juce::Graphics&) override;

 private:
  std::vector<Paragraph> paragraphs_;
};

// Volume in dB with the fader law used by headers and the mixer.
void configureVolumeSlider(juce::Slider& slider, juce::Slider::SliderStyle style);
void configurePanSlider(juce::Slider& slider);
// The model value for a fader position (the bottom of the fader is silence).
double faderToDb(double sliderValue);
double dbToFader(double db);

}  // namespace maxdaw::ui
