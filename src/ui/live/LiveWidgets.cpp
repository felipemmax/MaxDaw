#include "ui/live/LiveWidgets.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "core/live/ActivityWords.h"
#include "core/live/Language.h"
#include "ui/Theme.h"
#include "ui/live/LiveLook.h"
#include "ui/util/UiText.h"
#include "ui/util/Widgets.h"

namespace maxdaw::ui {

namespace {

juce::String speak(const char* english, const char* portuguese) { return toJuce(live::say(english, portuguese)); }

int widthOf(const juce::String& text, const juce::Font& font) { return juce::GlyphArrangement::getStringWidthInt(font, text); }

constexpr int kChipHeight = 24;
constexpr int kChipGap = 5;
constexpr int kLeastTextWidth = 180;  // of a notice beside its buttons
constexpr int kNoticeButtonsHeight = 32;

}  // namespace

// --- LampButton --------------------------------------------------------------------------

LampButton::LampButton(const juce::String& text, juce::Colour colour, Words words) : juce::Button(text), colour_(colour), words_(std::move(words)) {
  setMouseClickGrabsKeyboardFocus(false);
  setOn(false);
}

void LampButton::setOn(bool on) {
  on_ = on;
  setTooltip(on ? words_.on : words_.off);
  setTitle(getButtonText() + (on ? speak(": on", ": ligado") : speak(": off", ": desligado")));
  repaint();
}

void LampButton::setBusy(bool busy) {
  if (busy_ != busy) repaint();
  busy_ = busy;
}

int LampButton::widthNeeded() const { return widthOf(getButtonText(), theme::font(12.5f, true)) + 38; }

void LampButton::paintButton(juce::Graphics& g, bool highlighted, bool down) {
  const auto bounds = getLocalBounds().toFloat().reduced(0.5f);
  juce::Colour fill = on_ ? colour_.withAlpha(0.20f) : look::raised;
  if (down || highlighted) fill = fill.brighter(down ? 0.2f : 0.08f);
  g.setColour(fill);
  g.fillRoundedRectangle(bounds, bounds.getHeight() / 2);
  g.setColour(on_ ? colour_ : look::raised.brighter(0.2f));
  g.drawRoundedRectangle(bounds, bounds.getHeight() / 2, 1.0f);
  const auto lamp = getLocalBounds().withWidth(28).toFloat().withSizeKeepingCentre(8.0f, 8.0f).translated(2.0f, 0.0f);
  if (on_) {
    g.setColour(colour_.withAlpha(busy_ ? 0.45f : 0.22f));
    g.fillEllipse(lamp.expanded(busy_ ? 4.0f : 2.5f));
  }
  g.setColour(on_ ? colour_ : look::textFaint);
  if (on_)
    g.fillEllipse(lamp);
  else
    g.drawEllipse(lamp, 1.4f);
  g.setColour(on_ ? look::text : look::textDim);
  g.setFont(theme::font(12.5f, true));
  g.drawText(getButtonText(), getLocalBounds().withTrimmedLeft(27).withTrimmedRight(6), juce::Justification::centredLeft, true);
}

// --- ChipRow -----------------------------------------------------------------------------

void ChipRow::show(const juce::String& caption, std::vector<Chip> chips) {
  if (caption == caption_ && chips == chips_) return;
  caption_ = caption;
  chips_ = std::move(chips);
  repaint();
}

int ChipRow::heightOfRows(int rows) { return rows <= 0 ? 0 : rows * (kChipHeight + kChipGap) - kChipGap; }
int ChipRow::rowsIn(int height) { return std::max(1, (height + kChipGap) / (kChipHeight + kChipGap)); }

ChipRow::Boxes ChipRow::layOut(int width, int rows) const {
  std::vector<int> widths;
  for (const Chip& chip : chips_) widths.push_back(widthOf(chip.text, theme::font(12.5f, chip.on)) + 18 + (chip.lamp ? 14 : 0));
  const int indent = caption_.isEmpty() ? 0 : widthOf(caption_, theme::font(12.0f)) + 10;
  for (std::size_t count = chips_.size();; --count) {
    Boxes out;
    int x = indent;
    int y = 0;
    const auto place = [&](int wide) {
      wide = std::min(width, wide);
      if (x > 0 && x + wide > width) {
        x = 0;
        y += kChipHeight + kChipGap;
      }
      const juce::Rectangle<int> box(x, y, wide, kChipHeight);
      x += wide + kChipGap;
      return box;
    };
    for (std::size_t i = 0; i < count; ++i) out.chips.push_back(place(widths[i]));
    if (count < chips_.size()) out.rest = place(widthOf(restText(count), theme::font(12.5f)) + 18 + (restLamp(count) ? 14 : 0));
    if (count == 0 || y + kChipHeight <= heightOfRows(rows)) return out;
  }
}

juce::String ChipRow::restText(std::size_t shown) const { return "+" + juce::String(static_cast<int>(chips_.size() - shown)); }

bool ChipRow::restLamp(std::size_t shown) const {
  return std::any_of(chips_.begin() + static_cast<std::ptrdiff_t>(shown), chips_.end(), [](const Chip& chip) { return chip.lamp; });
}

void ChipRow::showRest(std::size_t shown, juce::Rectangle<int> at) {
  juce::PopupMenu menu;
  for (std::size_t i = shown; i < chips_.size(); ++i) {
    juce::PopupMenu::Item item(chips_[i].text);
    item.setID(static_cast<int>(i) + 1).setTicked(chips_[i].on).setAction([safe = juce::Component::SafePointer<ChipRow>(this), id = chips_[i].id] {
      if (safe != nullptr && safe->onChoose) safe->onChoose(id);
    });
    if (chips_[i].lamp) item.setColour(look::cyan);
    menu.addItem(std::move(item));
  }
  menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this).withTargetScreenArea(localAreaToGlobal(at)));
}

int ChipRow::heightFor(int width) const {
  const Boxes boxes = layOut(width, 1000);
  return boxes.chips.empty() ? 0 : boxes.chips.back().getBottom();
}

void ChipRow::paint(juce::Graphics& g) {
  g.setColour(look::textDim);
  g.setFont(theme::font(12.0f));
  g.drawText(caption_, 0, 0, getWidth(), kChipHeight, juce::Justification::centredLeft, false);
  const Boxes boxes = layOut(getWidth(), rowsIn(getHeight()));
  if (boxes.rest) {
    g.setColour(look::raised);
    g.fillRoundedRectangle(boxes.rest->toFloat(), static_cast<float>(kChipHeight) / 2);
    auto box = *boxes.rest;
    if (restLamp(boxes.chips.size())) {
      box = box.reduced(9, 0);
      g.setColour(look::cyan);
      g.fillEllipse(box.removeFromLeft(14).toFloat().withSizeKeepingCentre(7.0f, 7.0f).translated(-3.0f, 0.0f));
    }
    g.setColour(look::textDim);
    g.setFont(theme::font(12.5f));
    g.drawText(restText(boxes.chips.size()), box, juce::Justification::centred, false);
  }
  for (std::size_t i = 0; i < boxes.chips.size(); ++i) {
    const Chip& chip = chips_[i];
    auto box = boxes.chips[i];
    g.setColour(chip.on ? look::violet.withMultipliedBrightness(0.8f) : look::raised.withAlpha(0.7f));
    g.fillRoundedRectangle(box.toFloat(), static_cast<float>(kChipHeight) / 2);
    box = box.reduced(9, 0);
    if (chip.lamp) {
      g.setColour(look::cyan);
      g.fillEllipse(box.removeFromLeft(14).toFloat().withSizeKeepingCentre(7.0f, 7.0f).translated(-3.0f, 0.0f));
    }
    g.setColour(chip.on ? juce::Colours::white : look::textDim);
    g.setFont(theme::font(12.5f, chip.on));
    g.drawText(chip.text, box, juce::Justification::centredLeft, true);
  }
}

void ChipRow::mouseMove(const juce::MouseEvent& event) {
  const Boxes boxes = layOut(getWidth(), rowsIn(getHeight()));
  const bool over = (boxes.rest && boxes.rest->contains(event.getPosition())) ||
                    std::any_of(boxes.chips.begin(), boxes.chips.end(), [&](const auto& box) { return box.contains(event.getPosition()); });
  setMouseCursor(over ? juce::MouseCursor::PointingHandCursor : juce::MouseCursor::NormalCursor);
}

void ChipRow::mouseDown(const juce::MouseEvent& event) {
  pressed_.reset();
  const Boxes boxes = layOut(getWidth(), rowsIn(getHeight()));
  for (std::size_t i = 0; i < boxes.chips.size(); ++i)
    if (boxes.chips[i].contains(event.getPosition())) pressed_ = {chips_[i].id, boxes.chips[i]};
  if (boxes.rest && boxes.rest->contains(event.getPosition())) pressed_ = {{}, *boxes.rest};
}

// The chips can change under the mouse while it is held down: the one that was pressed is meant.
// The second half of a double click is not about the one that has taken its place.
void ChipRow::mouseUp(const juce::MouseEvent& event) {
  const std::optional<Pressed> pressed = std::exchange(pressed_, std::nullopt);
  if (!pressed || !pressed->box.contains(event.getPosition()) || event.getNumberOfClicks() > 1) return;
  if (pressed->id.empty()) {
    const Boxes boxes = layOut(getWidth(), rowsIn(getHeight()));
    if (boxes.rest) showRest(boxes.chips.size(), *boxes.rest);
  } else if (onChoose && std::any_of(chips_.begin(), chips_.end(), [&](const Chip& chip) { return chip.id == pressed->id; })) {
    onChoose(pressed->id);
  }
}

// --- PlayBar -----------------------------------------------------------------------------

void PlayBar::show(const TakePlayer::State& state) {
  const bool same = state.id == state_.id && state.label == state_.label && state.next == state_.next && state.error == state_.error &&
                    state.length == state_.length && std::abs(state.position - state_.position) < 0.02;
  if (same) return;
  state_ = state;
  setMouseCursor(state_.length > 0 ? juce::MouseCursor::PointingHandCursor : juce::MouseCursor::NormalCursor);
  repaint();
}

void PlayBar::paint(juce::Graphics& g) {
  const auto area = getLocalBounds();
  g.setColour(look::night);
  g.fillRoundedRectangle(area.toFloat(), 7.0f);
  const bool plays = !state_.id.empty();
  if (plays && state_.length > 0) {
    g.setColour(look::violet.withAlpha(0.32f));
    g.fillRoundedRectangle(area.toFloat().withWidth(area.toFloat().getWidth() * static_cast<float>(std::clamp(state_.position / state_.length, 0.0, 1.0))), 7.0f);
  }
  auto text = area.reduced(10, 0);
  g.setFont(theme::font(12.5f));
  if (plays) {
    g.setColour(look::textDim);
    if (state_.length > 0) {
      const juce::String time = toJuce(live::clockText(state_.position) + " / " + live::clockText(state_.length));
      g.drawText(time, text.removeFromRight(widthOf(time, theme::font(12.5f)) + 6), juce::Justification::centredRight, false);
    }
    g.setColour(look::text);
    g.drawText(state_.label + (state_.next.isEmpty() ? juce::String() : speak("   then: ", "   depois: ") + state_.next), text, juce::Justification::centredLeft, true);
  } else {
    g.setColour(state_.error.isEmpty() ? look::textDim : look::record.brighter(0.3f));
    g.drawText(state_.error.isEmpty() ? speak("Nothing is playing", "Nada tocando") : state_.error, text, juce::Justification::centredLeft, true);
  }
}

void PlayBar::mouseDown(const juce::MouseEvent& event) {
  if (state_.length > 0 && !state_.id.empty() && onSeek && getWidth() > 0) onSeek(state_.length * std::clamp(event.x / static_cast<double>(getWidth()), 0.0, 1.0));
}

// --- NoticeBar ---------------------------------------------------------------------------

NoticeBar::NoticeBar() {
  for (int i = 0; i < 2; ++i) {
    addChildComponent(buttons_[i]);
    buttons_[i].setMouseClickGrabsKeyboardFocus(false);
    buttons_[i].setHasFocusOutline(true);
    buttons_[i].onClick = [this, i] { press(i); };
  }
}

void NoticeBar::press(int button) {
  if (button >= static_cast<int>(actions_.size())) return;
  const auto run = actions_[static_cast<std::size_t>(button)].run;  // it may replace them
  if (run) run();
}

bool NoticeBar::show(const std::string& key, const juce::String& text, std::vector<Action> actions, double fraction) {
  const bool same = key == key_ && text == text_;
  if (same && fraction == fraction_) return false;
  key_ = key;
  text_ = text;
  fraction_ = fraction;
  actions_ = std::move(actions);
  for (std::size_t i = 0; i < 2; ++i) {
    buttons_[i].setVisible(i < actions_.size());
    if (i < actions_.size()) buttons_[i].setButtonText(actions_[i].text);
  }
  resized();
  repaint();
  return !same;
}

void NoticeBar::hide() {
  key_.clear();
  text_.clear();
  actions_.clear();
  for (auto& button : buttons_) button.setVisible(false);
}

int NoticeBar::buttonsWidth() const {
  int width = 0;
  for (const Action& action : actions_) width += widthOf(action.text, theme::font(13.0f)) + 30;
  return width;
}

bool NoticeBar::isStacked(int width) const { return !actions_.empty() && width - buttonsWidth() - 24 < kLeastTextWidth; }

int NoticeBar::heightFor(int width) const {
  if (text_.isEmpty()) return 0;
  if (isStacked(width)) return wrappedHeight(text_, theme::font(13.0f), width - 24) + 16 + kNoticeButtonsHeight;
  return std::max(38, wrappedHeight(text_, theme::font(13.0f), width - buttonsWidth() - 24) + 16);
}

void NoticeBar::resized() {
  auto area = getLocalBounds().reduced(6);
  if (isStacked(getWidth())) area = area.removeFromBottom(kNoticeButtonsHeight);
  for (std::size_t i = actions_.size(); i-- > 0;)
    buttons_[i].setBounds(area.removeFromRight(widthOf(actions_[i].text, theme::font(13.0f)) + 24).withSizeKeepingCentre(widthOf(actions_[i].text, theme::font(13.0f)) + 20, 26));
}

void NoticeBar::paint(juce::Graphics& g) {
  look::drawCard(g, getLocalBounds(), look::waits.withAlpha(0.55f));
  if (fraction_ >= 0) {
    const auto bar = getLocalBounds().removeFromBottom(3).toFloat();
    g.setColour(look::violet);
    g.fillRect(bar.withWidth(bar.getWidth() * static_cast<float>(std::clamp(fraction_, 0.0, 1.0))));
  }
  auto area = getLocalBounds().reduced(12, 8);
  if (isStacked(getWidth()))
    area.removeFromBottom(kNoticeButtonsHeight);
  else
    area.removeFromRight(buttonsWidth());
  const int height = wrappedHeight(text_, theme::font(13.0f), area.getWidth());
  wrappedText(text_, theme::font(13.0f), look::text).draw(g, area.withSizeKeepingCentre(area.getWidth(), std::max(height, 16)).toFloat());
}

}  // namespace maxdaw::ui
