#include "ui/live/LiveWidgets.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "core/live/ActivityWords.h"
#include "core/live/Language.h"
#include "ui/Theme.h"
#include "ui/live/LiveFeed.h"
#include "ui/util/UiText.h"
#include "ui/util/Widgets.h"

namespace maxdaw::ui {

namespace {

juce::String speak(const char* english, const char* portuguese) { return toJuce(live::say(english, portuguese)); }

juce::String capitalised(const juce::String& text) { return text.substring(0, 1).toUpperCase() + text.substring(1); }

int widthOf(const juce::String& text, const juce::Font& font) { return juce::GlyphArrangement::getStringWidthInt(font, text); }

juce::String percent(double fraction) { return fraction < 0 ? juce::String() : juce::String(juce::roundToInt(fraction * 100)) + "%"; }

constexpr int kOtherHeight = 17;
constexpr int kChipHeight = 24;
constexpr int kChipGap = 5;
constexpr int kLeastTextWidth = 180;  // of a notice beside its buttons
constexpr int kNoticeButtonsHeight = 32;
constexpr std::int64_t kBusyOutsideMs = 5 * 60 * 1000;

}  // namespace

// --- SoundButton -------------------------------------------------------------------------

SoundButton::SoundButton() : juce::Button(speak("Recordings", "Gravações")) {
  setMouseClickGrabsKeyboardFocus(false);
}

void SoundButton::setOn(bool on) {
  on_ = on;
  setTooltip(on ? speak("Every recording of the agent plays here as soon as it is made. Click to mute them (Ctrl+M).",
                        "Cada gravação do agente toca aqui assim que fica pronta. Clique para silenciar (Ctrl+M).")
                : speak("The recordings are muted. Click to hear each one as soon as it is made (Ctrl+M).",
                        "As gravações estão mudas. Clique para ouvir cada uma assim que ficar pronta (Ctrl+M)."));
  setTitle(getButtonText() + (on ? speak(": on", ": ligadas") : speak(": muted", ": mudas")));
  repaint();
}

void SoundButton::paintButton(juce::Graphics& g, bool highlighted, bool down) {
  const auto bounds = getLocalBounds().toFloat().reduced(0.5f);
  juce::Colour fill = on_ ? theme::meterLow.withMultipliedBrightness(0.75f) : theme::panelRaised;
  if (down || highlighted) fill = fill.brighter(down ? 0.2f : 0.08f);
  g.setColour(fill);
  g.fillRoundedRectangle(bounds, 4.0f);
  const juce::Colour ink = on_ ? juce::Colours::white : theme::textDim;
  g.setColour(ink);
  auto icon = getLocalBounds().withWidth(30).toFloat().withSizeKeepingCentre(16.0f, 14.0f).translated(3.0f, 0.0f);
  juce::Path speaker;
  speaker.startNewSubPath(icon.getX(), icon.getCentreY() - 2.5f);
  speaker.lineTo(icon.getX() + 3.5f, icon.getCentreY() - 2.5f);
  speaker.lineTo(icon.getX() + 8.0f, icon.getY() + 0.5f);
  speaker.lineTo(icon.getX() + 8.0f, icon.getBottom() - 0.5f);
  speaker.lineTo(icon.getX() + 3.5f, icon.getCentreY() + 2.5f);
  speaker.lineTo(icon.getX(), icon.getCentreY() + 2.5f);
  speaker.closeSubPath();
  g.fillPath(speaker);
  juce::Path sound;
  if (on_) {
    for (const float radius : {3.5f, 6.5f})
      sound.addCentredArc(icon.getX() + 8.0f, icon.getCentreY(), radius, radius, 0.0f, 0.7f, juce::MathConstants<float>::pi - 0.7f, true);
  } else {
    sound.startNewSubPath(icon.getX() + 10.5f, icon.getCentreY() - 3.0f);
    sound.lineTo(icon.getX() + 16.0f, icon.getCentreY() + 3.0f);
    sound.startNewSubPath(icon.getX() + 16.0f, icon.getCentreY() - 3.0f);
    sound.lineTo(icon.getX() + 10.5f, icon.getCentreY() + 3.0f);
  }
  g.strokePath(sound, juce::PathStrokeType(1.6f));
  g.setFont(theme::font(13.0f, on_));
  g.drawText(getButtonText(), getLocalBounds().withTrimmedLeft(32).withTrimmedRight(6), juce::Justification::centredLeft, true);
}

// --- NowPanel ----------------------------------------------------------------------------

void NowPanel::show(const live::Song* song, const LiveModel::Snapshot& snapshot) {
  headline_.clear();
  detail_.clear();
  said_.clear();
  others_.clear();
  fraction_ = -1;
  working_ = recording_ = false;
  if (song == nullptr) {
    headline_ = speak("No agent is at work", "Nenhum agente trabalhando");
    detail_ = speak("Ask one for music: what it does shows here.", "Peça uma música a um agente: o que ele fizer aparece aqui.");
    repaint();
    return;
  }
  const auto line = [&](const live::Doing& doing) { return capitalised(toJuce(doing.what.empty() ? doing.text : doing.text + " " + doing.what)); };
  if (!song->doing.empty()) {
    const live::Doing& doing = song->doing.front();
    working_ = true;
    recording_ = doing.recording;
    headline_ = line(doing);
    fraction_ = doing.fraction;
    juce::StringArray about;
    if (doing.recording)
      if (const auto found = snapshot.projects.find(doing.pid); found != snapshot.projects.end() && doing.endBeat > doing.startBeat)
        about.add(toJuce(live::barsText(*found->second, doing.startBeat, doing.endBeat)));
    if (doing.fraction >= 0) about.add(percent(doing.fraction));
    if (!doing.by.empty()) about.add(toJuce(doing.by));
    detail_ = about.joinIntoString(juce::String::fromUTF8("  \xc2\xb7  "));
    for (std::size_t i = 1; i < song->doing.size() && i < 4; ++i)
      others_.add(line(song->doing[i]) + (song->doing[i].fraction < 0 ? juce::String() : "  " + percent(song->doing[i].fraction)));
  } else if (std::any_of(song->messages.begin(), song->messages.end(), [](const live::Message& message) { return message.holds() && message.read != 0; })) {
    headline_ = speak("The agent waits for you", "O agente espera você");
    detail_ = speak("Last change: ", "Última mudança: ") + clockText(song->lastWork);
  } else if (song->running()) {
    working_ = true;
    headline_ = speak("The agent is thinking", "O agente está pensando");
    detail_ = speak("Last change: ", "Última mudança: ") + clockText(song->lastWork);
  } else if (live::nowMs() - song->lastWork < kBusyOutsideMs) {
    working_ = true;
    headline_ = speak("Between two recordings", "Entre uma gravação e outra");
    detail_ = speak("The agent works outside MaxDaw. Last seen: ", "O agente está trabalhando fora do MaxDaw. Visto por último: ") + clockText(song->lastWork);
  } else {
    headline_ = speak("Nothing is running", "Nada em andamento");
    detail_ = speak("Last seen: ", "Visto por último: ") + clockText(song->lastWork);
  }
  if (song->step > 0) {
    said_ = speak("Step ", "Etapa ") + juce::String(song->step);
    if (song->of > 0) said_ += speak(" of ", " de ") + juce::String(song->of);
  }
  if (!song->saidText.empty()) said_ += (said_.isEmpty() ? juce::String() : juce::String(": ")) + toJuce(song->saidText);
  repaint();
}

int NowPanel::leastHeight() const { return 66 + (said_.isEmpty() ? 0 : 20); }
int NowPanel::heightNeeded() const { return leastHeight() + kOtherHeight * others_.size(); }

void NowPanel::paint(juce::Graphics& g) {
  g.setColour(theme::panel);
  g.fillRoundedRectangle(getLocalBounds().toFloat(), 6.0f);
  auto area = getLocalBounds().reduced(14, 9);
  const juce::Colour lamp = recording_ ? theme::record : working_ ? theme::solo : theme::gridBar;
  auto line = area.removeFromTop(24);
  g.setColour(lamp);
  g.fillEllipse(line.removeFromLeft(18).toFloat().withSizeKeepingCentre(10.0f, 10.0f).translated(-4.0f, 0.0f));
  g.setColour(theme::text);
  g.setFont(theme::font(18.0f, true));
  g.drawText(headline_, line, juce::Justification::centredLeft, true);
  line = area.removeFromTop(18).withTrimmedLeft(18);
  g.setColour(theme::textDim);
  g.setFont(theme::font(12.5f));
  g.drawText(detail_, line, juce::Justification::centredLeft, true);
  if (!said_.isEmpty()) {
    line = area.removeFromTop(20).withTrimmedLeft(18);
    g.setColour(theme::commentAgent);
    g.setFont(theme::font(13.0f));
    g.drawText(said_, line, juce::Justification::centredLeft, true);
  }
  g.setColour(theme::textDim);
  g.setFont(theme::font(12.0f));
  const int room = std::max(0, getHeight() - leastHeight()) / kOtherHeight;
  if (room == 0 && !others_.isEmpty()) {
    // Beside what is said in small.
    g.drawText("+" + juce::String(others_.size()), getLocalBounds().reduced(14, 9).removeFromTop(24), juce::Justification::centredRight, false);
  } else {
    for (int i = 0; i < std::min(room, others_.size()); ++i) {
      const int rest = others_.size() - i;
      const bool isLast = i == room - 1 && rest > 1;
      g.drawText("+ " + (isLast ? juce::String(rest) + speak(" more at the same time", " ao mesmo tempo") : others_[i]), area.removeFromTop(kOtherHeight).withTrimmedLeft(18), juce::Justification::centredLeft, true);
    }
  }
  if (fraction_ >= 0) {
    const auto bar = getLocalBounds().removeFromBottom(4).toFloat();
    g.setColour(theme::panelRaised);
    g.fillRect(bar);
    g.setColour(lamp);
    g.fillRect(bar.withWidth(bar.getWidth() * static_cast<float>(std::clamp(fraction_, 0.0, 1.0))));
  }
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
  for (const Chip& chip : chips_) widths.push_back(widthOf(chip.text, theme::font(12.5f, chip.on)) + 18 + (playable_ || chip.lamp ? 14 : 0));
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
    if (chips_[i].lamp) item.setColour(theme::solo);
    menu.addItem(std::move(item));
  }
  menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this).withTargetScreenArea(localAreaToGlobal(at)));
}

int ChipRow::heightFor(int width) const {
  const Boxes boxes = layOut(width, 1000);
  return boxes.chips.empty() ? 0 : boxes.chips.back().getBottom();
}

void ChipRow::paint(juce::Graphics& g) {
  g.setColour(theme::textDim);
  g.setFont(theme::font(12.0f));
  g.drawText(caption_, 0, 0, getWidth(), kChipHeight, juce::Justification::centredLeft, false);
  const Boxes boxes = layOut(getWidth(), rowsIn(getHeight()));
  if (boxes.rest) {
    g.setColour(theme::panelRaised);
    g.fillRoundedRectangle(boxes.rest->toFloat(), 4.0f);
    auto box = *boxes.rest;
    if (restLamp(boxes.chips.size())) {
      box = box.reduced(9, 0);
      g.setColour(theme::solo);
      g.fillEllipse(box.removeFromLeft(14).toFloat().withSizeKeepingCentre(7.0f, 7.0f).translated(-3.0f, 0.0f));
    }
    g.setColour(theme::textDim);
    g.setFont(theme::font(12.5f));
    g.drawText(restText(boxes.chips.size()), box, juce::Justification::centred, false);
  }
  for (std::size_t i = 0; i < boxes.chips.size(); ++i) {
    const Chip& chip = chips_[i];
    auto box = boxes.chips[i];
    g.setColour(chip.on ? theme::accent.withMultipliedBrightness(0.8f) : theme::panelRaised);
    g.fillRoundedRectangle(box.toFloat(), 4.0f);
    box = box.reduced(9, 0);
    if (playable_ || chip.lamp) {
      const auto mark = box.removeFromLeft(14).toFloat().withSizeKeepingCentre(8.0f, 9.0f).translated(-3.0f, 0.0f);
      g.setColour(chip.lamp ? theme::solo : chip.on ? juce::Colours::white : theme::textDim);
      if (chip.lamp) {
        g.fillEllipse(mark.withSizeKeepingCentre(7.0f, 7.0f));
      } else if (chip.on) {
        g.fillRect(mark.withWidth(2.8f));
        g.fillRect(mark.withLeft(mark.getX() + 5.2f));
      } else {
        juce::Path arrow;
        arrow.addTriangle(mark.getX(), mark.getY(), mark.getX(), mark.getBottom(), mark.getRight(), mark.getCentreY());
        g.fillPath(arrow);
      }
    }
    g.setColour(chip.on ? juce::Colours::white : theme::text);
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
  g.setColour(theme::background);
  g.fillRoundedRectangle(area.toFloat(), 4.0f);
  const bool plays = !state_.id.empty();
  if (plays && state_.length > 0) {
    g.setColour(theme::accent.withAlpha(0.28f));
    g.fillRoundedRectangle(area.toFloat().withWidth(area.toFloat().getWidth() * static_cast<float>(std::clamp(state_.position / state_.length, 0.0, 1.0))), 4.0f);
  }
  auto text = area.reduced(10, 0);
  g.setFont(theme::font(12.5f));
  if (plays) {
    g.setColour(theme::textDim);
    if (state_.length > 0) {
      const juce::String time = toJuce(live::clockText(state_.position) + " / " + live::clockText(state_.length));
      g.drawText(time, text.removeFromRight(widthOf(time, theme::font(12.5f)) + 6), juce::Justification::centredRight, false);
    }
    g.setColour(theme::text);
    g.drawText(state_.label + (state_.next.isEmpty() ? juce::String() : speak("   then: ", "   depois: ") + state_.next), text, juce::Justification::centredLeft, true);
  } else {
    g.setColour(state_.error.isEmpty() ? theme::textDim : theme::record.brighter(0.3f));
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
  g.setColour(theme::panelRaised);
  g.fillRoundedRectangle(getLocalBounds().toFloat(), 5.0f);
  if (fraction_ >= 0) {
    const auto bar = getLocalBounds().removeFromBottom(3).toFloat();
    g.setColour(theme::accent);
    g.fillRect(bar.withWidth(bar.getWidth() * static_cast<float>(std::clamp(fraction_, 0.0, 1.0))));
  }
  auto area = getLocalBounds().reduced(12, 8);
  if (isStacked(getWidth()))
    area.removeFromBottom(kNoticeButtonsHeight);
  else
    area.removeFromRight(buttonsWidth());
  const int height = wrappedHeight(text_, theme::font(13.0f), area.getWidth());
  wrappedText(text_, theme::font(13.0f), theme::text).draw(g, area.withSizeKeepingCentre(area.getWidth(), std::max(height, 16)).toFloat());
}

}  // namespace maxdaw::ui
