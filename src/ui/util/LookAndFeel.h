#pragma once

#include <memory>

#include <juce_gui_basics/juce_gui_basics.h>

namespace maxdaw::ui {

// The application's dark look, built on the shared palette in ui/Theme.h.
class MaxDawLookAndFeel final : public juce::LookAndFeel_V4 {
 public:
  MaxDawLookAndFeel();

  juce::Font getTextButtonFont(juce::TextButton&, int buttonHeight) override;
  juce::Font getLabelFont(juce::Label&) override;
  juce::Font getComboBoxFont(juce::ComboBox&) override;
  juce::Font getPopupMenuFont() override;
  juce::Font getMenuBarFont(juce::MenuBarComponent&, int itemIndex, const juce::String& itemText) override;
  juce::Font getAlertWindowMessageFont() override;

  void drawButtonBackground(juce::Graphics&, juce::Button&, const juce::Colour& backgroundColour,
                            bool highlighted, bool down) override;
  void drawRotarySlider(juce::Graphics&, int x, int y, int width, int height, float position, float startAngle,
                        float endAngle, juce::Slider&) override;
  void drawLinearSlider(juce::Graphics&, int x, int y, int width, int height, float position, float minPosition,
                        float maxPosition, juce::Slider::SliderStyle, juce::Slider&) override;
  void drawComboBox(juce::Graphics&, int width, int height, bool down, int buttonX, int buttonY, int buttonW,
                    int buttonH, juce::ComboBox&) override;
  // Around a button that the keyboard has reached (Component::setHasFocusOutline).
  std::unique_ptr<juce::FocusOutline> createFocusOutlineForComponent(juce::Component&) override;
  void drawMenuBarBackground(juce::Graphics&, int width, int height, bool mouseOver, juce::MenuBarComponent&) override;
};

}  // namespace maxdaw::ui
