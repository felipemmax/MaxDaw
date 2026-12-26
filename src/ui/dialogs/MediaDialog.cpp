#include "ui/dialogs/MediaDialog.h"

#include <algorithm>
#include <utility>

#include "ui/Theme.h"
#include "ui/util/UiText.h"

namespace maxdaw::ui {

namespace {

constexpr int kTimerHz = 10;  // smooth enough for the progress bar
// Asking adds up the files of the project: no more often than somebody would look.
constexpr int kReloadSeconds = 6;
constexpr int kRowHeight = 46;
constexpr int kButtonHeight = 28;
constexpr int kMargin = 16;
constexpr const char* kFolderName = "MaxDaw Media";

const juce::Colour& good() {
  static const juce::Colour colour = theme::meterLow.brighter(0.4f);
  return colour;
}
const juce::Colour& bad() {
  static const juce::Colour colour = theme::record.brighter(0.45f);
  return colour;
}

juce::String kindOf(const json& drive) {
  const auto ssd = drive.find("ssd");
  const bool known = ssd != drive.end() && ssd->is_boolean();
  juce::String text = !known ? "SSD or hard disk: unknown" : ssd->get<bool>() ? "SSD" : "Hard disk";
  const juce::String bus = textOf(drive, "bus");
  if (bus.isNotEmpty()) text += bus == "nvme" ? juce::String(", NVMe") : ", " + bus.toUpperCase();
  if (boolOf(drive, "external")) text += ", external";
  return text;
}

juce::String fileName(const juce::String& path) { return path.substring(path.lastIndexOfAnyOf("/\\") + 1); }

}  // namespace

MediaDialog::MediaDialog(Shell& shell) : shell_(shell) {
  styleDialogCaption(projectCaption_, "This project's audio");
  styleDialogCaption(rootCaption_, "Media folder: where the audio and exports of every project on this computer are kept");
  for (auto* label : {&place_, &root_}) {
    label->setFont(theme::font(14.0f));
    label->setJustificationType(juce::Justification::centredLeft);
    label->setMinimumHorizontalScale(1.0f);
  }
  styleDialogStatus(sizes_);
  for (auto* label : {&projectCaption_, &place_, &sizes_, &rootCaption_, &root_}) label->setBorderSize({1, 0, 1, 0});
  showFolder_.setTooltip("Open this folder in Explorer");
  showFolder_.onClick = [this] {
    juce::File folder(textOf(info_, "dir"));
    // A project gets its folder with its first file: until then, the one it will be in.
    while (!folder.isDirectory() && !folder.isRoot()) folder = folder.getParentDirectory();
    folder.startAsProcess();
  };
  move_.setTooltip("Each file is copied and compared; the originals go only when every copy is good");
  move_.setColour(juce::TextButton::buttonColourId, theme::accent.darker(0.25f));
  move_.onClick = [this] { move(); };

  drivesList_.setModel(this);
  drivesList_.setTitle("Drives");
  drivesList_.setRowHeight(kRowHeight);
  drivesList_.setOutlineThickness(1);
  useDrive_.onClick = [this] { useSelectedDrive(); };
  choose_.setTooltip("Any folder outside the projects, best on an SSD of its own");
  choose_.onClick = [this] { chooseFolder(); };
  inProject_.setTooltip("No media folder: each project keeps its audio and exports in its own folder, where Git ignores them");
  inProject_.onClick = [this] { setRoot({}); };

  for (juce::Component* c :
       {static_cast<juce::Component*>(&projectCaption_), static_cast<juce::Component*>(&place_), static_cast<juce::Component*>(&sizes_),
        static_cast<juce::Component*>(&showFolder_), static_cast<juce::Component*>(&pending_), static_cast<juce::Component*>(&rootCaption_),
        static_cast<juce::Component*>(&root_), static_cast<juce::Component*>(&drivesList_), static_cast<juce::Component*>(&useDrive_),
        static_cast<juce::Component*>(&choose_), static_cast<juce::Component*>(&notes_)})
    addAndMakeVisible(c);
  addChildComponent(move_);
  progressBar_.setPercentageDisplay(false);  // the text above it says how much
  addChildComponent(progressBar_);
  addChildComponent(inProject_);

  shell_.session().addListener(this);
  setSize(680, 560);
  reload();
  startTimerHz(kTimerHz);
}

MediaDialog::~MediaDialog() { shell_.session().removeListener(this); }

// --- what there is -------------------------------------------------------------------------------

bool MediaDialog::isBusy() const { return shell_.runner.work("media.move") || shell_.runner.work("media.set"); }

const MediaDialog::Drive* MediaDialog::selectedDrive() const {
  const int row = drivesList_.getSelectedRow();
  return row >= 0 && row < static_cast<int>(drives_.size()) ? &drives_[static_cast<std::size_t>(row)] : nullptr;
}

juce::String MediaDialog::folderOn(const Drive& drive) {
  return drive.root + (drive.root.endsWithChar('/') ? "" : "/") + kFolderName;
}

void MediaDialog::refresh() {
  loaded_ = false;
  reload();
}

void MediaDialog::reload() {
  ticks_ = 0;
  if (fetching_) {
    fetchAgain_ = true;
    return;
  }
  fetching_ = true;
  juce::Component::SafePointer<MediaDialog> self(this);
  shell_.runner.queryAsync("media.info", json::object(), [self](std::optional<json> info, juce::String failure) {
    if (self == nullptr) return;
    self->fetching_ = false;
    // Something changed since it was asked, maybe the project.
    if (std::exchange(self->fetchAgain_, false))
      self->reload();
    else
      self->show(info, failure);
  });
  update();
}

void MediaDialog::show(const std::optional<json>& info, const juce::String& failure) {
  loaded_ = true;
  problem_ = info ? juce::String() : CommandRunner::plainFailure(failure);
  info_ = info.value_or(json::object());

  std::vector<Drive> drives;
  const juce::String recommended = textOf(info_, "recommended");
  const juce::String inUse = info_.contains("drive") && info_["drive"].is_object() ? textOf(info_["drive"], "root") : juce::String();
  if (info_.contains("drives"))
    for (const auto& each : info_["drives"]) {
      Drive drive;
      drive.root = textOf(each, "root");
      drive.label = textOf(each, "label");
      drive.kind = kindOf(each);
      drive.freeGb = numberOf(each, "freeGb");
      drive.totalGb = numberOf(each, "totalGb");
      drive.inUse = drive.root == inUse;
      drive.recommended = drive.root == recommended;
      drives.push_back(std::move(drive));
    }
  if (drives != drives_) {
    // What somebody chose; before that, the one to choose.
    const juce::String chosen = selectedDrive() != nullptr ? selectedDrive()->root : textOf(info_, "root").isEmpty() ? recommended : juce::String();
    drives_ = std::move(drives);
    drivesList_.updateContent();
    const auto kept = std::find_if(drives_.begin(), drives_.end(), [&](const Drive& drive) { return drive.root == chosen; });
    if (kept == drives_.end())
      drivesList_.deselectAllRows();
    else
      drivesList_.selectRow(static_cast<int>(kept - drives_.begin()), true);
    drivesList_.repaint();
  }
  update();
}

void MediaDialog::projectChanged(const ChangeSet& changes, const Project& before) {
  // Another project, or (nothing was edited) its files are looked for somewhere else now.
  if (changes.reset) outcome_.clear();
  if (changes.reset || &before == &shell_.project()) refresh();
}

void MediaDialog::timerCallback() {
  const bool busy = isBusy();
  const bool ended = std::exchange(wasBusy_, busy) && !busy;
  if (busy) {
    update();
    return;
  }
  const bool due = isShowing() && ++ticks_ >= kReloadSeconds * kTimerHz;
  if (ended || due) reload();
}

// --- what can be done ------------------------------------------------------------------------------

void MediaDialog::run(const char* command, json params, std::function<void(const json& result)> done) {
  tell({});
  juce::Component::SafePointer<MediaDialog> self(this);
  shell_.runner.runAsync(command, std::move(params), [self, done = std::move(done)](std::optional<json> result, juce::String failure) {
    if (self == nullptr) return;
    if (result)
      done(*result);
    else
      self->tell({{CommandRunner::plainFailure(failure), bad()}});
    self->reload();
  });
  update();
}

void MediaDialog::setRoot(const juce::String& root) {
  if (isBusy()) return;
  const json params = root.isEmpty() ? json{{"inProject", true}} : json{{"root", toStd(root)}};
  run("media.set", params, [this](const json& result) {
    const juce::String chosen = textOf(result, "root");
    tell({{chosen.isEmpty() ? juce::String("New audio and exports now go to each project's own folder. What is in the media folder is still found there.")
                            : "New audio and exports now go to " + chosen + ". What is elsewhere stays there and is still found.",
           good()}});
  });
}

void MediaDialog::useSelectedDrive() {
  if (useDrive_.isEnabled() && selectedDrive() != nullptr) setRoot(folderOn(*selectedDrive()));
}

void MediaDialog::chooseFolder() {
  const juce::String root = textOf(info_, "root");
  const juce::String recommended = textOf(info_, "recommended");
  chooser_ = std::make_unique<juce::FileChooser>("Media folder: choose (or create) the folder for audio and exports",
                                                 juce::File(root.isNotEmpty() ? root : recommended));
  juce::Component::SafePointer<MediaDialog> self(this);
  chooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
                        [self](const juce::FileChooser& chooser) {
                          const juce::File chosen = chooser.getResult();
                          if (self != nullptr && chosen != juce::File()) self->setRoot(chosen.getFullPathName());
                        });
}

void MediaDialog::move() {
  if (isBusy()) return;
  const juce::String to = textOf(info_, "root").isEmpty() ? "the project's own folder" : "the media folder";
  run("media.move", json::object(), [this, to](const json& result) {
    const int moved = juce::roundToInt(numberOf(result, "movedFiles"));
    std::vector<TextBlock::Paragraph> outcome;
    if (moved > 0)
      outcome.push_back({"Moved " + juce::String(moved) + (moved == 1 ? " file (" : " files (") + formatSize(numberOf(result, "movedMb")) +
                             ") to " + to + ".",
                         good()});
    const json kept = arrayIn(result, {"kept"});
    if (!kept.empty()) {
      constexpr std::size_t kMaxNamed = 3;
      juce::String text = juce::String(static_cast<int>(kept.size())) + (kept.size() == 1 ? " file stays" : " files stay") + " where it was: ";
      if (kept.size() > 1) text = text.replace("where it was", "where they were");
      for (std::size_t i = 0; i < std::min(kept.size(), kMaxNamed); ++i)
        text += (i > 0 ? "; " : "") + fileName(textOf(kept[i], "file")) + " (" + textOf(kept[i], "reason") + ")";
      if (kept.size() > kMaxNamed) text += "; and " + juce::String(static_cast<int>(kept.size() - kMaxNamed)) + " more";
      outcome.push_back({text + ".", theme::solo});
    }
    if (outcome.empty()) outcome.push_back({"There was nothing to move.", theme::textDim});
    tell(std::move(outcome));
  });
}

// --- how it looks -------------------------------------------------------------------------------------

void MediaDialog::tell(std::vector<TextBlock::Paragraph> outcome) {
  outcome_ = std::move(outcome);
  update();
}

void MediaDialog::update() {
  const bool busy = isBusy();
  const auto moving = shell_.runner.work("media.move");
  const juce::String root = textOf(info_, "root");
  const juce::String dir = textOf(info_, "dir");
  const bool available = boolOf(info_, "available", true);
  const bool fixed = textOf(info_, "source") == "env";
  const bool known = loaded_ && problem_.isEmpty();
  const double toMove = numberOf(info_, "toMoveMb");

  placeText_ = dir.isNotEmpty() ? dir
               : loaded_        ? juce::String("Not saved yet: a project gets its audio folder with its own folder")
                                : "Looking" + ellipsis();
  place_.setTooltip(dir);
  place_.setColour(juce::Label::textColourId, dir.isEmpty() ? theme::textDim : available ? theme::text : bad());
  sizes_.setText(dir.isEmpty() ? juce::String()
                 : !available  ? juce::String("Not there now")
                               : "Audio " + formatSize(numberOf(info_, "audioMb")) + ",  exports " + formatSize(numberOf(info_, "rendersMb")) +
                                    ",  older exports " + formatSize(numberOf(info_, "historyMb")),
                 juce::dontSendNotification);
  // Asked of the disk only when clicked: a drive that sleeps would stop the window here.
  showFolder_.setEnabled(dir.isNotEmpty() && available);

  std::vector<TextBlock::Paragraph> pending;
  if (moving) {
    progress_ = moving->fraction;
    pending.push_back({"Moving this project's audio, " + juce::String(static_cast<int>(moving->fraction * 100.0)) + "%" +
                           (moving->message.isEmpty() ? juce::String() : ": " + moving->message),
                       theme::text});
  } else if (known && available && toMove > 0) {
    pending.push_back({formatSize(toMove) + (root.isEmpty() ? " of this project are not in its own folder yet." : " of this project are not in the media folder yet."),
                       theme::solo});
  }
  const bool hasPending = !pending.empty();
  pending_.set(std::move(pending));
  pending_.setVisible(hasPending);
  progressBar_.setVisible(moving.has_value());
  move_.setVisible(hasPending && !moving);
  move_.setEnabled(!busy);

  rootText_ = !known         ? juce::String()
              : root.isEmpty() ? juce::String("None: each project keeps its audio in its own folder")
                               : root;
  root_.setTooltip(root);
  root_.setColour(juce::Label::textColourId, root.isEmpty() ? theme::textDim : available ? theme::text : bad());

  const Drive* selected = selectedDrive();
  const bool canChange = known && !busy && !fixed;
  useDrive_.setEnabled(canChange && selected != nullptr && (root.isEmpty() || !selected->inUse));
  useDrive_.setButtonText(selected == nullptr ? juce::String("Use the selected drive")
                                              : "Use " + shortenPath(folderOn(*selected), theme::font(13.0f), 200));
  useDrive_.setTooltip(selected == nullptr ? juce::String("Select a drive in the list first")
                                           : "Keep the audio and exports of every project in " + folderOn(*selected));
  choose_.setEnabled(canChange);
  inProject_.setVisible(root.isNotEmpty() && !fixed);
  inProject_.setEnabled(canChange);

  std::vector<TextBlock::Paragraph> notes = outcome_;
  if (problem_.isNotEmpty()) notes.push_back({problem_, bad()});
  if (fixed)
    notes.push_back({"The media folder comes from the environment variable MAXDAW_MEDIA_DIR, so it is not chosen here.", theme::textDim});
  for (const auto& warning : arrayIn(info_, {"warnings"})) {
    if (!warning.is_string()) continue;
    const juce::String text = toJuce(warning.get<std::string>());
    // The one that sends an agent to media.move: here it is the button above.
    if (text.contains("media.move")) continue;
    notes.push_back({text, !available ? bad() : root.isEmpty() ? theme::textDim : theme::solo});
  }
  notes_.set(std::move(notes));
  resized();
}

void MediaDialog::paint(juce::Graphics& g) {
  g.fillAll(theme::panel);
  if (pending_.isVisible()) {
    g.setColour(theme::background.withAlpha(0.6f));
    g.fillRoundedRectangle(pending_.getBounds().getUnion(move_.isVisible() ? move_.getBounds() : progressBar_.getBounds()).expanded(10, 8).toFloat(), 4.0f);
  }
}

void MediaDialog::resized() {
  auto area = getLocalBounds().reduced(kMargin, 14);
  projectCaption_.setBounds(area.removeFromTop(20));
  auto row = area.removeFromTop(kButtonHeight);
  showFolder_.setBounds(row.removeFromRight(96));
  place_.setBounds(row.withTrimmedRight(8));
  place_.setText(shortenPath(placeText_, place_.getFont(), std::max(100, place_.getWidth() - 4)), juce::dontSendNotification);
  sizes_.setBounds(area.removeFromTop(18));
  area.removeFromTop(10);

  if (pending_.isVisible()) {
    auto box = area.reduced(10, 0).withTrimmedTop(8);
    const int buttonWidth = 220;
    const int textWidth = move_.isVisible() ? box.getWidth() - buttonWidth - 16 : box.getWidth();
    const int textHeight = pending_.heightFor(textWidth);
    if (move_.isVisible()) {
      auto line = box.removeFromTop(std::max(kButtonHeight, textHeight));
      move_.setBounds(line.removeFromRight(buttonWidth).withSizeKeepingCentre(buttonWidth, kButtonHeight));
      pending_.setBounds(line.withWidth(textWidth).withSizeKeepingCentre(textWidth, textHeight));
    } else {
      pending_.setBounds(box.removeFromTop(textHeight));
      box.removeFromTop(6);
      progressBar_.setBounds(box.removeFromTop(10));
    }
    area.setTop(box.getY() + 8);
    area.removeFromTop(12);
  }

  rootCaption_.setBounds(area.removeFromTop(20));
  root_.setBounds(area.removeFromTop(24));
  root_.setText(shortenPath(rootText_, root_.getFont(), std::max(100, root_.getWidth() - 4)), juce::dontSendNotification);
  area.removeFromTop(6);

  // The notes take what they need, as long as two drives stay in sight.
  const int notesHeight = std::min(notes_.heightFor(area.getWidth()), std::max(0, area.getHeight() - 2 * kRowHeight - kButtonHeight - 24));
  notes_.setBounds(area.removeFromBottom(notesHeight));
  if (notesHeight > 0) area.removeFromBottom(10);
  auto buttons = area.removeFromBottom(kButtonHeight);
  useDrive_.setBounds(buttons.removeFromLeft(
      juce::GlyphArrangement::getStringWidthInt(theme::font(13.0f), useDrive_.getButtonText()) + 28));
  buttons.removeFromLeft(8);
  choose_.setBounds(buttons.removeFromLeft(124));
  inProject_.setBounds(buttons.removeFromRight(224));
  area.removeFromBottom(8);
  drivesList_.setBounds(area);
  repaint();
}

void MediaDialog::paintListBoxItem(int row, juce::Graphics& g, int width, int height, bool isSelected) {
  if (row < 0 || row >= getNumRows()) return;
  const Drive& drive = drives_[static_cast<std::size_t>(row)];
  if (isSelected)
    g.fillAll(theme::accent.withAlpha(0.45f));
  else if (row % 2 == 1)
    g.fillAll(theme::laneAlt);
  auto area = juce::Rectangle<int>(0, 0, width, height).reduced(12, 6);

  auto space = area.removeFromRight(190);
  const auto bar = space.removeFromBottom(8).toFloat().withTrimmedTop(1.0f);
  g.setFont(theme::font(12.0f));
  g.setColour(isSelected ? theme::text : theme::textDim);
  g.drawText(formatSize(drive.freeGb * 1024.0) + " free of " + formatSize(drive.totalGb * 1024.0), space, juce::Justification::centredRight, true);
  g.setColour(theme::background);
  g.fillRoundedRectangle(bar, 2.0f);
  if (drive.totalGb > 0) {
    const double used = juce::jlimit(0.0, 1.0, 1.0 - drive.freeGb / drive.totalGb);
    g.setColour(used > 0.95 ? theme::record : theme::accent);
    g.fillRoundedRectangle(bar.withWidth(bar.getWidth() * static_cast<float>(used)), 2.0f);
  }
  area.removeFromRight(14);

  const auto pill = [&](const juce::String& text, juce::Colour colour) {
    const int pillWidth = juce::GlyphArrangement::getStringWidthInt(theme::font(12.0f), text) + 16;
    const auto bounds = area.removeFromRight(pillWidth).withSizeKeepingCentre(pillWidth, 18).toFloat();
    g.setColour(colour.withAlpha(0.25f));
    g.fillRoundedRectangle(bounds, 9.0f);
    g.setColour(colour.brighter(0.6f));
    g.drawText(text, bounds, juce::Justification::centred, false);
    area.removeFromRight(6);
  };
  if (drive.inUse) pill("In use", theme::meterLow);
  if (drive.recommended) pill("Recommended", theme::accent);

  g.setColour(isSelected ? theme::text : theme::textDim);
  g.drawText(drive.kind, area.removeFromBottom(area.getHeight() / 2), juce::Justification::centredLeft, true);
  g.setFont(theme::font(14.0f));
  g.setColour(theme::text);
  const juce::String letter = drive.root.length() == 3 ? drive.root.substring(0, 2) : drive.root;
  g.drawText(letter + (drive.label.isEmpty() ? juce::String() : "  " + drive.label), area, juce::Justification::centredLeft, true);
}

}  // namespace maxdaw::ui
