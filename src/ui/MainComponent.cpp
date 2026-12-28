#include "ui/MainComponent.h"

#include "core/Version.h"
#include "core/util/Files.h"
#include "ui/Theme.h"
#include "ui/comments/CommentDialog.h"
#include "ui/dialogs/CommandLogDialog.h"
#include "ui/dialogs/DeviceSettingsDialog.h"
#include "ui/dialogs/MediaDialog.h"
#include "ui/dialogs/PluginBrowserDialog.h"
#include "ui/dialogs/RenderDialog.h"
#include "ui/dialogs/SaveInstrumentDialog.h"
#include "ui/dialogs/VersionsDialog.h"
#include "ui/util/UiText.h"

namespace maxdaw::ui {

namespace {

constexpr int kMenuHeight = 24;
constexpr int kStatusHeight = 22;
constexpr int kMinLowerHeight = 150;
constexpr int kMinArrangeHeight = 150;
constexpr int kIdentityMs = 400;
constexpr const char* kSoundsMissing = "Some sounds are missing";

enum CommandIds : juce::CommandID {
  cmdNew = 0x1000,
  cmdOpen,
  cmdSave,
  cmdSaveAs,
  cmdRender,
  cmdImportMidi,
  cmdImportAudio,
  cmdReload,
  cmdQuit,
  cmdUndo,
  cmdRedo,
  cmdCut,
  cmdCopy,
  cmdPaste,
  cmdDelete,
  cmdDuplicate,
  cmdSelectAll,
  cmdSplit,
  cmdAddTrack,
  cmdRemoveTrack,
  cmdDuplicateTrack,
  cmdMuteTrack,
  cmdToggleMixer,
  cmdTogglePianoRoll,
  cmdZoomIn,
  cmdZoomOut,
  cmdZoomFit,
  cmdTracksTaller,
  cmdTracksShorter,
  cmdPlayStop,
  cmdRecord,
  cmdHome,
  cmdLoop,
  cmdMetronome,
  cmdDeviceSettings,
  cmdPluginBrowser,
  cmdAbout,
  cmdCommandLog,
  cmdCommentSelection,
  cmdToggleComments,
  cmdShowResolved,
  cmdLive,
  cmdClearTimeSelection,
  cmdYourName,
  cmdSaveVersion,
  cmdVersions,
  cmdMediaFolder,
  cmdShowProjectFolder,
  cmdShowExportsFolder,
};

const juce::CommandID kAllCommands[] = {
    cmdNew,         cmdOpen,       cmdSave,           cmdSaveAs,        cmdRender,          cmdImportMidi, cmdImportAudio,
    cmdReload,      cmdQuit,       cmdUndo,           cmdRedo,          cmdCut,             cmdCopy,       cmdPaste,
    cmdDelete,      cmdDuplicate,  cmdSelectAll,      cmdSplit,         cmdAddTrack,        cmdRemoveTrack, cmdDuplicateTrack,
    cmdMuteTrack,   cmdToggleMixer, cmdTogglePianoRoll, cmdZoomIn,       cmdZoomOut,         cmdZoomFit,    cmdTracksTaller,
    cmdTracksShorter, cmdPlayStop, cmdRecord,         cmdHome,          cmdLoop,            cmdMetronome,  cmdDeviceSettings,
    cmdPluginBrowser, cmdAbout,    cmdCommandLog,     cmdCommentSelection, cmdToggleComments, cmdShowResolved, cmdLive,
    cmdClearTimeSelection, cmdYourName, cmdSaveVersion, cmdVersions, cmdMediaFolder, cmdShowProjectFolder, cmdShowExportsFolder,
};

bool isClipEditCommand(juce::CommandID id) {
  return id == cmdCut || id == cmdCopy || id == cmdPaste || id == cmdDelete || id == cmdDuplicate || id == cmdSelectAll ||
         id == cmdSplit;
}

// The names of files, one per line, as many as fit in a message.
juce::String fileList(const json& paths) {
  constexpr std::size_t kMaxNamed = 8;
  juce::StringArray lines;
  for (std::size_t i = 0; i < paths.size() && i < kMaxNamed; ++i)
    if (paths[i].is_string()) lines.add(toJuce(paths[i].get<std::string>()));
  if (paths.size() > kMaxNamed) lines.add("and " + juce::String(static_cast<int>(paths.size() - kMaxNamed)) + " more");
  return lines.joinIntoString("\n");
}

// What a result says is wrong ("problems", "warnings"), one after the other.
juce::String joined(const json& result, const char* key, const char* separator) {
  juce::StringArray lines;
  for (const auto& line : result.value(key, json::array()))
    if (line.is_string()) lines.add(toJuce(line.get<std::string>()));
  return lines.joinIntoString(separator);
}

// What the project in a folder is called.
juce::String nameOfProjectIn(const juce::String& folder) {
  juce::String name;
  try {
    name = textOf(json::parse(files::readText(files::fromUtf8(toStd(folder)) / kProjectFileName), nullptr, /*allow_exceptions=*/false), "name");
  } catch (const CommandError&) {
  }
  return name.isEmpty() ? juce::File(folder).getFileName() : name;
}

juce::String idList(const std::vector<std::string>& ids) {
  juce::String text;
  for (std::size_t i = 0; i < ids.size() && i < 3; ++i) text += (i == 0 ? "" : ", ") + toJuce(ids[i]);
  if (ids.size() > 3) text += ", ...";
  return text;
}

}  // namespace

MainComponent::MainComponent(const UiContext& context)
    : context_(context),
      runner_(context),
      monitor_(context, state_),
      catalog_(context, runner_),
      shell_{context, runner_, state_, monitor_, catalog_, peaks_, clipboard_, settings_, {}, {}, {}, {}, {}, {}},
      menuBar_(this),
      transport_(shell_),
      arrange_(shell_),
      lower_(shell_),
      status_(shell_),
      export_(shell_) {
  juce::LookAndFeel::setDefaultLookAndFeel(&lookAndFeel_);
  setLookAndFeel(&lookAndFeel_);
  setOpaque(true);
  setWantsKeyboardFocus(true);

  shell_.saveInstrumentAs = [this](const std::string& slotId) {
    tools_.erase("instrument");
    openTool("instrument", "Save instrument to library", false, [this, slotId] {
      auto dialog = std::make_unique<SaveInstrumentDialog>(shell_, slotId);
      dialog->onSaved = [this] { closeTool("instrument"); };
      return dialog;
    });
  };
  shell_.browsePlugins = [this](const std::string& trackId) {
    if (!trackId.empty()) state_.selectTrack(trackId);
    commandManager_.invokeDirectly(cmdPluginBrowser, true);
  };
  shell_.newComment = [this](const CommentDraft& draft) { openCommentDialog(draft); };
  shell_.openComment = [this](const std::string& id, juce::Component* target, juce::Rectangle<int> area) {
    openCommentPopover(id, target, area);
  };
  shell_.revealInArrange = [this](double beat, int trackIndex) { arrange_.reveal(beat, trackIndex); };
  shell_.tellFailure = [this](const juce::String& title, const juce::String& failure) { tellFailure(title, failure); };
  // Comments and undo steps made from this window carry the human's name.
  applyCallerName();

  commandManager_.registerAllCommandsForTarget(this);
  commandManager_.setFirstCommandTarget(this);
  addKeyListener(commandManager_.getKeyMappings());
  setApplicationCommandManagerToWatch(&commandManager_);

  addAndMakeVisible(menuBar_);
  addAndMakeVisible(transport_);
  addAndMakeVisible(arrange_);
  addAndMakeVisible(lower_);
  addAndMakeVisible(status_);
  lower_.onResizeDrag = [this](int delta) {
    if (!userSizedLower_) lowerHeight_ = lower_.getHeight();
    userSizedLower_ = true;
    lowerHeight_ = juce::jlimit(kMinLowerHeight, std::max(kMinLowerHeight, getHeight() - 260), lowerHeight_ + delta);
    resized();
  };
  status_.onClicked = [this] { commandManager_.invokeDirectly(cmdCommandLog, true); };
  addChildComponent(export_);
  export_.onTitleChanged = [this] {
    if (onTitleChanged) onTitleChanged();
  };
  // Within the first moments of an agent's export nothing is shown yet: now it has to be.
  runner_.onExportLock = [this] {
    juce::MessageManager::callAsync([self = juce::Component::SafePointer<MainComponent>(this)] {
      if (self != nullptr && self->export_.exportRunning()) self->export_.flash();
    });
  };
  export_.onUpChanged = [this](bool up) {
    placeTools();
    if (!up)
      for (const auto& waiting : std::exchange(afterExport_, {})) waiting();
    // Hiding the dialog that had the focus hands it to whatever window is next.
    if (auto* window = getTopLevelComponent(); up && !tools_.empty() && juce::Process::isForegroundProcess() && window->isShowing())
      window->toFront(true);
  };

  state_.setLowerPane(Pane::Mixer);
  state_.addListener(this);
  context_.session.addListener(this);
  lastUndoDepth_ = context_.session.undoLabels().size();
  refreshProjectIdentity();
  identityTimer_.startTimer(kIdentityMs);
  if (!context_.session.project().tracks.empty()) state_.selectTrack(context_.session.project().tracks.front().id);
  setSize(1600, 900);
}

MainComponent::~MainComponent() {
  question_.deleteAndZero();
  closeCommentPopover();
  tools_.clear();
  context_.session.removeListener(this);
  state_.removeListener(this);
  setApplicationCommandManagerToWatch(nullptr);
  removeKeyListener(commandManager_.getKeyMappings());
  setLookAndFeel(nullptr);
  juce::LookAndFeel::setDefaultLookAndFeel(nullptr);
}

juce::String MainComponent::windowTitle() const {
  const juce::String exporting = export_.titlePrefix();
  juce::String title = (exporting.isEmpty() ? juce::String("MaxDaw - ") : exporting) + toJuce(context_.session.project().name);
  if (context_.session.isDirty()) title += " *";
  return title;
}

void MainComponent::paint(juce::Graphics& g) { g.fillAll(theme::background); }

void MainComponent::resized() {
  auto area = getLocalBounds();
  export_.setBounds(area);
  menuBar_.setBounds(area.removeFromTop(kMenuHeight));
  transport_.setBounds(area.removeFromTop(theme::transportHeight));
  status_.setBounds(area.removeFromBottom(kStatusHeight));
  const bool showLower = state_.lowerPane() != Pane::None;
  lower_.setVisible(showLower);
  if (showLower) {
    // The arrange view keeps at least 55% of the height until the user drags the divider.
    const int preferred = userSizedLower_ ? lowerHeight_ : std::min(lowerHeight_, area.getHeight() * 45 / 100);
    const int height = juce::jlimit(std::min(kMinLowerHeight, area.getHeight() / 2),
                                    std::max(kMinLowerHeight, area.getHeight() - kMinArrangeHeight), preferred);
    lower_.setBounds(area.removeFromBottom(std::min(height, area.getHeight())));
  }
  arrange_.setBounds(area);
}

// --- what changed, and who changed it -------------------------------------------------

void MainComponent::projectChanged(const ChangeSet& changes, const Project& before) {
  state_.prune(context_.session.project());
  if (changes.reset) {
    // Another project: a comment thread or a half-written comment belongs to the old one.
    closeCommentPopover();
    if (tools_.count("comment") != 0) closeTool("comment");
  }
  // Nothing was edited: the audio files are somewhere else (media.set, media.move), or it
  // was asked to look for them again.
  const bool filesMoved = !changes.reset && &before == &context_.session.project();
  if (changes.reset || filesMoved) peaks_.retryFailed();
  // A change is the agent's when it arrives through the RPC server while the window
  // is not running a command itself. The window's own background commands reach the
  // session the same way, but do only this much: version.restore opens the project
  // again, media.set and media.move change where its files are. They do not hide what
  // an agent does meanwhile.
  // Without the hook from the host, anything the window did not start counts.
  const bool own = (changes.reset && runner_.work("version.restore")) ||
                   (filesMoved && (runner_.work("media.set") || runner_.work("media.move")));
  const bool remote = !own && (context_.remoteCommandRunning ? context_.remoteCommandRunning() && !runner_.isRunning()
                                                             : !(runner_.isRunning() || runner_.hasActiveWorker()));
  if (changes.reset) {
    soundsToTell_ = !own;  // the Versions dialog says it with the rest
    reopenedByAgent_ = remote && context_.session.directory() == shownDirectory_;
  }
  if (remote && filesMoved) {
    runner_.report("this project's audio is now kept in " + toJuce(files::toUtf8(context_.session.mediaDirectory())), false, true);
  } else if (remote) {
    if (changes.comments && !changes.reset) announceCommentActivity(before);
    // A comment-only change has no undo step to name.
    // Neither has the name it takes from its folder (Session::nameProject).
    const std::string& name = context_.session.project().name;
    if (!changes.reset && name != before.name && context_.session.undoLabels().size() == lastUndoDepth_)
      runner_.report("the project is now called '" + toJuce(name) + "'", false, true);
    else if (changes.audible() || changes.transport)
      announceAgentChange(changes);
  }
  lastUndoDepth_ = context_.session.undoLabels().size();
  commandManager_.commandStatusChanged();
  refreshProjectIdentity();
}

void MainComponent::refreshProjectIdentity() {
  const Session& session = context_.session;
  const bool elsewhere = session.directory() != shownDirectory_;
  if (!elsewhere && session.project().name == shownName_ && session.isDirty() == shownDirty_) return;
  shownDirectory_ = session.directory();
  shownName_ = session.project().name;
  shownDirty_ = session.isDirty();
  if (elsewhere) {
    if (session.hasDirectory()) settings_.addRecentProject(files::toUtf8(session.directory()));
    menuItemsChanged();
    commandManager_.commandStatusChanged();
  }
  transport_.refreshProjectName();
  if (onTitleChanged) onTitleChanged();
}

void MainComponent::tellMissingSounds() {
  if (!soundsToTell_ || !isShowing()) return;
  soundsToTell_ = false;
  json found = json::object();
  found["warnings"] = context_.session.missingSounds();
  if (!context_.session.heldByHuman() || reopenedByAgent_)
    showAgentResult(found);
  else if (const auto missing = joined(found, "warnings", "\n\n"); missing.isNotEmpty())
    tell(juce::MessageBoxIconType::WarningIcon, kSoundsMissing, missing);
}

void MainComponent::showAgentResult(const json& result) {
  if (const auto problems = joined(result, "problems", " "); problems.isNotEmpty())
    runner_.report("saved, with a problem: " + problems, true, true);
  if (const auto missing = joined(result, "warnings", " "); missing.isNotEmpty())
    runner_.report("sounds are missing: " + missing, true, true);
}

void MainComponent::announceCommentActivity(const Project& before) {
  int relevant = 0;
  const auto lines = describeCommentActivity(before, context_.session.project(), relevant);
  for (const auto& line : lines) runner_.report(line, false, true);
  if (relevant > 0) lower_.flagCommentActivity();
}

void MainComponent::announceAgentChange(const ChangeSet& changes) {
  const Session& session = context_.session;
  const auto labels = session.undoLabels();
  juce::String label;
  if (changes.reset)
    label = "opened project '" + toJuce(session.project().name) + "'";
  else if (labels.size() < lastUndoDepth_)
    label = "undo";
  else if (!labels.empty())
    label = toJuce(labels.front());
  else
    label = "edit";
  juce::String touched;
  if (!changes.reset) {
    if (!changes.clips.empty()) touched = idList(changes.clips);
    if (!changes.tracks.empty()) touched += (touched.isEmpty() ? "" : ", ") + idList(changes.tracks);
  }
  if (touched.isNotEmpty()) label += "  (" + touched + ")";
  runner_.report(label, false, true);
}

void MainComponent::selectionChanged() { commandManager_.commandStatusChanged(); }

void MainComponent::lowerPaneChanged() {
  resized();
  commandManager_.commandStatusChanged();
}

bool MainComponent::focusIsInPianoRoll() const {
  juce::Component* piano = const_cast<LowerPane&>(lower_).pianoRoll();
  juce::Component* focused = juce::Component::getCurrentlyFocusedComponent();
  return piano != nullptr && focused != nullptr && piano->isShowing() && (focused == piano || piano->isParentOf(focused));
}

juce::Component* MainComponent::screenshotTarget(const std::string& target, const std::string& clipId) {
  if (target == "window") {
    export_.refresh();
    refreshProjectIdentity();
    return this;
  }
  if (target == "arrange") return &arrange_;
  if (target == "mixer") {
    state_.setLowerPane(Pane::Mixer);
    return &lower_.mixer();
  }
  if (target == "pianoroll") {
    if (!clipId.empty())
      state_.openClipInPianoRoll(clipId);
    else
      state_.setLowerPane(Pane::PianoRoll);
    return lower_.pianoRoll();
  }
  if (target == "comments") {
    state_.setLowerPane(Pane::Comments);
    return &lower_.comments();
  }
  if (target == "dialog") {
    const auto open = tools_.find(lastTool_);
    if (open == tools_.end()) return nullptr;
    return open->second->getContentComponent();
  }
  return nullptr;
}

std::pair<int, int> MainComponent::frameArrange(std::optional<std::pair<double, double>> range) {
  if (range)
    arrange_.showRange(range->first, range->second);
  else
    arrange_.zoomToFit();
  arrange_.fitTrackHeights();
  return arrange_.rowsInView();
}

bool MainComponent::showComment(const std::string& commentId, bool openThread) {
  if (context_.session.project().findComment(commentId) == nullptr) return false;
  if (!openThread) return actions::revealComment(shell_, commentId);
  actions::openComment(shell_, commentId, nullptr, {});
  return true;
}

void MainComponent::setTimeSelection(double start, double end, std::vector<std::string> tracks) {
  TimeSelection selection;
  selection.start = start;
  selection.end = end;
  selection.tracks = std::move(tracks);
  state_.setTimeSelection(std::move(selection));
  arrange_.reveal(start, -1);
}

void MainComponent::clearTimeSelection() { state_.clearTimeSelection(); }

void MainComponent::composeComment() { openCommentDialog(draftFromSelection(shell_)); }

// --- comments ---------------------------------------------------------------------------

void MainComponent::applyCallerName() {
  context_.commands.setCaller(CallerInfo{"human", settings_.userName()});
}

void MainComponent::askUserName() {
  auto* window = new juce::AlertWindow(
      "Your name",
      "The name your comments and replies are signed with. Agents see it in comment.list and reply to it.\n"
      "Leave it empty to use the computer's user name (" +
          toJuce(UiSettings::defaultUserName()) + ").",
      juce::MessageBoxIconType::NoIcon, this);
  window->addTextEditor("name", toJuce(settings_.userName()));
  window->addButton("Save", 1, juce::KeyPress(juce::KeyPress::returnKey));
  window->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
  juce::Component::SafePointer<MainComponent> self(this);
  window->enterModalState(true, juce::ModalCallbackFunction::create([self, window](int choice) {
                            if (self == nullptr || choice != 1) return;
                            self->settings_.setUserName(toStd(window->getTextEditorContents("name").trim()));
                            self->applyCallerName();
                            self->runner_.report("Comments from this window are now signed " +
                                                 toJuce(self->settings_.userName()));
                          }),
                          true);
}

void MainComponent::openCommentDialog(const CommentDraft& draft) {
  if (!runner_.has("comment.add")) {
    runner_.report("Comments are not available in this build (no comment.add command)", true);
    return;
  }
  closeCommentPopover();
  // A new request replaces a dialog left open for another place.
  tools_.erase("comment");
  openTool("comment", "New comment", false, [this, draft] {
    auto dialog = std::make_unique<CommentDialog>(shell_, draft);
    dialog->onClose = [this] { closeTool("comment"); };
    return dialog;
  });
}

void MainComponent::closeCommentPopover() {
  ++popoverGeneration_;
  if (popoverBox_ != nullptr && popoverBox_->isCurrentlyModal(false)) popoverBox_->exitModalState(0);
  popoverBox_.reset();
  popoverContent_.reset();
}

void MainComponent::openCommentPopover(const std::string& commentId, juce::Component* target, juce::Rectangle<int> area) {
  if (context_.session.project().findComment(commentId) == nullptr) return;
  closeCommentPopover();
  juce::Rectangle<int> where;
  // Not isShowing(): ui.screenshot also works on a window nobody has shown.
  if (target != nullptr && target->isVisible() && isParentOf(target))
    where = getLocalArea(target, area.isEmpty() ? target->getLocalBounds() : area).getIntersection(getLocalBounds());
  if (where.isEmpty() && arrange_.isVisible())
    if (const auto flag = arrange_.commentArea(commentId); !flag.isEmpty()) where = getLocalArea(&arrange_, flag);
  if (where.isEmpty()) {
    // No place to point at (a comment about a whole track, a plugin or the project):
    // under the comments strip, in the middle of the arrange view.
    const auto arrange = arrange_.getBounds();
    where = {arrange.getCentreX() - 1, arrange.getY() + theme::rulerHeight + theme::commentStripHeight, 2, 2};
  }
  popoverContent_ = std::make_unique<CommentPopover>(shell_, commentId);
  popoverBox_ = std::make_unique<juce::CallOutBox>(*popoverContent_, where, this);
  popoverBox_->setVisible(true);
  // Clicking outside, Escape or the box's own buttons end the modal state; the box
  // is deleted afterwards, never from inside its own event handling.
  const int generation = ++popoverGeneration_;
  juce::Component::SafePointer<MainComponent> self(this);
  popoverBox_->enterModalState(true, juce::ModalCallbackFunction::create([self, generation](int) {
                                 juce::MessageManager::callAsync([self, generation] {
                                   if (self != nullptr && self->popoverGeneration_ == generation) self->closeCommentPopover();
                                 });
                               }),
                               false);
}

// --- commands, menu, keyboard ---------------------------------------------------------

void MainComponent::getAllCommands(juce::Array<juce::CommandID>& commands) {
  commands.addArray(kAllCommands, static_cast<int>(std::size(kAllCommands)));
}

void MainComponent::getCommandInfo(juce::CommandID id, juce::ApplicationCommandInfo& info) {
  using juce::KeyPress;
  using juce::ModifierKeys;
  const Session& session = context_.session;
  const int none = ModifierKeys::noModifiers;
  const int ctrl = ModifierKeys::commandModifier;
  const int shift = ModifierKeys::shiftModifier;
  const bool hasClips = !state_.selectedClips().empty();
  const bool hasTracks = !state_.selectedTracks().empty();

  switch (id) {
    case cmdNew:
      info.setInfo("New project", "Start an empty project", "File", 0);
      info.addDefaultKeypress('n', ctrl);
      break;
    case cmdOpen:
      info.setInfo("Open project...", "Open a project folder (or double-click \"Open in MaxDaw.exe\" in it)", "File", 0);
      info.addDefaultKeypress('o', ctrl);
      break;
    case cmdSave:
      info.setInfo("Save project", "Save the project", "File", 0);
      info.addDefaultKeypress('s', ctrl);
      break;
    case cmdSaveAs:
      info.setInfo("Save project as...", "Save the project in another folder", "File", 0);
      info.addDefaultKeypress('s', ctrl | shift);
      break;
    case cmdSaveVersion:
      info.setInfo("Save version...", "Keep the project as it is now, to come back to it later", "File", 0);
      info.addDefaultKeypress('s', ctrl | ModifierKeys::altModifier);
      break;
    case cmdVersions:
      info.setInfo("Versions...", "The versions of this project, and going back to one", "File", 0);
      break;
    case cmdMediaFolder:
      info.setInfo("Media folder...", "Where audio and exports are kept, and which drives have room", "File", 0);
      break;
    case cmdShowProjectFolder:
      info.setInfo("Show project folder", "Open the project's folder in Explorer", "File", 0);
      info.setActive(session.hasDirectory());
      break;
    case cmdShowExportsFolder:
      info.setInfo("Show exports folder", "Open the folder with this project's exported audio in Explorer", "File", 0);
      info.setActive(session.hasDirectory());
      break;
    case cmdRender:
      info.setInfo("Export audio...", "Write the song to an audio file", "File", 0);
      info.addDefaultKeypress('r', ctrl | ModifierKeys::altModifier);
      break;
    case cmdImportMidi:
      info.setInfo("Import MIDI file...", "Import a .mid file as new tracks", "File", 0);
      break;
    case cmdImportAudio:
      info.setInfo("Import audio file...", "Import an audio file at the cursor", "File", 0);
      break;
    case cmdReload:
      info.setInfo("Reload from disk", "Re-read project.json after it was edited by hand", "File", 0);
      info.addDefaultKeypress(KeyPress::F5Key, none);
      info.setActive(session.hasDirectory());
      break;
    case cmdQuit:
      info.setInfo("Quit", "Close MaxDaw and its host", "File", 0);
      info.addDefaultKeypress('q', ctrl);
      break;
    case cmdUndo: {
      const auto labels = session.undoLabels();
      info.setInfo(labels.empty() ? juce::String("Undo") : "Undo " + toJuce(labels.front()), "Undo the last edit", "Edit", 0);
      info.addDefaultKeypress('z', ctrl);
      info.setActive(session.canUndo());
      break;
    }
    case cmdRedo: {
      const auto labels = session.redoLabels();
      info.setInfo(labels.empty() ? juce::String("Redo") : "Redo " + toJuce(labels.front()), "Redo the edit that was undone", "Edit", 0);
      info.addDefaultKeypress('z', ctrl | shift);
      info.addDefaultKeypress('y', ctrl);
      info.setActive(session.canRedo());
      break;
    }
    case cmdCut:
      info.setInfo("Cut", "Cut the selected clips", "Edit", 0);
      info.addDefaultKeypress('x', ctrl);
      info.setActive(hasClips);
      break;
    case cmdCopy:
      info.setInfo("Copy", "Copy the selected clips", "Edit", 0);
      info.addDefaultKeypress('c', ctrl);
      info.setActive(hasClips);
      break;
    case cmdPaste:
      info.setInfo("Paste", "Paste clips at the cursor, on the selected track", "Edit", 0);
      info.addDefaultKeypress('v', ctrl);
      info.setActive(!clipboard_.empty());
      break;
    case cmdDelete:
      info.setInfo("Delete", "Delete the selected clips (or tracks)", "Edit", 0);
      info.addDefaultKeypress(KeyPress::deleteKey, none);
      info.addDefaultKeypress(KeyPress::backspaceKey, none);
      info.setActive(hasClips || hasTracks);
      break;
    case cmdDuplicate:
      info.setInfo("Duplicate", "Duplicate the selected clips (or tracks)", "Edit", 0);
      info.addDefaultKeypress('d', ctrl);
      info.setActive(hasClips || hasTracks);
      break;
    case cmdSelectAll:
      info.setInfo("Select all clips", "Select every clip", "Edit", 0);
      info.addDefaultKeypress('a', ctrl);
      break;
    case cmdSplit:
      info.setInfo("Split at cursor", "Split the clips under the cursor", "Edit", 0);
      info.addDefaultKeypress('s', none);
      break;
    case cmdAddTrack:
      info.setInfo("Add track", "Add a track", "Track", 0);
      info.addDefaultKeypress('t', ctrl);
      break;
    case cmdRemoveTrack:
      info.setInfo("Remove selected tracks", "Remove the selected tracks and their clips", "Track", 0);
      info.setActive(hasTracks);
      break;
    case cmdDuplicateTrack:
      info.setInfo("Duplicate selected tracks", "Copy the selected tracks with clips and plugins", "Track", 0);
      info.setActive(hasTracks);
      break;
    case cmdMuteTrack:
      info.setInfo("Mute / unmute selected tracks", "Toggle mute", "Track", 0);
      info.addDefaultKeypress('m', none);
      info.setActive(hasTracks);
      break;
    case cmdToggleMixer:
      info.setInfo("Mixer", "Show or hide the mixer", "View", 0);
      info.addDefaultKeypress('m', ctrl);
      info.setTicked(state_.lowerPane() == Pane::Mixer);
      break;
    case cmdTogglePianoRoll:
      info.setInfo("Piano roll", "Show or hide the piano roll", "View", 0);
      info.addDefaultKeypress('e', ctrl);
      info.setTicked(state_.lowerPane() == Pane::PianoRoll);
      break;
    case cmdLive:
      info.setInfo("Follow the agents (MaxDaw Live)", "Open the window that shows what the agents do, plays it and lets you talk to them", "View", 0);
      break;
    case cmdZoomIn:
      info.setInfo("Zoom in", "Zoom the timeline in", "View", 0);
      info.addDefaultKeypress('=', none);
      info.addDefaultKeypress('+', none);
      info.addDefaultKeypress('+', shift);
      info.addDefaultKeypress('=', shift);
      info.addDefaultKeypress(KeyPress::numberPadAdd, none);
      break;
    case cmdZoomOut:
      info.setInfo("Zoom out", "Zoom the timeline out", "View", 0);
      info.addDefaultKeypress('-', none);
      info.addDefaultKeypress(KeyPress::numberPadSubtract, none);
      break;
    case cmdZoomFit:
      info.setInfo("Zoom to fit project", "Show the whole project", "View", 0);
      info.addDefaultKeypress('f', none);
      break;
    case cmdTracksTaller:
      info.setInfo("Taller tracks", "Increase the track height", "View", 0);
      info.addDefaultKeypress(KeyPress::pageUpKey, none);
      break;
    case cmdTracksShorter:
      info.setInfo("Shorter tracks", "Decrease the track height", "View", 0);
      info.addDefaultKeypress(KeyPress::pageDownKey, none);
      break;
    case cmdPlayStop:
      info.setInfo("Play / stop", "Start or stop playback", "Transport", 0);
      info.addDefaultKeypress(KeyPress::spaceKey, none);
      break;
    case cmdRecord:
      info.setInfo("Record", "Record into the armed tracks", "Transport", 0);
      info.addDefaultKeypress('r', ctrl);
      info.addDefaultKeypress('r', none);
      break;
    case cmdHome:
      info.setInfo("Go to start", "Move the cursor to the start of the project", "Transport", 0);
      info.addDefaultKeypress(KeyPress::homeKey, none);
      break;
    case cmdLoop:
      info.setInfo("Loop", "Toggle loop playback", "Transport", 0);
      info.addDefaultKeypress('l', none);
      info.setTicked(session.project().loop.enabled);
      break;
    case cmdMetronome:
      info.setInfo("Metronome", "Toggle the metronome", "Transport", 0);
      info.addDefaultKeypress('c', none);
      break;
    case cmdDeviceSettings:
      info.setInfo("Audio / MIDI devices...", "Choose the audio device and the MIDI inputs", "Options", 0);
      info.addDefaultKeypress('p', ctrl);
      break;
    case cmdPluginBrowser:
      info.setInfo("Plugin browser / scan...", "Browse plugins and scan for new ones", "Options", 0);
      info.addDefaultKeypress('b', ctrl);
      break;
    case cmdAbout:
      info.setInfo("About MaxDaw", "Version information", "Help", 0);
      break;
    case cmdCommandLog:
      info.setInfo("Command log", "Commands run by the window and changes made by agents", "Help", 0);
      info.addDefaultKeypress(KeyPress::F1Key, none);
      break;
    case cmdCommentSelection: {
      const TimeSelection& selection = state_.timeSelection();
      info.setInfo(selection.empty() ? juce::String("Add comment...")
                                     : "Add comment on " + rangeLabel(session.project(), selection.start, selection.end) + "...",
                   "Leave a request or a note at this exact place: the time selection, the selected clip or track",
                   "Edit", 0);
      info.addDefaultKeypress('m', ctrl | ModifierKeys::altModifier);
      info.setActive(runner_.has("comment.add"));
      break;
    }
    case cmdClearTimeSelection:
      info.setInfo("Clear time selection", "Remove the highlighted range", "Edit", 0);
      info.setActive(!state_.timeSelection().empty());
      break;
    case cmdToggleComments:
      info.setInfo("Comments", "Show or hide the list of comments", "View", 0);
      info.addDefaultKeypress('c', ctrl | shift);
      info.setTicked(state_.lowerPane() == Pane::Comments);
      break;
    case cmdShowResolved:
      info.setInfo("Show resolved comments", "Also draw resolved comments (grey) in the arrange view", "View", 0);
      info.setTicked(state_.showResolvedComments());
      break;
    case cmdYourName:
      info.setInfo("Your name (" + toJuce(settings_.userName()) + ")...", "The name your comments are signed with", "Options", 0);
      break;
    default:
      break;
  }
}

bool MainComponent::perform(const InvocationInfo& info) {
  if (export_.isUp()) {
    export_.flash();
    return true;
  }
  // The piano roll edits notes with the same keys; while it has the focus, the
  // arrange view's clip commands stay out of its way.
  if (isClipEditCommand(info.commandID) && info.invocationMethod == InvocationInfo::fromKeyPress && focusIsInPianoRoll())
    return true;

  switch (info.commandID) {
    case cmdNew: newProject(); break;
    case cmdOpen: openProject(); break;
    case cmdSave: saveProject(); break;
    case cmdSaveAs: saveProjectAs(); break;
    case cmdRender:
      openTool("render", "Export audio", true, [this] { return std::make_unique<RenderDialog>(shell_); });
      break;
    case cmdSaveVersion: openVersions(true); break;
    case cmdVersions: openVersions(false); break;
    case cmdMediaFolder:
      openTool("media", "Media folder", true, [this] { return std::make_unique<MediaDialog>(shell_); });
      break;
    case cmdShowProjectFolder: showFolder(context_.session.directory(), "It may be on a drive that is not connected."); break;
    case cmdShowExportsFolder:
      showFolder(context_.session.mediaDirectory() / Session::kRendersDir, "It is created with the first export (File > Export audio...).");
      break;
    case cmdImportMidi: importMidi(); break;
    case cmdImportAudio: importAudio(); break;
    case cmdReload:
      // Comments are outside undo: what the file does not have would be gone for good.
      confirmDiscard("reloading from disk", [this] { reloadProject(); });
      break;
    case cmdQuit: quit(); break;
    case cmdUndo: runner_.run("project.undo"); break;
    case cmdRedo: runner_.run("project.redo"); break;
    case cmdCut: actions::cutSelection(shell_); break;
    case cmdCopy: actions::copySelection(shell_); break;
    case cmdPaste: actions::paste(shell_); break;
    case cmdDelete: actions::deleteSelection(shell_); break;
    case cmdDuplicate: actions::duplicateSelection(shell_); break;
    case cmdSelectAll: actions::selectAllClips(shell_); break;
    case cmdSplit: actions::splitAtCursor(shell_); break;
    case cmdAddTrack: {
      const auto added = runner_.run("track.add");
      if (added && added->contains("id")) state_.selectTrack(added->at("id").get<std::string>());
      break;
    }
    case cmdRemoveTrack: actions::removeSelectedTracks(shell_); break;
    case cmdDuplicateTrack: actions::duplicateSelectedTracks(shell_); break;
    case cmdMuteTrack: actions::toggleMuteSelectedTracks(shell_); break;
    case cmdToggleMixer: state_.setLowerPane(state_.lowerPane() == Pane::Mixer ? Pane::None : Pane::Mixer); break;
    case cmdTogglePianoRoll:
      state_.setLowerPane(state_.lowerPane() == Pane::PianoRoll ? Pane::None : Pane::PianoRoll);
      break;
    case cmdZoomIn: arrange_.zoomHorizontally(1.25); break;
    case cmdZoomOut: arrange_.zoomHorizontally(0.8); break;
    case cmdZoomFit: arrange_.zoomToFit(); break;
    case cmdTracksTaller: arrange_.zoomVertically(12); break;
    case cmdTracksShorter: arrange_.zoomVertically(-12); break;
    case cmdPlayStop: transport_.togglePlay(); break;
    case cmdRecord: transport_.record(); break;
    case cmdHome: transport_.goHome(); break;
    case cmdLoop: transport_.toggleLoop(); break;
    case cmdMetronome: transport_.toggleMetronome(); break;
    case cmdDeviceSettings:
      openTool("devices", "Audio / MIDI devices", false, [this] { return std::make_unique<DeviceSettingsDialog>(shell_); });
      break;
    case cmdPluginBrowser:
      openTool("plugins", "Plugin browser", true, [this] { return std::make_unique<PluginBrowserDialog>(shell_); });
      break;
    case cmdAbout: showAbout(); break;
    case cmdCommandLog:
      openTool("log", "Command log", true, [this] { return std::make_unique<CommandLogDialog>(shell_); });
      break;
    case cmdCommentSelection: composeComment(); break;
    case cmdClearTimeSelection: state_.clearTimeSelection(); break;
    case cmdToggleComments:
      state_.setLowerPane(state_.lowerPane() == Pane::Comments ? Pane::None : Pane::Comments);
      break;
    case cmdLive:
      // It waits for a window that is busy, or still closing.
      runner_.runAsync("live.show", json::object(), [this](std::optional<json> shown, const juce::String&) {
        if (shown && shown->contains("note")) tell(juce::MessageBoxIconType::InfoIcon, "MaxDaw Live", toJuce(shown->at("note").get<std::string>()));
      });
      break;
    case cmdShowResolved: state_.setShowResolvedComments(!state_.showResolvedComments()); break;
    case cmdYourName: askUserName(); break;
    default: return false;
  }
  return true;
}

juce::StringArray MainComponent::getMenuBarNames() { return {"File", "Edit", "Track", "View", "Transport", "Options", "Help"}; }

juce::PopupMenu MainComponent::getMenuForIndex(int, const juce::String& name) {
  juce::PopupMenu menu;
  juce::ApplicationCommandManager* commands = &commandManager_;
  const auto add = [&](std::initializer_list<juce::CommandID> ids) {
    for (const auto id : ids) {
      if (id == 0)
        menu.addSeparator();
      else
        menu.addCommandItem(commands, id);
    }
  };
  if (name == "File") {
    add({cmdNew, cmdOpen});
    juce::PopupMenu recent;
    for (const auto& directory : settings_.recentProjects())
      recent.addItem(toJuce(directory), [this, directory] {
        confirmDiscard("opening another project", [this, directory] { openProjectDirectory(directory); });
      });
    if (settings_.recentProjects().empty()) {
      recent.addItem("(none yet)", false, false, [] {});
    } else {
      recent.addSeparator();
      recent.addItem("Clear this list", [this] {
        settings_.clearRecentProjects();
        menuItemsChanged();
      });
    }
    menu.addSubMenu("Open recent", recent);
    add({0, cmdSave, cmdSaveAs, cmdReload, 0, cmdSaveVersion, cmdVersions, 0, cmdImportMidi, cmdImportAudio, cmdRender, 0, cmdMediaFolder,
         cmdShowProjectFolder, cmdShowExportsFolder, 0, cmdQuit});
  } else if (name == "Edit") {
    add({cmdUndo, cmdRedo, 0, cmdCut, cmdCopy, cmdPaste, cmdDelete, cmdDuplicate, 0, cmdSplit, cmdSelectAll, 0,
         cmdCommentSelection, cmdClearTimeSelection});
  } else if (name == "Track") {
    add({cmdAddTrack, cmdDuplicateTrack, cmdRemoveTrack, 0, cmdMuteTrack});
  } else if (name == "View") {
    add({cmdToggleMixer, cmdTogglePianoRoll, cmdToggleComments, 0, cmdShowResolved, 0, cmdLive, 0, cmdZoomIn, cmdZoomOut, cmdZoomFit, 0,
         cmdTracksTaller, cmdTracksShorter});
  } else if (name == "Transport") {
    add({cmdPlayStop, cmdRecord, cmdHome, 0, cmdLoop, cmdMetronome});
  } else if (name == "Options") {
    add({cmdDeviceSettings, cmdPluginBrowser, 0, cmdYourName});
  } else if (name == "Help") {
    add({cmdCommandLog, cmdAbout});
  }
  return menu;
}

// --- file operations ------------------------------------------------------------------

void MainComponent::ask(const juce::String& title, const juce::String& text, const std::vector<Answer>& answers) {
  if (question_ != nullptr && question_->isCurrentlyModal(false)) {
    if (questionText_ == text) {
      question_->toFront(true);
      return;
    }
    question_->exitModalState(0);
  }
  auto* window = new juce::AlertWindow(title, text, juce::MessageBoxIconType::QuestionIcon, this);
  for (std::size_t i = 0; i < answers.size(); ++i) window->addButton(answers[i].text, static_cast<int>(i) + 1, answers[i].key);
  question_ = window;
  questionText_ = text;
  juce::Component::SafePointer<MainComponent> self(this);
  window->enterModalState(true, juce::ModalCallbackFunction::create([self, answers](int choice) {
                            if (self == nullptr || choice < 1 || choice > static_cast<int>(answers.size())) return;
                            if (const auto& then = answers[static_cast<std::size_t>(choice) - 1].then) then();
                          }),
                          true);
}

void MainComponent::tell(juce::MessageBoxIconType icon, const juce::String& title, const juce::String& text, std::function<void()> then) {
  if (export_.isVisible()) {
    afterExport_.push_back([this, icon, title, text, then] { tell(icon, title, text, then); });
    return;
  }
  juce::Component::SafePointer<MainComponent> self(this);
  juce::AlertWindow::showMessageBoxAsync(icon, title, text, "OK", this, juce::ModalCallbackFunction::create([self, then](int) {
                                           if (self != nullptr && then) then();
                                         }));
}

void MainComponent::tellFailure(const juce::String& title, const juce::String& failure) {
  // The card first, if it is not there yet: then this is read when it has gone.
  if (CommandRunner::isExportLock(failure) && export_.exportRunning()) export_.flash();
  tell(juce::MessageBoxIconType::WarningIcon, title, CommandRunner::plainFailure(failure));
}

void MainComponent::choose(const juce::String& title, const juce::File& start, const juce::String& pattern,
                           std::function<void(const juce::File&)> chosen) {
  const auto answered = [self = juce::Component::SafePointer<MainComponent>(this), chosen = std::move(chosen)](const juce::File& file) {
    if (self != nullptr && file != juce::File()) chosen(file);
  };
  if (chooserForTests) {
    chooserForTests(title, answered);
    return;
  }
  chooser_ = std::make_unique<juce::FileChooser>(title, start, pattern);
  chooser_->launchAsync(juce::FileBrowserComponent::openMode | (pattern.isEmpty() ? juce::FileBrowserComponent::canSelectDirectories
                                                                                  : juce::FileBrowserComponent::canSelectFiles),
                        [answered](const juce::FileChooser& chooser) { answered(chooser.getResult()); });
}

juce::File MainComponent::folderOfProjects() const {
  if (!context_.session.hasDirectory()) return juce::File::getSpecialLocation(juce::File::userMusicDirectory);
  return juce::File(toJuce(files::toUtf8(context_.session.directory()))).getParentDirectory();
}

void MainComponent::confirmDiscard(const juce::String& action, std::function<void()> proceed, const juce::String& without,
                                   const juce::String& more) {
  if (!hasUnsavedChanges()) {
    proceed();
    return;
  }
  ask("Unsaved changes",
      "'" + toJuce(context_.session.project().name) + "' has unsaved changes.\nSave them before " + action + "?" +
          (more.isEmpty() ? juce::String() : "\n\n" + more),
      {{"Save", [this, proceed] { saveProject(proceed); }, juce::KeyPress(juce::KeyPress::returnKey)},
       {without, proceed, {}},
       {"Cancel", {}, juce::KeyPress(juce::KeyPress::escapeKey)}});
}

void MainComponent::newProject() {
  confirmDiscard("starting a new project", [this] {
    juce::String failure;
    if (!runner_.run("project.new", json{{"discard", true}}, failure)) tellFailure("No new project was started", failure);
  });
}

void MainComponent::reloadProject() {
  juce::String failure;
  const auto reloaded = runner_.run("project.reload", json::object(), failure);
  if (!reloaded)
    tellFailure("The project was not reloaded", failure);
  else if (const auto missing = joined(*reloaded, "warnings", "\n\n"); missing.isNotEmpty())
    tell(juce::MessageBoxIconType::WarningIcon, kSoundsMissing, missing);
}

void MainComponent::openProjectDirectory(const std::string& directory) {
  juce::String failure;
  const auto opened = runner_.run("project.open", json{{"dir", directory}, {"discard", true}}, failure);
  if (!opened) {
    // The hint of this one is for who types commands.
    if (failure.startsWith(errc::notFound))
      tell(juce::MessageBoxIconType::WarningIcon, "The project was not opened",
           CommandRunner::plainFailure(failure).upToFirstOccurrenceOf("\n", false, false) +
               "\nThe folder of a project has \"Open in MaxDaw.exe\" and project.json in it.");
    else
      tellFailure("The project was not opened", failure);
    return;
  }
  soundsToTell_ = false;  // said here, with the rest
  juce::String text = joined(*opened, "warnings", "\n\n");
  const bool elsewhere = opened->contains("alsoOpenIn");
  if (elsewhere)
    text = "'" + textOf(*opened, "name") + "' is also open in another MaxDaw on this computer. What one of them saves, the other does "
           "not see: close it in one of them." + (text.isEmpty() ? juce::String() : "\n\n" + text);
  if (text.isNotEmpty())
    tell(juce::MessageBoxIconType::WarningIcon, elsewhere ? "Open in another MaxDaw too" : kSoundsMissing, text);
}

void MainComponent::openVersions(bool writeMessage) {
  openTool("versions", "Versions", true, [this] {
    auto dialog = std::make_unique<VersionsDialog>(shell_);
    dialog->saveProject = [this](std::function<void()> then) { saveProject(std::move(then)); };
    return dialog;
  });
  if (auto* dialog = dynamic_cast<VersionsDialog*>(tools_.at("versions")->getContentComponent())) dialog->focus(writeMessage);
}

void MainComponent::showFolder(const std::filesystem::path& folder, const juce::String& whenMissing) {
  const juce::File directory(toJuce(files::toUtf8(folder)));
  if (directory.isDirectory()) {
    directory.startAsProcess();
    return;
  }
  tell(juce::MessageBoxIconType::InfoIcon, "There is no such folder now", directory.getFullPathName() + "\n\n" + whenMissing);
}

void MainComponent::openProject() {
  confirmDiscard("opening another project", [this] {
    choose("Open project: choose its folder (the one with \"Open in MaxDaw.exe\" and project.json)", folderOfProjects(), {},
           [this](const juce::File& folder) { openProjectDirectory(toStd(folder.getFullPathName())); });
  });
}

void MainComponent::saveProject(std::function<void()> afterSave) {
  if (context_.session.hasDirectory())
    save(json::object(), std::move(afterSave));
  else
    saveProjectAs(std::move(afterSave));
}

void MainComponent::saveProjectAs(std::function<void()> afterSave) {
  choose("Save project: choose (or create) its folder", folderOfProjects(), {}, [this, afterSave](const juce::File& folder) {
    save(json{{"dir", toStd(folder.getFullPathName())}}, afterSave);
  });
}

void MainComponent::save(const json& params, std::function<void()> afterSave) {
  const juce::String folder = textOf(params, "dir");
  std::error_code ec;
  const bool elsewhere = folder.isNotEmpty() && !(context_.session.hasDirectory() &&
                                                  std::filesystem::equivalent(files::fromUtf8(toStd(folder)), context_.session.directory(), ec));
  juce::String failure;
  const auto saved = runner_.run("project.save", params, failure);
  if (saved) {
    refreshProjectIdentity();
    const json missing = elsewhere ? saved->value("missing", json::array()) : json::array();
    json problems = json::array();
    for (const auto& problem : saved->value("problems", json::array()))
      if (toldProblems_.addIfNotAlreadyThere(toJuce(problem.get<std::string>()))) problems.push_back(problem);
    if (!missing.empty() || !problems.empty()) {
      juce::String text = "The project was saved in\n" + textOf(*saved, "dir") + "\nbut ";
      if (!missing.empty()) text += "without these audio files, which cannot be found:\n\n" + fileList(missing);
      if (!problems.empty())
        text += (missing.empty() ? "" : "\n\nand ") + juce::String("not everything beside it could be written:\n\n") + fileList(problems);
      tell(juce::MessageBoxIconType::WarningIcon, missing.empty() ? "Saved, with a problem" : "Audio files are missing", text, afterSave);
      return;
    }
    if (afterSave) afterSave();
    return;
  }

  const auto anyway = [this, params, afterSave](const char* overruled) {
    return [this, params, afterSave, overruled] {
      json again = params;
      again[overruled] = true;
      save(again, afterSave);
    };
  };
  const Answer cancel{"Cancel", {}, juce::KeyPress(juce::KeyPress::escapeKey)};
  if (CommandRunner::isOverruledBy(failure, "overwrite") && elsewhere) {
    ask("Replace a project?",
        "Another project is in this folder: '" + nameOfProjectIn(folder) + "'\n" + folder + "\n\nReplace it with '" +
            toJuce(context_.session.project().name) + "'? The notes and the mix of the other one are then gone.",
        {{"Replace it", anyway("overwrite"), {}}, cancel});
  } else if (CommandRunner::isOverruledBy(failure, "overwrite")) {
    ask("The project on disk has changed",
        "Something else has changed the project on disk since it was opened or saved here: another program, Git or another MaxDaw.\n\n"
        "Reload it to go on with what is on disk; Undo brings back what is here now. Replace it to keep what is here and drop what is on disk.",
        {{"Reload it", [this] { reloadProject(); }, {}}, {"Replace it", anyway("overwrite"), {}}, cancel});
  } else if (CommandRunner::isOverruledBy(failure, "allowMissing")) {
    ask("Audio files are missing",
        CommandRunner::plainFailure(failure).upToFirstOccurrenceOf("\n", false, false) +
            "\n\nConnect the drive and save again, or save the project without them.",
        {{"Save without them", anyway("allowMissing"), {}}, cancel});
  } else {
    tellFailure("The project was not saved", failure);
  }
}

void MainComponent::importMidi() {
  choose("Import MIDI file", juce::File::getSpecialLocation(juce::File::userMusicDirectory), "*.mid;*.midi",
         [this](const juce::File& file) {
           juce::String failure;
           if (!runner_.run("midi.import", json{{"file", toStd(file.getFullPathName())}, {"start", monitor_.positionBeats()}}, failure))
             tellFailure("'" + file.getFileName() + "' was not imported", failure);
         });
}

void MainComponent::importAudio() {
  choose("Import audio file", juce::File::getSpecialLocation(juce::File::userMusicDirectory), "*.wav;*.flac;*.aif;*.aiff;*.mp3;*.ogg",
         [this](const juce::File& file) { importAudioFile(file); });
}

void MainComponent::importAudioFile(const juce::File& file) {
  // The track and the clip it receives are one undo step.
  const std::string gesture = runner_.newGesture();
  std::string trackId = state_.primaryTrack(context_.session.project());
  juce::String failure;
  if (trackId.empty()) {
    const auto added = runner_.run("track.add", json{{"name", toStd(file.getFileNameWithoutExtension())}, {"gesture", gesture}}, failure);
    if (added && added->contains("id")) trackId = added->at("id").get<std::string>();
  }
  if (!trackId.empty())
    runner_.run("audio.import",
                json{{"file", toStd(file.getFullPathName())}, {"track", trackId}, {"start", monitor_.positionBeats()}, {"gesture", gesture}},
                failure);
  if (failure.isNotEmpty()) tellFailure("'" + file.getFileName() + "' was not imported", failure);
}

void MainComponent::quit() {
  confirmDiscard("quitting", [this] { runner_.run("host.quit", json{{"discard", true}}); });
}

void MainComponent::requestClose() {
  if (export_.exportRunning()) {
    export_.flash();
    return;
  }
  export_.dismiss();
  const auto close = [this] {
    if (context_.requestClose)
      context_.requestClose();
    else
      juce::JUCEApplicationBase::quit();
  };
  if (context_.closeEndsHost)
    confirmDiscard("closing", close);
  else
    confirmDiscard("closing the window", close, "Close without saving",
                   "MaxDaw keeps the project open in the background. Changes you do not save stay there, and you see them again when "
                   "you open the project.");
}

void MainComponent::askBeforeQuit() {
  if (export_.exportRunning()) {
    export_.flash();
    return;
  }
  export_.dismiss();  // it is modal, and would be in front of the question
  quit();
}

void MainComponent::showAbout() {
  tell(juce::MessageBoxIconType::InfoIcon, "About MaxDaw",
       juce::String("MaxDaw ") + kVersion +
           "\n\nAn agent-first DAW: every action in this window is a command that an AI agent can run "
           "too (maxdaw help), and everything an agent does shows up here as it happens.\n\n"
           "Help > Command log lists the commands this window ran and the changes agents made.");
}

// --- tool windows -----------------------------------------------------------------------

void MainComponent::openTool(const juce::String& key, const juce::String& title, bool resizable,
                             const std::function<std::unique_ptr<juce::Component>()>& factory) {
  lastTool_ = key;
  if (const auto existing = tools_.find(key); existing != tools_.end()) {
    if (auto* content = dynamic_cast<ToolContent*>(existing->second->getContentComponent())) content->refresh();
    if (existing->second->isVisible()) existing->second->toFront(true);
    return;
  }
  auto window = std::make_unique<ToolWindow>(title, factory(), this, resizable);
  window->onClose = [this, key] { closeTool(key); };
  tools_[key] = std::move(window);
  placeTools();
}

void MainComponent::placeTools() {
  const bool wanted = getTopLevelComponent()->isVisible() && !export_.isVisible();
  for (const auto& [key, tool] : tools_) {
    if (tool->isVisible() == wanted) continue;
    tool->setVisible(wanted);
    if (wanted) tool->toFront(juce::Process::isForegroundProcess());
  }
}

bool MainComponent::showDialog(const std::string& name) {
  if (export_.isUp()) return false;
  const auto command = name == "export"     ? cmdRender
                       : name == "versions" ? cmdVersions
                       : name == "media"    ? cmdMediaFolder
                       : name == "devices"  ? cmdDeviceSettings
                       : name == "plugins"  ? cmdPluginBrowser
                                            : cmdCommandLog;
  return commandManager_.invokeDirectly(command, false);
}

bool MainComponent::isDialogLoading(const std::string& name) const {
  const auto open = tools_.find(toolKey(name));
  const auto* content = open == tools_.end() ? nullptr : dynamic_cast<const ToolContent*>(open->second->getContentComponent());
  return content != nullptr && content->isLoading();
}

void MainComponent::closeTool(const juce::String& key) {
  // Deferred: the request usually comes from inside the window being closed.
  juce::Component::SafePointer<MainComponent> self(this);
  juce::MessageManager::callAsync([self, key] {
    if (self != nullptr) self->tools_.erase(key);
  });
}

}  // namespace maxdaw::ui
