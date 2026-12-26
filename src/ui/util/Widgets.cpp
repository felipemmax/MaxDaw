#include "ui/util/Widgets.h"

#include <cmath>
#include <utility>

#include "ui/Theme.h"
#include "ui/util/UiText.h"

namespace maxdaw::ui {

ToggleChip::ToggleChip(const juce::String& text, juce::Colour activeColour) : juce::Button(text), activeColour_(activeColour) {
  setWantsKeyboardFocus(false);
  setMouseClickGrabsKeyboardFocus(false);
}

void ToggleChip::setActive(bool active) {
  if (active == active_) return;
  active_ = active;
  repaint();
}

void ToggleChip::paintButton(juce::Graphics& g, bool highlighted, bool down) {
  const auto bounds = getLocalBounds().toFloat().reduced(0.5f);
  juce::Colour fill = active_ ? activeColour_ : theme::panelRaised;
  if (down)
    fill = fill.brighter(0.2f);
  else if (highlighted)
    fill = fill.brighter(0.08f);
  g.setColour(fill.withMultipliedAlpha(isEnabled() ? 1.0f : 0.4f));
  g.fillRoundedRectangle(bounds, 3.0f);
  g.setColour(theme::background.withAlpha(0.7f));
  g.drawRoundedRectangle(bounds, 3.0f, 1.0f);
  // Dark text on the bright solo yellow, light text otherwise.
  const bool darkText = active_ && activeColour_.getPerceivedBrightness() > 0.6f;
  g.setColour(active_ ? (darkText ? juce::Colour(0xff1b1d21) : juce::Colours::white) : theme::textDim);
  g.setFont(theme::font(juce::jlimit(9.0f, 12.0f, static_cast<float>(getHeight()) * 0.62f), true));
  g.drawText(getButtonText(), getLocalBounds(), juce::Justification::centred, false);
}

FlatButton::FlatButton(const juce::String& text) : juce::TextButton(text) {
  setWantsKeyboardFocus(false);
  setMouseClickGrabsKeyboardFocus(false);
}

LevelMeter::LevelMeter(bool peakHold) : peakHold_(peakHold) { setOpaque(false); }

float LevelMeter::proportion(float db) {
  return juce::jlimit(0.0f, 1.0f, (db - kFloorDb) / (kCeilingDb - kFloorDb));
}

void LevelMeter::feed(float leftDb, float rightDb) {
  const float incoming[2] = {leftDb, rightDb};
  bool changed = false;
  for (int channel = 0; channel < 2; ++channel) {
    // About 36 dB per second of fall-back at 30 Hz.
    const float fallen = shown_[channel] - 1.2f;
    const float next = std::max(incoming[channel], std::max(fallen, -150.0f));
    if (std::abs(next - shown_[channel]) > 0.05f && (next > kFloorDb || shown_[channel] > kFloorDb)) changed = true;
    shown_[channel] = next;
    if (incoming[channel] >= held_[channel]) {
      if (incoming[channel] > held_[channel] + 0.05f && incoming[channel] > kFloorDb) changed = true;
      held_[channel] = incoming[channel];
      holdTicks_[channel] = 45;
    } else if (holdTicks_[channel] > 0) {
      --holdTicks_[channel];
    } else if (held_[channel] > -150.0f) {
      held_[channel] = std::max(-150.0f, held_[channel] - 1.5f);
      if (held_[channel] > kFloorDb - 2.0f) changed = true;
    }
    if (incoming[channel] > 0.0f && !clipped_) {
      clipped_ = true;
      changed = true;
    }
  }
  if (changed) repaint();
}

void LevelMeter::mouseDown(const juce::MouseEvent&) {
  clipped_ = false;
  repaint();
}

void LevelMeter::paint(juce::Graphics& g) {
  auto area = getLocalBounds();
  const bool vertical = getHeight() >= getWidth();
  g.setColour(theme::background);
  g.fillRect(area);
  if (peakHold_ && vertical) {
    g.setColour(clipped_ ? theme::meterHigh : theme::panelRaised);
    g.fillRect(area.removeFromTop(4));
    area.removeFromTop(1);
  }
  const float yellowAt = proportion(-12.0f);
  const float redAt = proportion(0.0f);
  for (int channel = 0; channel < 2; ++channel) {
    juce::Rectangle<int> bar;
    if (vertical) {
      const int width = (area.getWidth() - 1) / 2;
      bar = juce::Rectangle<int>(area.getX() + channel * (width + 1), area.getY(), width, area.getHeight());
    } else {
      const int height = (area.getHeight() - 1) / 2;
      bar = juce::Rectangle<int>(area.getX(), area.getY() + channel * (height + 1), area.getWidth(), height);
    }
    const float level = proportion(shown_[channel]);
    const auto segment = [&](float from, float to, juce::Colour colour) {
      to = std::min(to, level);
      if (to <= from) return;
      g.setColour(colour);
      if (vertical) {
        const int y1 = bar.getBottom() - juce::roundToInt(to * static_cast<float>(bar.getHeight()));
        const int y0 = bar.getBottom() - juce::roundToInt(from * static_cast<float>(bar.getHeight()));
        g.fillRect(bar.getX(), y1, bar.getWidth(), y0 - y1);
      } else {
        const int x0 = bar.getX() + juce::roundToInt(from * static_cast<float>(bar.getWidth()));
        const int x1 = bar.getX() + juce::roundToInt(to * static_cast<float>(bar.getWidth()));
        g.fillRect(x0, bar.getY(), x1 - x0, bar.getHeight());
      }
    };
    segment(0.0f, yellowAt, theme::meterLow);
    segment(yellowAt, redAt, theme::meterMid);
    segment(redAt, 1.0f, theme::meterHigh);

    if (peakHold_ && held_[channel] > kFloorDb) {
      const float mark = proportion(held_[channel]);
      g.setColour(held_[channel] > 0.0f ? theme::meterHigh : theme::text);
      if (vertical)
        g.fillRect(bar.getX(), bar.getBottom() - juce::roundToInt(mark * static_cast<float>(bar.getHeight())), bar.getWidth(), 1);
      else
        g.fillRect(bar.getX() + juce::roundToInt(mark * static_cast<float>(bar.getWidth())), bar.getY(), 1, bar.getHeight());
    }
  }
}

juce::AttributedString wrappedText(const juce::String& text, const juce::Font& font, juce::Colour colour) {
  juce::AttributedString out;
  out.setWordWrap(juce::AttributedString::byWord);
  out.setLineSpacing(2.0f);
  out.append(text, font, colour);
  return out;
}

int wrappedHeight(const juce::String& text, const juce::Font& font, int width) {
  if (text.isEmpty() || width <= 0) return 0;
  juce::TextLayout layout;
  layout.createLayout(wrappedText(text, font, theme::text), static_cast<float>(width));
  return static_cast<int>(std::ceil(layout.getHeight()));
}

namespace {
constexpr int kParagraphGap = 5;
}

TextBlock::TextBlock() { setInterceptsMouseClicks(false, false); }

bool TextBlock::set(std::vector<Paragraph> paragraphs) {
  if (paragraphs == paragraphs_) return false;
  paragraphs_ = std::move(paragraphs);
  setTitle(text());  // screen readers
  repaint();
  return true;
}

juce::String TextBlock::text() const {
  juce::StringArray lines;
  for (const auto& paragraph : paragraphs_) lines.add(paragraph.text);
  return lines.joinIntoString("\n");
}

int TextBlock::heightFor(int width) const {
  int height = 0;
  for (const auto& paragraph : paragraphs_)
    height += (height > 0 ? kParagraphGap : 0) + wrappedHeight(paragraph.text, theme::font(13.0f), width);
  return height;
}

void TextBlock::paint(juce::Graphics& g) {
  auto area = getLocalBounds();
  for (const auto& paragraph : paragraphs_) {
    const int height = wrappedHeight(paragraph.text, theme::font(13.0f), area.getWidth());
    wrappedText(paragraph.text, theme::font(13.0f), paragraph.colour).draw(g, area.removeFromTop(height).toFloat());
    area.removeFromTop(kParagraphGap);
  }
}

double faderToDb(double sliderValue) { return sliderValue <= kFaderMinDb + 0.05 ? kSilenceDb : sliderValue; }

double dbToFader(double db) { return juce::jlimit(kFaderMinDb, kFaderMaxDb, db); }

void configureVolumeSlider(juce::Slider& slider, juce::Slider::SliderStyle style) {
  slider.setSliderStyle(style);
  slider.setTextBoxStyle(juce::Slider::NoTextBox, true, 0, 0);
  slider.setRange(kFaderMinDb, kFaderMaxDb, 0.1);
  slider.setSkewFactorFromMidPoint(-12.0);
  slider.setDoubleClickReturnValue(true, 0.0);
  slider.setWantsKeyboardFocus(false);
  slider.setMouseClickGrabsKeyboardFocus(false);
  slider.setScrollWheelEnabled(false);
}

void configurePanSlider(juce::Slider& slider) {
  slider.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
  slider.setTextBoxStyle(juce::Slider::NoTextBox, true, 0, 0);
  slider.setRange(-1.0, 1.0, 0.01);
  slider.setDoubleClickReturnValue(true, 0.0);
  slider.setWantsKeyboardFocus(false);
  slider.setMouseClickGrabsKeyboardFocus(false);
  slider.setScrollWheelEnabled(false);
}

}  // namespace maxdaw::ui
