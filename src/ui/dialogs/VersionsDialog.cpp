#include "ui/dialogs/VersionsDialog.h"

#include <algorithm>
#include <utility>

#include "ui/Theme.h"
#include "ui/util/UiText.h"

namespace maxdaw::ui {

namespace {

constexpr int kTimerHz = 4;
// Asking costs a few runs of git: often enough to notice what others save.
constexpr int kReloadSeconds = 10;
constexpr int kCommitSeconds = 2;
constexpr int kMaxVersions = 1000;
constexpr int kRowHeight = 44;
constexpr int kButtonHeight = 28;

juce::Font smallFont() { return theme::font(12.0f); }

juce::String quoted(const juce::String& text) {
  constexpr int kMaxLength = 80;
  return "\"" + (text.length() > kMaxLength ? text.substring(0, kMaxLength) + ellipsis() : text) + "\"";
}

}  // namespace

VersionsDialog::VersionsDialog(Shell& shell) : shell_(shell) {
  message_.setFont(theme::font(14.0f));
  message_.setTitle("What is new in this version");
  message_.setTextToShowWhenEmpty("What is new? For example: bridge with strings", theme::textDim);
  message_.setInputRestrictions(200);
  // Escape closes the window, as everywhere else in it.
  message_.setEscapeAndReturnKeysConsumed(false);
  message_.onTextChange = [this] { update(); };
  message_.onReturnKey = [this] { save(); };
  save_.setTooltip("Save the project and keep it as it is now, to come back to whenever you like");
  save_.onClick = [this] { save(); };

  list_.setModel(this);
  list_.setTitle("Versions, newest first");
  list_.setRowHeight(kRowHeight);
  list_.setOutlineThickness(1);
  restore_.setTooltip("Go back to the selected version");
  restore_.onClick = [this] { askToRestore(); };
  confirm_.setColour(juce::TextButton::buttonColourId, theme::accent.darker(0.25f));
  confirm_.onClick = [this] { restore(); };
  cancel_.onClick = [this] {
    asking_.clear();
    update();
  };

  for (auto* label : {&state_, &about_, &place_}) {
    styleDialogStatus(*label);
    label->setBorderSize({1, 0, 1, 0});
  }
  about_.setText("A version keeps notes, sounds, mix and comments; audio files stay where they are.",
                 juce::dontSendNotification);
  for (juce::Component* c :
       {static_cast<juce::Component*>(&message_), static_cast<juce::Component*>(&save_), static_cast<juce::Component*>(&state_),
        static_cast<juce::Component*>(&list_), static_cast<juce::Component*>(&note_), static_cast<juce::Component*>(&about_),
        static_cast<juce::Component*>(&place_), static_cast<juce::Component*>(&restore_)})
    addAndMakeVisible(c);
  addChildComponent(confirm_);
  addChildComponent(cancel_);

  dirty_ = shell_.session().isDirty();
  directory_ = shell_.session().directory();
  shell_.session().addListener(this);
  setSize(620, 560);
  reload();
  startTimerHz(kTimerHz);
}

VersionsDialog::~VersionsDialog() { shell_.session().removeListener(this); }

void VersionsDialog::focus(bool message) {
  juce::Component& target = message ? static_cast<juce::Component&>(message_) : list_;
  if (target.isShowing()) target.grabKeyboardFocus();
}

// --- what the project's versions are ---------------------------------------------------------

bool VersionsDialog::isBusy() const { return shell_.runner.work("version.save") || shell_.runner.work("version.restore"); }

const VersionsDialog::Version* VersionsDialog::selected() const {
  const int row = list_.getSelectedRow();
  return row >= 0 && row < static_cast<int>(versions_.size()) ? &versions_[static_cast<std::size_t>(row)] : nullptr;
}

void VersionsDialog::refresh() {
  loaded_ = false;
  reload();
}

void VersionsDialog::reload() {
  ticks_ = 0;
  if (fetching_) {
    fetchAgain_ = true;
    return;
  }
  if (!shell_.session().hasDirectory()) {
    show(json::object(), {});
    return;
  }
  fetching_ = true;
  juce::Component::SafePointer<VersionsDialog> self(this);
  shell_.runner.queryAsync("version.list", json{{"limit", kMaxVersions}},
                           [self](std::optional<json> list, juce::String failure) {
                             if (self == nullptr) return;
                             self->fetching_ = false;
                             // Something changed since it was asked, maybe the project.
                             if (std::exchange(self->fetchAgain_, false))
                               self->reload();
                             else
                               self->show(list, failure);
                           });
  update();
}

void VersionsDialog::show(const std::optional<json>& list, const juce::String& failure) {
  loaded_ = true;
  problem_ = list ? juce::String() : CommandRunner::plainFailure(failure);
  repository_ = list ? textOf(*list, "repo") : juce::String();
  branch_ = list ? textOf(*list, "branch") : juce::String();
  unsaved_ = list && boolOf(*list, "unsaved", true);
  std::vector<Version> versions;
  if (list)
    for (const auto& version : arrayIn(*list, {"versions"}))
      versions.push_back({textOf(version, "commit"), formatWhen(textOf(version, "date")), textOf(version, "by"), textOf(version, "message")});

  if (versions != versions_) {
    // The list remembers the row; what the human chose is the version in it.
    const juce::String chosen = selected() != nullptr ? selected()->commit : juce::String();
    versions_ = std::move(versions);
    list_.updateContent();
    const auto kept = std::find_if(versions_.begin(), versions_.end(), [&](const Version& version) { return version.commit == chosen; });
    if (kept == versions_.end())
      list_.deselectAllRows();
    else
      list_.selectRow(static_cast<int>(kept - versions_.begin()), true);
  }
  list_.repaint();
  update();
}

void VersionsDialog::projectChanged(const ChangeSet& changes, const Project&) {
  if (!dirty_) edited_ = true;
  if (!changes.reset) return;
  asking_.clear();
  if (std::exchange(directory_, shell_.session().directory()) != directory_) {
    outcome_.clear();
    versions_.clear();
    list_.updateContent();
  }
  refresh();
}

void VersionsDialog::timerCallback() {
  const bool busy = isBusy();
  const bool ended = std::exchange(wasBusy_, busy) && !busy;
  if (busy) {
    update();
    return;
  }
  // Saved, or edited after it was saved, by anybody: also both since the last look.
  const bool dirty = shell_.session().isDirty();
  const bool turned = std::exchange(edited_, false) || dirty != dirty_;
  dirty_ = dirty;
  // version.save saves first and commits then: what was asked in between needs asking again.
  if (turned) askAgainIn_ = kCommitSeconds * kTimerHz;
  const bool again = askAgainIn_ > 0 && --askAgainIn_ == 0;
  const bool due = isShowing() && ++ticks_ >= kReloadSeconds * kTimerHz;
  if (ended || turned || again || due) reload();
}

// --- keeping one, and going back to one ---------------------------------------------------------

void VersionsDialog::run(const char* command, json params, std::function<void(const json& result)> done) {
  tell({});
  juce::Component::SafePointer<VersionsDialog> self(this);
  shell_.runner.runAsync(command, std::move(params), [self, done = std::move(done)](std::optional<json> result, juce::String failure) {
    if (self == nullptr) return;
    if (result)
      done(*result);
    else
      self->tell(CommandRunner::plainFailure(failure), true);
    self->reload();
  });
  update();
}

void VersionsDialog::afterSaving(std::function<void()> then) {
  tell({});
  juce::Component::SafePointer<VersionsDialog> self(this);
  if (saveProject)
    saveProject([self, then = std::move(then)] {
      if (self != nullptr && !self->isBusy() && self->shell_.session().hasDirectory()) then();
    });
}

void VersionsDialog::save() {
  const juce::String message = message_.getText().trim();
  if (message.isEmpty() || isBusy()) return;
  asking_.clear();
  afterSaving([this, message] {
    run("version.save", json{{"message", toStd(message)}}, [this, message](const json& result) {
      if (!boolOf(result, "changed", true)) {
        tell("Nothing has changed since the last version, so there is no new one.");
        return;
      }
      message_.clear();
      tell("Saved the version " + quoted(message) + "." +
           (boolOf(result, "created") ? " Its history is in the project folder, in a Git repository of its own." : ""));
    });
  });
}

void VersionsDialog::askToRestore() {
  if (selected() == nullptr || isBusy()) return;
  asking_ = selected()->commit;
  update();
}

void VersionsDialog::restore() {
  const std::string commit = toStd(std::exchange(asking_, {}));
  if (commit.empty() || isBusy()) return;
  afterSaving([this, commit] {
    run("version.restore", json{{"commit", commit}}, [this](const json& result) {
      if (!boolOf(result, "changed", true)) {
        tell("The project already is as it was in that version.");
        return;
      }
      juce::String text = "The project is back at " + quoted(textOf(result, "message")) + ".";
      if (result.contains("backup"))
        text += " What you had before is in the list as " + quoted("Before restoring " + textOf(result, "restored")) + ".";
      if (result.contains("warning")) text += "\n" + textOf(result, "warning");
      tell(text, result.contains("warning"));
    });
  });
}

void VersionsDialog::selectedRowsChanged(int) {
  if (asking_.isNotEmpty() && (selected() == nullptr || selected()->commit != asking_)) asking_.clear();
  update();
}

bool VersionsDialog::keyPressed(const juce::KeyPress& key) {
  if (asking_.isEmpty()) return false;
  if (key == juce::KeyPress::escapeKey) {
    asking_.clear();
    update();
    return true;
  }
  return false;
}

// --- how it looks ---------------------------------------------------------------------------------

void VersionsDialog::tell(const juce::String& text, bool problem) {
  outcome_ = text;
  outcomeIsProblem_ = problem;
  update();
}

juce::String VersionsDialog::emptyText() const {
  if (!versions_.empty()) return {};
  if (!loaded_) return "Reading the versions" + ellipsis();
  if (problem_.isNotEmpty()) return problem_;
  if (!shell_.session().hasDirectory())
    return "This project has no folder yet. Say what is new above and choose Save version: "
           "MaxDaw asks for a folder first, then keeps the version.";
  return "No versions yet. Say what is new above and choose Save version: "
         "you can come back to it whatever happens to the project later.";
}

void VersionsDialog::update() {
  const bool busy = isBusy();
  const bool asking = asking_.isNotEmpty() && !busy;
  message_.setReadOnly(busy);  // disabled, it would lose the keyboard
  save_.setEnabled(!busy && problem_.isEmpty() && message_.getText().trim().isNotEmpty());
  restore_.setEnabled(!busy && selected() != nullptr);
  restore_.setVisible(!asking);
  confirm_.setVisible(asking);
  cancel_.setVisible(asking);
  if (loaded_)
    state_.setText(versions_.empty() ? juce::String()
                   : unsaved_        ? juce::String("The project has changed since the last version.")
                                     : juce::String("Nothing has changed since the last version."),
                   juce::dontSendNotification);
  place_.setTooltip(repository_);

  std::vector<TextBlock::Paragraph> note;
  if (busy) {
    const auto work = shell_.runner.work("version.restore") ? shell_.runner.work("version.restore") : shell_.runner.work("version.save");
    const juce::String doing = work && work->message.isNotEmpty() ? work->message : juce::String("working");
    note.push_back({doing.substring(0, 1).toUpperCase() + doing.substring(1) + ellipsis(), theme::text});
  } else if (asking) {
    note.push_back({"Go back to " + quoted(selected()->message) + " (" + selected()->when + ")?", theme::text});
    note.push_back({"The project as it is now is kept as a version first, so you can come back to it.", theme::textDim});
  } else if (outcome_.isNotEmpty()) {
    note.push_back({outcome_, outcomeIsProblem_ ? theme::record.brighter(0.45f) : theme::text});
  } else if (!versions_.empty()) {
    note.push_back({"Choose a version in the list to go back to it.", theme::textDim});
  }
  note_.set(std::move(note));
  resized();
  repaint();
}

void VersionsDialog::paint(juce::Graphics& g) { g.fillAll(theme::panel); }

void VersionsDialog::paintOverChildren(juce::Graphics& g) {
  const juce::String text = emptyText();
  if (text.isEmpty()) return;
  const auto area = list_.getBounds().reduced(48, 12);
  auto message = wrappedText(text, theme::font(14.0f), problem_.isNotEmpty() ? theme::text : theme::textDim);
  message.setJustification(juce::Justification::centred);
  message.draw(g, area.toFloat());
}

void VersionsDialog::resized() {
  auto area = getLocalBounds().reduced(16, 14);
  auto row = area.removeFromTop(kButtonHeight);
  save_.setBounds(row.removeFromRight(112));
  row.removeFromRight(8);
  message_.setBounds(row);
  area.removeFromTop(4);
  state_.setBounds(area.removeFromTop(20));
  area.removeFromTop(6);

  place_.setBounds(area.removeFromBottom(18));
  place_.setText(repository_.isEmpty() ? juce::String()
                                       : "Git repository: " + shortenPath(repository_, smallFont(), std::max(120, area.getWidth() - 230)) +
                                             (branch_.isEmpty() ? juce::String() : ", branch " + branch_),
                 juce::dontSendNotification);
  about_.setBounds(area.removeFromBottom(18));
  area.removeFromBottom(8);

  const int buttons = confirm_.isVisible() ? 100 + 8 + 80 : 100;
  const int noteWidth = area.getWidth() - buttons - 16;
  // A long reason (git explains itself) takes room from the list, never all of it.
  const int noteHeight = juce::jlimit(kButtonHeight, std::max(kButtonHeight, area.getHeight() / 2), note_.heightFor(noteWidth) + 10);
  auto bottom = area.removeFromBottom(noteHeight);
  auto right = bottom.removeFromRight(buttons).removeFromTop(kButtonHeight);
  restore_.setBounds(right);
  confirm_.setBounds(right.removeFromRight(100));
  right.removeFromRight(8);
  cancel_.setBounds(right);
  note_.setBounds(bottom.withWidth(noteWidth).withTrimmedTop(5));
  area.removeFromBottom(10);
  list_.setBounds(area);
}

juce::String VersionsDialog::getTooltipForRow(int row) {
  return row >= 0 && row < getNumRows() ? versions_[static_cast<std::size_t>(row)].message : juce::String();
}

void VersionsDialog::paintListBoxItem(int row, juce::Graphics& g, int width, int height, bool isSelected) {
  if (row < 0 || row >= static_cast<int>(versions_.size())) return;
  const Version& version = versions_[static_cast<std::size_t>(row)];
  if (isSelected)
    g.fillAll(theme::accent.withAlpha(0.45f));
  else if (row % 2 == 1)
    g.fillAll(theme::laneAlt);
  auto area = juce::Rectangle<int>(0, 0, width, height).reduced(12, 5);
  auto top = area.removeFromTop(area.getHeight() / 2);

  g.setFont(smallFont());
  g.setColour(theme::textDim.brighter(isSelected ? 0.5f : 0.0f));
  g.drawText(version.when, top.removeFromRight(116), juce::Justification::centredRight, true);
  g.drawText(version.by, area.withTrimmedRight(124), juce::Justification::centredLeft, true);
  g.drawText(version.commit, area.removeFromRight(116), juce::Justification::centredRight, true);
  if (row == 0 && !unsaved_) {
    g.setColour(theme::meterLow.brighter(0.4f));
    g.drawText("the project now", top.removeFromRight(96), juce::Justification::centredRight, true);
  }
  g.setFont(theme::font(14.0f));
  g.setColour(theme::text);
  g.drawText(version.message, top.withTrimmedRight(8), juce::Justification::centredLeft, true);
}

}  // namespace maxdaw::ui
