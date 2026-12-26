#include "ui/ExportOverlay.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "core/util/Files.h"
#include "ui/Theme.h"
#include "ui/util/UiText.h"

namespace maxdaw::ui {

namespace {

constexpr int kIdleHz = 12;
constexpr int kActiveHz = 30;
// An agent's short render (it measures a few bars) should not make the window flicker:
// the overlay comes up only when one lasts, and then stays long enough to be read.
constexpr double kAgentGraceSec = 0.6;
constexpr juce::uint32 kAgentLingerMs = 800;
constexpr juce::uint32 kFlashMs = 350;
constexpr juce::uint32 kFailedOnTaskbarMs = 5000;
constexpr double kPaceWindowSec = 6.0;

constexpr int kCardWidth = 520;
constexpr int kPadding = 24;
constexpr int kButtonHeight = 30;

int widthOf(const juce::Font& font, const juce::String& text) {
  return juce::GlyphArrangement::getStringWidthInt(font, text);
}

// As many whole words as fit in `lines` lines.
juce::String elided(const juce::String& text, const juce::Font& font, int width, int lines) {
  const auto fits = [&](const juce::String& candidate) {
    juce::TextLayout layout;
    layout.createLayout(wrappedText(candidate, font, theme::text), static_cast<float>(width));
    return layout.getNumLines() <= lines;
  };
  juce::String kept = text;
  while (!fits(kept == text ? kept : kept + ellipsis()) && kept.containsChar(' '))
    kept = kept.upToLastOccurrenceOf(" ", false, false);
  return kept == text ? kept : kept + ellipsis();
}

void drawWrapped(juce::Graphics& g, const juce::String& text, const juce::Font& font,
                 juce::Colour colour, juce::Rectangle<int> area) {
  wrappedText(text, font, colour).draw(g, area.toFloat());
}

// "3:12", "1:02:03"
juce::String clock(double seconds) {
  const int total = juce::jmax(0, juce::roundToInt(seconds));
  const juce::String tail =
      juce::String((total / 60) % 60).paddedLeft(total >= 3600 ? '0' : ' ', total >= 3600 ? 2 : 1) +
      ":" + juce::String(total % 60).paddedLeft('0', 2);
  return total >= 3600 ? juce::String(total / 3600) + ":" + tail : tail;
}

juce::String capitalised(const juce::String& text) {
  return text.substring(0, 1).toUpperCase() + text.substring(1);
}

// 12,345 as "12 345".
juce::String grouped(juce::int64 value) {
  juce::String digits(value);
  for (int at = digits.length() - 3; at > 0; at -= 3)
    digits = digits.substring(0, at) + " " + digits.substring(at);
  return digits;
}

juce::Font titleFont() {
  return theme::font(17.0f, true);
}
juce::Font nameFont() {
  return theme::font(15.0f, true);
}
juce::Font bodyFont() {
  return theme::font(13.0f);
}

struct Figure {
  juce::String label, value, unit;
  juce::Colour colour = theme::text;
};

std::vector<Figure> figuresOf(const json& result) {
  std::vector<Figure> figures;
  figures.push_back({"Length", clock(result.value("durationSec", 0.0)), {}});
  const bool silent = result.value("silent", false);
  const auto add = [&](const char* label, const char* key, const char* unit, juce::Colour colour) {
    const auto it = result.find(key);
    if (it == result.end() || !it->is_number()) return;
    const juce::String value(it->get<double>(), 1);
    if (silent)
      figures.push_back({label, "-", {}, theme::textDim});
    else
      figures.push_back({label, it->get<double>() > 0 ? "+" + value : value, unit, colour});
  };
  add("Loudness", "lufs", "LUFS", theme::text);
  add("True peak", "truePeakDb", "dBTP",
      result.value("clipping", false) ? theme::record.brighter(0.25f) : theme::text);
  return figures;
}

}  // namespace

ExportOverlay::ExportOverlay(Shell& shell) : shell_(shell) {
  setWantsKeyboardFocus(true);
  setMouseClickGrabsKeyboardFocus(true);
  setAlwaysOnTop(true);
  setTitle("Audio export");
  cancel_.onClick = [this] { cancel(); };
  close_.onClick = [this] { dismiss(); };
  reveal_.onClick = [this] { file().revealToUser(); };
  play_.onClick = [this] { file().startAsProcess(); };
  close_.setColour(juce::TextButton::buttonColourId, theme::accent.darker(0.25f));
  cancel_.setTooltip(
      "Stop the export. Nothing is written; an older file of that name stays as it is.");
  play_.setTooltip("Play the file in the program Windows opens it with");
  for (auto* button : {&cancel_, &close_, &reveal_, &play_})
    addChildComponent(*button);

  // Those that ended before this window existed are not news.
  if (const RenderService* renderer = shell_.context.engine.renderer())
    if (const auto ended = renderer->endedExports(0); !ended.empty()) lastEnded_ = ended.back().id;
  startTimerHz(kIdleHz);
}

ExportOverlay::~ExportOverlay() {
  stopTimer();
  taskbar_.show(*this, TaskbarProgress::State::None);
}

bool ExportOverlay::isWaiting(const ExportStatus& status) {
  return status.id != 0 && !status.active && status.outcome.empty();
}

ExportStatus ExportOverlay::current() const {
  const RenderService* renderer = shell_.context.engine.renderer();
  if (renderer == nullptr) return {};
  // In this order: one whose turn comes between the two questions is in both answers.
  const auto waiting = renderer->waitingExports();
  const ExportStatus running = renderer->exportStatus();
  if (running.active && running.byKind == "human") return running;
  for (const auto& each : waiting)
    if (each.byKind == "human" && each.id != running.id) return each;
  return running;
}

bool ExportOverlay::exportRunning() const { return isUnderWay(current()); }

bool ExportOverlay::ownExportRunning() const {
  const ExportStatus status = current();  // the human's, if there is one
  return isUnderWay(status) && status.byKind == "human";
}

juce::String ExportOverlay::titlePrefix() const {
  if (card_ != Card::Running || !isUnderWay(status_)) return {};
  if (isWaiting(status_)) return "Waiting to export - ";
  return "Exporting " + juce::String(static_cast<int>(status_.fraction * 100.0)) + "% - ";
}

const char* ExportOverlay::cardName() const {
  switch (card_) {
    case Card::Running:
      return isWaiting(status_) ? "waiting" : "running";
    case Card::Finished:
      return "finished";
    case Card::Failed:
      return "failed";
    case Card::None:
      break;
  }
  return "";
}

juce::String ExportOverlay::footnote() const {
  // Only this window is blocked while it waits: agents can still edit.
  if (isWaiting(status_))
    return "The export starts by itself when that is done, with the project as it is then.";
  return "MaxDaw is locked until the export ends, so the file is exactly what you hear.";
}

juce::File ExportOverlay::file() const {
  const std::string& path = kept_ && card_ != Card::Running ? kept_->file : status_.file;
  return path.empty() ? juce::File() : juce::File(toJuce(path));
}

// --- following the export -----------------------------------------------------------------

void ExportOverlay::timerCallback() {
  refresh();
}

void ExportOverlay::refresh() {
  const RenderService* renderer = shell_.context.engine.renderer();
  if (renderer == nullptr) return;
  const ExportStatus before = std::exchange(status_, current());
  // Asked after that: one that ends in between is still shown running, never as nothing.
  const auto over = renderer->endedExports(lastEnded_);
  const juce::uint32 now = juce::Time::getMillisecondCounter();

  if (status_.id != before.id || (status_.active && !before.active))
    begin();
  else if (status_.file != before.file)
    resized();  // the card has room for a name only when there is one
  for (const auto& each : over) {
    lastEnded_ = each.id;
    ended(each);
  }

  if (isUnderWay(status_)) {
    if (status_.active) updateRemaining();
    const bool quiet = status_.byKind != "human" && status_.elapsedSec < kAgentGraceSec &&
                       card_ != Card::Running && flashUntil_ == 0;
    if (!quiet) showCard(Card::Running);
    if (card_ == Card::Running && status_.byKind != "human" && lingerUntil_ == 0)
      lingerUntil_ = now + kAgentLingerMs;
    taskbar_.show(*this, TaskbarProgress::State::Running, status_.fraction);
  } else {
    const bool lingering = card_ == Card::Running && lingerUntil_ != 0 && now < lingerUntil_ &&
                           status_.outcome == "done";
    if (!lingering)
      showCard(!kept_ ? Card::None : kept_->outcome == "done" ? Card::Finished : Card::Failed);
    taskbar_.show(*this, failedUntil_ != 0 && now < failedUntil_ ? TaskbarProgress::State::Failed
                                                                 : TaskbarProgress::State::None);
  }
  keepModal();

  if (card_ == Card::Running) {
    shownFraction_ += (fraction() - shownFraction_) * 0.35;
    const bool cancelling = status_.cancelling;
    cancel_.setEnabled(isUnderWay(status_) && !cancelling);
    cancel_.setButtonText(cancelling ? "Cancelling" + ellipsis() : juce::String("Cancel"));
    repaint(cardArea_);
  }
  if (flashUntil_ != 0 && now >= flashUntil_) {
    flashUntil_ = 0;
    repaint(cardArea_);
  }

  if (const auto title = titlePrefix(); std::exchange(shownTitle_, title) != title && onTitleChanged)
    onTitleChanged();
  const int hz = isUnderWay(status_) || card_ == Card::Running ? kActiveHz : kIdleHz;
  if (getTimerInterval() != 1000 / hz) startTimerHz(hz);
}

void ExportOverlay::begin() {
  pace_.clear();
  remaining_.clear();
  remainingAt_ = 0;
  lingerUntil_ = 0;
  failedUntil_ = 0;
  resized();  // one that waited until now had another footnote
}

void ExportOverlay::ended(const ExportStatus& status) {
  const juce::String name = status.file.empty()
                                ? juce::String("the project")
                                : toJuce(files::toUtf8(files::fromUtf8(status.file).filename()));
  if (status.outcome == "failed")
    failedUntil_ = juce::Time::getMillisecondCounter() + kFailedOnTaskbarMs;
  if (status.byKind == "human") {
    if (status.outcome == "cancelled") {
      shell_.runner.report("The export of " + name + " was cancelled; nothing was written");
      return;
    }
    kept_ = status;
    resized();  // the card may already show an earlier one, of another height
    repaint();
    TaskbarProgress::callAttention(*this);
    return;
  }
  const juce::String who = status.byName.empty() ? juce::String("An agent") : toJuce(status.byName);
  if (status.outcome == "done")
    shell_.runner.report(who + " exported " + name + " (" +
                             clock(status.result ? status.result->value("durationSec", 0.0) : 0.0) +
                             ")",
                         false, true);
  else if (status.outcome == "cancelled")
    shell_.runner.report("The export of " + name + " by " + who + " was cancelled", false, true);
  else
    shell_.runner.report(
        "The export of " + name + " by " + who + " failed: " + toJuce(status.error), true, true);
}

void ExportOverlay::updateRemaining() {
  const double elapsed = status_.elapsedSec;
  if (pace_.empty() || status_.fraction > pace_.back().second)
    pace_.emplace_back(elapsed, status_.fraction);
  while (pace_.size() > 2 && elapsed - pace_.front().first > kPaceWindowSec)
    pace_.pop_front();
  if (status_.cancelling) {
    remaining_.clear();
    return;
  }
  if (elapsed < 1.5 || elapsed - remainingAt_ < 1.0)
    return;  // a figure that changes every second can be read
  remainingAt_ = elapsed;
  // The pace of the last seconds: waiting for samples, rendering and writing differ a lot.
  const double span = elapsed - pace_.front().first;
  const double gained = status_.fraction - pace_.front().second;
  if (span < 1.0 || gained <= 0.0) return;
  const double seconds = (1.0 - status_.fraction) * span / gained;
  if (seconds > 6 * 3600)
    remaining_.clear();
  else if (seconds < 5)
    remaining_ = "a few seconds left";
  else
    remaining_ = "about " + clock(std::ceil(seconds / 5.0) * 5.0) + " left";
}

void ExportOverlay::cancel() {
  // The one on the card: another may be running while this one waits.
  RenderService* renderer = shell_.context.engine.renderer();
  if (renderer != nullptr) renderer->cancelExport(status_.id);
  refresh();
}

void ExportOverlay::dismiss() {
  if (!kept_ || isUnderWay(status_)) return;
  kept_.reset();
  failedUntil_ = 0;
  refresh();
}

void ExportOverlay::flash() {
  flashUntil_ = juce::Time::getMillisecondCounter() + kFlashMs;
  if (card_ == Card::None) refresh();  // an agent's export that has only just begun
  repaint(cardArea_);
}

// The running card stays a moment after an agent's export is done.
double ExportOverlay::fraction() const {
  return isUnderWay(status_) ? juce::jlimit(0.0, 1.0, status_.fraction) : 1.0;
}

// --- being there, and in front ------------------------------------------------------------------

void ExportOverlay::showCard(Card card) {
  if (card == card_) return;
  const bool wasUp = card_ != Card::None;
  card_ = card;
  const bool up = card_ != Card::None;
  if (card_ == Card::Running)
    shownFraction_ = status_.fraction;  // it may have been running for a while
  cancel_.setVisible(card_ == Card::Running);
  close_.setVisible(card_ == Card::Finished || card_ == Card::Failed);
  reveal_.setVisible(card_ == Card::Finished);
  play_.setVisible(card_ == Card::Finished);
  resized();
  if (up != wasUp) {
    if (up) juce::PopupMenu::dismissAllActiveMenus();
    // Before it is hidden: leaving, JUCE brings what was modal before (a question, a
    // comment's thread) to the front; hiding ends the modal state without that.
    if (!up) exitModalState(0);
    setVisible(up);
    if (up) toFront(false);
    if (onUpChanged) onUpChanged(up);
  }
  repaint();
}

void ExportOverlay::keepModal() {
  const bool wanted = card_ != Card::None && isShowing();
  if (wanted == isCurrentlyModal(false)) {
    // A dialog that opened after the overlay did (an alert) would sit on top of it.
    if (wanted && !isCurrentlyModal(true) && getCurrentlyModalComponent() != nullptr) {
      exitModalState(0);
      enterModalState(true);
    }
    return;
  }
  if (wanted)
    enterModalState(true);
  else
    exitModalState(0);
}

bool ExportOverlay::canModalEventBeSentToComponent(const juce::Component* target) {
  // The window itself can still be moved, resized and minimised while the human waits;
  // its close button asks MainComponent.
  return target == getTopLevelComponent();
}

void ExportOverlay::inputAttemptWhenModal() {
  flash();
  if (auto* top = getTopLevelComponent(); top != nullptr && juce::Process::isForegroundProcess())
    top->toFront(true);
}

void ExportOverlay::mouseDown(const juce::MouseEvent& event) {
  if (!cardArea_.contains(event.getPosition())) flash();
}

bool ExportOverlay::keyPressed(const juce::KeyPress& key) {
  if (card_ == Card::Finished || card_ == Card::Failed)
    if (key == juce::KeyPress::escapeKey || key == juce::KeyPress::returnKey) dismiss();
  return true;  // whatever it was, it must not reach the shortcuts of the window behind
}

bool ExportOverlay::keyStateChanged(bool) {
  return true;
}

// --- the card -----------------------------------------------------------------------------------

juce::String ExportOverlay::problemText() const {
  if (!kept_ || kept_->result == nullptr) return {};
  const json& result = *kept_->result;
  if (result.value("silent", false))
    return "The file is silent. Check muted tracks, the range, and that every instrument has a "
           "sound loaded.";
  if (!result.value("clipping", false)) return {};
  const auto samples = result.value("clippedSamples", juce::int64{0});
  return "It clips: " + grouped(samples) + (samples == 1 ? " sample is" : " samples are") +
         " at full scale, which distorts. Lower the master fader, or export with Normalize on.";
}

std::vector<ExportOverlay::Note> ExportOverlay::noteLines(int width) const {
  std::vector<Note> notes;
  if (!kept_ || kept_->result == nullptr) return notes;
  const json& result = *kept_->result;
  // A warning can be long, and names commands: the export dialog has all of it.
  const auto add = [&](const juce::String& text, juce::Colour colour) {
    notes.push_back({elided(text, bodyFont(), width, 2), colour});
  };
  if (const auto stems = result.find("stems"); stems != result.end() && stems->is_object())
    add(juce::String(static_cast<int>(stems->size())) + (stems->size() == 1 ? " stem" : " stems") +
            " beside it, one file per track",
        theme::textDim);
  if (const auto previous = result.find("previous");
      previous != result.end() && previous->is_string())
    add("The previous version is kept as history/" +
            toJuce(files::toUtf8(files::fromUtf8(previous->get<std::string>()).filename())),
        theme::textDim);
  if (const auto warnings = result.find("warnings");
      warnings != result.end() && warnings->is_array() && !warnings->empty()) {
    const auto count = static_cast<int>(warnings->size());
    add((count == 1 ? juce::String("1 warning: ")
                    : juce::String(count) + " warnings, the first: ") +
            toJuce(warnings->front().get<std::string>()),
        theme::solo);
  }
  return notes;
}

juce::String ExportOverlay::reasonText(int width) const {
  return kept_ ? elided(toJuce(kept_->error), bodyFont(), width, 8) : juce::String();
}

int ExportOverlay::cardHeight() const {
  const int width = std::min(kCardWidth, std::max(280, getWidth() - 32)) - 2 * kPadding;
  const int header = kPadding + 22 + 12;
  // One that waits, or was refused before it began, has no file yet.
  const bool named = file() != juce::File();
  const int fileLines = named ? 20 + 18 : 0;
  const int buttons = 18 + kButtonHeight + kPadding - 4;
  switch (card_) {
    case Card::Running:
      return header + fileLines + (named ? 14 : 0) + 38 + 6 + 12 + 10 + 18 + 16 +
             wrappedHeight(footnote(), bodyFont(), width) + buttons;
    case Card::Finished: {
      int height = header + fileLines + 16 + 58;
      if (const auto problem = problemText(); problem.isNotEmpty())
        height += 14 + wrappedHeight(problem, bodyFont(), width - 24) + 16;
      const auto notes = noteLines(width);
      for (const auto& note : notes)
        height += 6 + wrappedHeight(note.text, bodyFont(), width);
      return height + (notes.empty() ? 0 : 8) + buttons;
    }
    case Card::Failed:
      return header + fileLines + (named ? 12 : 0) + wrappedHeight(reasonText(width), bodyFont(), width) + buttons;
    case Card::None:
      break;
  }
  return 0;
}

void ExportOverlay::resized() {
  if (card_ == Card::None) return;
  const int width = std::min(kCardWidth, std::max(280, getWidth() - 32));
  cardArea_ = getLocalBounds().withSizeKeepingCentre(
      width, std::min(cardHeight(), std::max(120, getHeight() - 16)));
  auto row = cardArea_.reduced(kPadding, 0)
                 .withTrimmedBottom(kPadding - 4)
                 .removeFromBottom(kButtonHeight);
  cancel_.setBounds(row.withLeft(row.getRight() - 116));
  close_.setBounds(row.withLeft(row.getRight() - 100));
  reveal_.setBounds(row.removeFromLeft(130));
  row.removeFromLeft(8);
  play_.setBounds(row.removeFromLeft(80));
}

void ExportOverlay::paint(juce::Graphics& g) {
  g.fillAll(juce::Colours::black.withAlpha(0.6f));
  if (card_ == Card::None) return;
  const auto card = cardArea_.toFloat();
  const bool flashing = flashUntil_ != 0;
  g.setColour(theme::panel);
  g.fillRoundedRectangle(card, 8.0f);
  g.setColour(flashing ? theme::accent : theme::gridBar);
  g.drawRoundedRectangle(card.reduced(flashing ? 1.0f : 0.5f), 8.0f, flashing ? 2.0f : 1.0f);

  const juce::Graphics::ScopedSaveState clip(g);
  g.reduceClipRegion(cardArea_);
  auto area = cardArea_.reduced(kPadding, 0).withTrimmedTop(kPadding);
  if (card_ == Card::Running) paintRunning(g, area);
  if (card_ == Card::Finished) paintFinished(g, area);
  if (card_ == Card::Failed) paintFailed(g, area);
}

void ExportOverlay::paintFile(juce::Graphics& g, juce::Rectangle<int>& area) const {
  const juce::File target = file();
  if (target == juce::File()) return;
  auto name = area.removeFromTop(20);
  auto folder = area.removeFromTop(18);
  g.setFont(nameFont());
  g.setColour(theme::text);
  g.drawText(target.getFileName(), name, juce::Justification::centredLeft, true);
  g.setFont(bodyFont());
  g.setColour(theme::textDim);
  g.drawText(
      shortenPath(target.getParentDirectory().getFullPathName(), bodyFont(), folder.getWidth()),
      folder, juce::Justification::centredLeft, true);
}

void ExportOverlay::paintRunning(juce::Graphics& g, juce::Rectangle<int> area) {
  const bool agent = status_.byKind != "human";
  const juce::String who =
      status_.byName.empty() ? juce::String("An agent") : toJuce(status_.byName);
  g.setFont(titleFont());
  g.setColour(theme::text);
  g.drawText(agent ? who + " is exporting audio" : juce::String("Exporting audio"),
             area.removeFromTop(22), juce::Justification::centredLeft, true);
  area.removeFromTop(12);
  paintFile(g, area);
  if (file() != juce::File()) area.removeFromTop(14);

  const bool waiting = isWaiting(status_);
  auto row = area.removeFromTop(38);
  g.setFont(theme::font(waiting ? 24.0f : 34.0f, true));
  g.setColour(waiting ? theme::textDim : theme::text);
  if (waiting)
    g.drawText("Waiting" + ellipsis(), row, juce::Justification::centredLeft, false);
  else
    g.drawText(juce::String(static_cast<int>(fraction() * 100.0)) + "%", row.removeFromLeft(120),
               juce::Justification::centredLeft, false);
  g.setFont(theme::font(14.0f));
  g.setColour(theme::textDim);
  if (status_.active)
    g.drawText(remaining_, row.withTrimmedTop(12), juce::Justification::centredRight, true);
  area.removeFromTop(6);

  const auto bar = area.removeFromTop(12).toFloat();
  g.setColour(theme::background);
  g.fillRoundedRectangle(bar, 6.0f);
  const float filled = bar.getWidth() * static_cast<float>(juce::jlimit(0.0, 1.0, shownFraction_));
  if (filled > 1.0f) {
    const juce::Graphics::ScopedSaveState clip(g);
    juce::Path outline;
    outline.addRoundedRectangle(bar, 6.0f);
    g.reduceClipRegion(outline);
    g.setColour(status_.cancelling ? theme::textDim : theme::accent);
    g.fillRect(bar.withWidth(filled));
  }
  area.removeFromTop(10);

  row = area.removeFromTop(18);
  g.setFont(bodyFont());
  g.setColour(theme::textDim);
  g.drawText(clock(status_.elapsedSec) + " elapsed", row.removeFromRight(100),
             juce::Justification::centredRight, true);
  g.setColour(theme::text);
  // While it waits, what for: "waiting for composer's export to end".
  const juce::String doing = !isUnderWay(status_) ? juce::String("Done")
                             : status_.cancelling ? juce::String("Cancelling")
                                                  : capitalised(toJuce(status_.message));
  g.drawText(doing, row, juce::Justification::centredLeft, true);
  area.removeFromTop(16);
  drawWrapped(g, footnote(), bodyFont(), theme::textDim, area);
}

void ExportOverlay::paintFinished(juce::Graphics& g, juce::Rectangle<int> area) {
  auto title = area.removeFromTop(22);
  // A tick in a disc, drawn: no font has to have it.
  const auto disc = title.removeFromLeft(22).toFloat().withSizeKeepingCentre(20.0f, 20.0f);
  g.setColour(theme::meterLow);
  g.fillEllipse(disc);
  juce::Path tick;
  tick.startNewSubPath(disc.getX() + 5.5f, disc.getY() + 10.5f);
  tick.lineTo(disc.getX() + 8.8f, disc.getY() + 13.8f);
  tick.lineTo(disc.getX() + 14.6f, disc.getY() + 6.8f);
  g.setColour(juce::Colours::white);
  g.strokePath(tick, juce::PathStrokeType(2.0f, juce::PathStrokeType::curved,
                                          juce::PathStrokeType::rounded));
  title.removeFromLeft(10);
  g.setFont(titleFont());
  g.setColour(theme::text);
  g.drawText("Export finished", title, juce::Justification::centredLeft, true);
  area.removeFromTop(12);
  paintFile(g, area);
  area.removeFromTop(16);

  if (!kept_ || kept_->result == nullptr) return;
  const auto figures = figuresOf(*kept_->result);
  auto row = area.removeFromTop(58);
  constexpr int kGap = 8;
  const int width = (row.getWidth() - kGap * (static_cast<int>(figures.size()) - 1)) /
                    std::max(1, static_cast<int>(figures.size()));
  for (const auto& figure : figures) {
    auto tile = row.removeFromLeft(width);
    row.removeFromLeft(kGap);
    g.setColour(theme::background);
    g.fillRoundedRectangle(tile.toFloat(), 5.0f);
    tile = tile.reduced(12, 8);
    g.setFont(theme::font(12.0f));
    g.setColour(theme::textDim);
    g.drawText(figure.label, tile.removeFromTop(15), juce::Justification::centredLeft, true);
    const juce::Font valueFont = theme::font(20.0f, true);
    g.setFont(valueFont);
    g.setColour(figure.colour);
    g.drawText(figure.value, tile, juce::Justification::bottomLeft, true);
    if (figure.unit.isNotEmpty()) {
      g.setFont(theme::font(12.0f));
      g.setColour(theme::textDim);
      g.drawText(figure.unit,
                 tile.withTrimmedLeft(widthOf(valueFont, figure.value) + 5).withTrimmedBottom(2),
                 juce::Justification::bottomLeft, true);
    }
  }

  const int textWidth = area.getWidth();
  if (const auto problem = problemText(); problem.isNotEmpty()) {
    area.removeFromTop(14);
    const auto box = area.removeFromTop(wrappedHeight(problem, bodyFont(), textWidth - 24) + 16);
    g.setColour(theme::record.withAlpha(0.16f));
    g.fillRoundedRectangle(box.toFloat(), 5.0f);
    drawWrapped(g, problem, bodyFont(), theme::record.brighter(0.45f), box.reduced(12, 8));
  }
  const auto notes = noteLines(textWidth);
  if (!notes.empty()) area.removeFromTop(8);
  for (const auto& note : notes) {
    area.removeFromTop(6);
    drawWrapped(g, note.text, bodyFont(), note.colour,
                area.removeFromTop(wrappedHeight(note.text, bodyFont(), textWidth)));
  }
}

void ExportOverlay::paintFailed(juce::Graphics& g, juce::Rectangle<int> area) {
  g.setFont(titleFont());
  g.setColour(theme::record.brighter(0.25f));
  g.drawText("The export failed", area.removeFromTop(22), juce::Justification::centredLeft, true);
  area.removeFromTop(12);
  paintFile(g, area);
  if (file() != juce::File()) area.removeFromTop(12);
  drawWrapped(g, reasonText(area.getWidth()), bodyFont(), theme::text, area);
}

}  // namespace maxdaw::ui
