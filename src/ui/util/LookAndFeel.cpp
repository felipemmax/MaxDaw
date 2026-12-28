#include "ui/util/LookAndFeel.h"

#include "ui/Theme.h"

namespace maxdaw::ui {

MaxDawLookAndFeel::MaxDawLookAndFeel() {
  using namespace juce;
  setColour(ResizableWindow::backgroundColourId, theme::background);
  setColour(DocumentWindow::textColourId, theme::text);

  setColour(TextButton::buttonColourId, theme::panelRaised);
  setColour(TextButton::buttonOnColourId, theme::accent);
  setColour(TextButton::textColourOffId, theme::text);
  setColour(TextButton::textColourOnId, Colours::white);

  setColour(Label::textColourId, theme::text);
  setColour(Label::backgroundWhenEditingColourId, theme::background);
  setColour(Label::textWhenEditingColourId, theme::text);
  setColour(Label::outlineWhenEditingColourId, theme::accent);

  setColour(TextEditor::backgroundColourId, theme::background);
  setColour(TextEditor::textColourId, theme::text);
  setColour(TextEditor::highlightColourId, theme::accent.withAlpha(0.45f));
  setColour(TextEditor::highlightedTextColourId, Colours::white);
  setColour(TextEditor::outlineColourId, theme::gridBar);
  setColour(TextEditor::focusedOutlineColourId, theme::accent);
  setColour(CaretComponent::caretColourId, theme::text);

  setColour(ComboBox::backgroundColourId, theme::panelRaised);
  setColour(ComboBox::textColourId, theme::text);
  setColour(ComboBox::outlineColourId, theme::gridBeat);
  setColour(ComboBox::arrowColourId, theme::textDim);
  setColour(ComboBox::buttonColourId, theme::panelRaised);

  setColour(PopupMenu::backgroundColourId, theme::panel);
  setColour(PopupMenu::textColourId, theme::text);
  setColour(PopupMenu::headerTextColourId, theme::textDim);
  setColour(PopupMenu::highlightedBackgroundColourId, theme::accent);
  setColour(PopupMenu::highlightedTextColourId, Colours::white);

  setColour(Slider::backgroundColourId, theme::background);
  setColour(Slider::trackColourId, theme::accent);
  setColour(Slider::thumbColourId, theme::text);
  setColour(Slider::rotarySliderFillColourId, theme::accent);
  setColour(Slider::rotarySliderOutlineColourId, theme::background);
  setColour(Slider::textBoxTextColourId, theme::text);
  setColour(Slider::textBoxBackgroundColourId, theme::background);
  setColour(Slider::textBoxOutlineColourId, theme::gridBeat);

  setColour(ScrollBar::thumbColourId, theme::gridBar);
  setColour(ScrollBar::trackColourId, theme::background);
  setColour(ScrollBar::backgroundColourId, theme::background);

  setColour(ListBox::backgroundColourId, theme::lane);
  setColour(ListBox::textColourId, theme::text);
  setColour(ListBox::outlineColourId, theme::gridBeat);

  setColour(ToggleButton::textColourId, theme::text);
  setColour(ToggleButton::tickColourId, theme::accent);
  setColour(ToggleButton::tickDisabledColourId, theme::textDim);

  setColour(AlertWindow::backgroundColourId, theme::panel);
  setColour(AlertWindow::textColourId, theme::text);
  setColour(AlertWindow::outlineColourId, theme::gridBar);

  setColour(TooltipWindow::backgroundColourId, theme::panelRaised);
  setColour(TooltipWindow::textColourId, theme::text);
  setColour(TooltipWindow::outlineColourId, theme::gridBar);

  setColour(ProgressBar::backgroundColourId, theme::background);
  setColour(ProgressBar::foregroundColourId, theme::accent);

  setColour(GroupComponent::textColourId, theme::textDim);
  setColour(GroupComponent::outlineColourId, theme::gridBeat);

  setColour(BubbleComponent::backgroundColourId, theme::panel);
  setColour(BubbleComponent::outlineColourId, theme::gridBar);
}

juce::Font MaxDawLookAndFeel::getTextButtonFont(juce::TextButton&, int buttonHeight) {
  return theme::font(juce::jlimit(10.0f, 13.0f, static_cast<float>(buttonHeight) * 0.6f));
}

juce::Font MaxDawLookAndFeel::getLabelFont(juce::Label& label) { return label.getFont(); }

juce::Font MaxDawLookAndFeel::getComboBoxFont(juce::ComboBox& box) {
  return theme::font(juce::jlimit(10.0f, 13.0f, static_cast<float>(box.getHeight()) * 0.6f));
}

juce::Font MaxDawLookAndFeel::getPopupMenuFont() { return theme::font(14.0f); }

juce::Font MaxDawLookAndFeel::getMenuBarFont(juce::MenuBarComponent&, int, const juce::String&) {
  return theme::font(14.0f);
}

juce::Font MaxDawLookAndFeel::getAlertWindowMessageFont() { return theme::font(14.0f); }

void MaxDawLookAndFeel::drawButtonBackground(juce::Graphics& g, juce::Button& button, const juce::Colour& backgroundColour,
                                             bool highlighted, bool down) {
  const auto bounds = button.getLocalBounds().toFloat().reduced(0.5f);
  juce::Colour fill = backgroundColour;
  if (!button.isEnabled()) fill = fill.withMultipliedAlpha(0.5f);
  if (down)
    fill = fill.brighter(0.25f);
  else if (highlighted)
    fill = fill.brighter(0.1f);
  g.setColour(fill);
  g.fillRoundedRectangle(bounds, 3.0f);
  g.setColour(theme::background.withAlpha(0.7f));
  g.drawRoundedRectangle(bounds, 3.0f, 1.0f);
}

std::unique_ptr<juce::FocusOutline> MaxDawLookAndFeel::createFocusOutlineForComponent(juce::Component&) {
  struct Line final : juce::FocusOutline::OutlineWindowProperties {
    juce::Rectangle<int> getOutlineBounds(juce::Component& component) override { return component.getScreenBounds(); }
    void drawOutline(juce::Graphics& g, int width, int height) override {
      g.setColour(theme::text);
      g.drawRoundedRectangle(juce::Rectangle<int>(width, height).toFloat().reduced(1.0f), 3.0f, 1.5f);
    }
  };
  return std::make_unique<juce::FocusOutline>(std::make_unique<Line>());
}

void MaxDawLookAndFeel::drawRotarySlider(juce::Graphics& g, int x, int y, int width, int height, float position,
                                         float startAngle, float endAngle, juce::Slider& slider) {
  const auto area = juce::Rectangle<int>(x, y, width, height).toFloat().reduced(2.0f);
  const float radius = std::min(area.getWidth(), area.getHeight()) * 0.5f;
  const auto centre = area.getCentre();
  const float angle = startAngle + position * (endAngle - startAngle);
  const float thickness = juce::jmax(2.0f, radius * 0.22f);

  juce::Path track;
  track.addCentredArc(centre.x, centre.y, radius - thickness * 0.5f, radius - thickness * 0.5f, 0.0f, startAngle, endAngle,
                      true);
  g.setColour(slider.findColour(juce::Slider::rotarySliderOutlineColourId));
  g.strokePath(track, juce::PathStrokeType(thickness, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

  // A bipolar control (pan) fills from the centre, anything else from the start.
  const bool bipolar = slider.getMinimum() < 0.0 && slider.getMaximum() > 0.0;
  const float from = bipolar ? (startAngle + endAngle) * 0.5f : startAngle;
  if (std::abs(angle - from) > 0.01f) {
    juce::Path value;
    value.addCentredArc(centre.x, centre.y, radius - thickness * 0.5f, radius - thickness * 0.5f, 0.0f,
                        std::min(from, angle), std::max(from, angle), true);
    g.setColour(slider.findColour(juce::Slider::rotarySliderFillColourId).withMultipliedAlpha(slider.isEnabled() ? 1.0f : 0.4f));
    g.strokePath(value, juce::PathStrokeType(thickness, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
  }

  const juce::Point<float> tip(centre.x + (radius - 1.0f) * std::sin(angle), centre.y - (radius - 1.0f) * std::cos(angle));
  g.setColour(slider.findColour(juce::Slider::thumbColourId));
  g.drawLine(juce::Line<float>(centre, tip).withShortenedStart(radius * 0.35f), 1.6f);
}

void MaxDawLookAndFeel::drawLinearSlider(juce::Graphics& g, int x, int y, int width, int height, float position,
                                         float minPosition, float maxPosition, juce::Slider::SliderStyle style,
                                         juce::Slider& slider) {
  if (style != juce::Slider::LinearHorizontal && style != juce::Slider::LinearVertical) {
    juce::LookAndFeel_V4::drawLinearSlider(g, x, y, width, height, position, minPosition, maxPosition, style, slider);
    return;
  }
  const bool horizontal = style == juce::Slider::LinearHorizontal;
  const auto area = juce::Rectangle<int>(x, y, width, height).toFloat();
  const float alpha = slider.isEnabled() ? 1.0f : 0.4f;
  if (horizontal) {
    const auto groove = juce::Rectangle<float>(area.getX(), area.getCentreY() - 2.0f, area.getWidth(), 4.0f);
    g.setColour(slider.findColour(juce::Slider::backgroundColourId));
    g.fillRoundedRectangle(groove, 2.0f);
    g.setColour(slider.findColour(juce::Slider::trackColourId).withMultipliedAlpha(alpha));
    g.fillRoundedRectangle(groove.withRight(position), 2.0f);
    g.setColour(slider.findColour(juce::Slider::thumbColourId).withMultipliedAlpha(alpha));
    g.fillRoundedRectangle(juce::Rectangle<float>(position - 3.0f, area.getCentreY() - 7.0f, 6.0f, 14.0f), 2.0f);
  } else {
    const auto groove = juce::Rectangle<float>(area.getCentreX() - 2.0f, area.getY(), 4.0f, area.getHeight());
    g.setColour(slider.findColour(juce::Slider::backgroundColourId));
    g.fillRoundedRectangle(groove, 2.0f);
    g.setColour(slider.findColour(juce::Slider::trackColourId).withMultipliedAlpha(alpha * 0.6f));
    g.fillRoundedRectangle(groove.withTop(position), 2.0f);
    const auto cap = juce::Rectangle<float>(area.getCentreX() - 11.0f, position - 6.0f, 22.0f, 12.0f);
    g.setColour(theme::panelRaised.brighter(0.5f).withMultipliedAlpha(alpha));
    g.fillRoundedRectangle(cap, 2.5f);
    g.setColour(theme::background);
    g.drawRoundedRectangle(cap, 2.5f, 1.0f);
    g.setColour(slider.findColour(juce::Slider::thumbColourId));
    g.fillRect(cap.getX() + 3.0f, cap.getCentreY() - 0.5f, cap.getWidth() - 6.0f, 1.0f);
  }
}

void MaxDawLookAndFeel::drawComboBox(juce::Graphics& g, int width, int height, bool, int, int, int, int,
                                     juce::ComboBox& box) {
  const auto bounds = juce::Rectangle<int>(0, 0, width, height).toFloat().reduced(0.5f);
  g.setColour(box.findColour(juce::ComboBox::backgroundColourId));
  g.fillRoundedRectangle(bounds, 3.0f);
  g.setColour(box.findColour(juce::ComboBox::outlineColourId));
  g.drawRoundedRectangle(bounds, 3.0f, 1.0f);
  juce::Path arrow;
  const float cx = static_cast<float>(width) - 9.0f;
  const float cy = static_cast<float>(height) * 0.5f;
  arrow.addTriangle(cx - 3.5f, cy - 2.0f, cx + 3.5f, cy - 2.0f, cx, cy + 2.5f);
  g.setColour(box.findColour(juce::ComboBox::arrowColourId).withAlpha(box.isEnabled() ? 0.9f : 0.3f));
  g.fillPath(arrow);
}

void MaxDawLookAndFeel::drawMenuBarBackground(juce::Graphics& g, int width, int height, bool, juce::MenuBarComponent&) {
  g.setColour(theme::panel);
  g.fillRect(0, 0, width, height);
  g.setColour(theme::background);
  g.fillRect(0, height - 1, width, 1);
}

}  // namespace maxdaw::ui
