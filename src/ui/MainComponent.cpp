#include "ui/MainComponent.h"

#include "core/Version.h"
#include "core/util/Files.h"
#include "ui/Theme.h"
#include "ui/comments/CommentDialog.h"
#include "ui/dialogs/CommandLogDialog.h"
#include "ui/dialogs/DeviceSettingsDialog.h"
#include "ui/dialogs/PluginBrowserDialog.h"
#include "ui/dialogs/RenderDialog.h"
#include "ui/dialogs/SaveInstrumentDialog.h"
#include "ui/util/UiText.h"

namespace maxdaw::ui {

namespace {

constexpr int kMenuHeight = 24;
constexpr int kStatusHeight = 22;
constexpr int kMinLowerHeight = 150;
constexpr int kMinArrangeHeight = 150;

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
  cmdClearTimeSelection,
  cmdYourName,
};

const juce::CommandID kAllCommands[] = {
    cmdNew,         cmdOpen,       cmdSave,           cmdSaveAs,        cmdRender,          cmdImportMidi, cmdImportAudio,
    cmdReload,      cmdQuit,       cmdUndo,           cmdRedo,          cmdCut,             cmdCopy,       cmdPaste,
    cmdDelete,      cmdDuplicate,  cmdSelectAll,      cmdSplit,         cmdAddTrack,        cmdRemoveTrack, cmdDuplicateTrack,
    cmdMuteTrack,   cmdToggleMixer, cmdTogglePianoRoll, cmdZoomIn,       cmdZoomOut,         cmdZoomFit,    cmdTracksTaller,
    cmdTracksShorter, cmdPlayStop, cmdRecord,         cmdHome,          cmdLoop,            cmdMetronome,  cmdDeviceSettings,
    cmdPluginBrowser, cmdAbout,    cmdCommandLog,     cmdCommentSelection, cmdToggleComments, cmdShowResolved,
    cmdClearTimeSelection, cmdYourName,
};

bool isClipEditCommand(juce::CommandID id) {
  return id == cmdCut || id == cmdCopy || id == cmdPaste || id == cmdDelete || id == cmdDuplicate || id == cmdSelectAll ||
         id == cmdSplit;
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
      shell_{context, runner_, state_, monitor_, catalog_, peaks_, clipboard_, settings_, {}, {}, {}, {}, {}},
      menuBar_(this),
      transport_(shell_),
      arrange_(shell_),
      lower_(shell_),
      status_(shell_) {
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

  state_.setLowerPane(Pane::Mixer);
  state_.addListener(this);
  context_.session.addListener(this);
  lastUndoDepth_ = context_.session.undoLabels().size();
  if (context_.session.hasDirectory()) settings_.addRecentProject(files::toUtf8(context_.session.directory()));
  if (!context_.session.project().tracks.empty()) state_.selectTrack(context_.session.project().tracks.front().id);
  setSize(1600, 900);
}

MainComponent::~MainComponent() {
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
  juce::String title = "MaxDaw - " + toJuce(context_.session.project().name);
  if (context_.session.isDirty()) title += " *";
  return title;
}

void MainComponent::paint(juce::Graphics& g) { g.fillAll(theme::background); }

void MainComponent::resized() {
  auto area = getLocalBounds();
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
    if (context_.session.hasDirectory()) {
      settings_.addRecentProject(files::toUtf8(context_.session.directory()));
      menuItemsChanged();
    }
  }
  // A change is the agent's when it arrives through the RPC server while the window
  // is not running a command itself. The window's own background commands (render,
  // plugin.scan) edit nothing, so they do not hide an agent's edits made meanwhile.
  // Without the hook from the host, anything the window did not start counts.
  const bool remote = context_.remoteCommandRunning
                          ? context_.remoteCommandRunning() && !runner_.isRunning()
                          : !(runner_.isRunning() || runner_.hasActiveWorker());
  if (remote) {
    if (changes.comments && !changes.reset) announceCommentActivity(before);
    // A comment-only change has no undo step to name.
    if (changes.audible() || changes.transport) announceAgentChange(changes);
  }
  lastUndoDepth_ = context_.session.undoLabels().size();
  commandManager_.commandStatusChanged();
  if (onTitleChanged) onTitleChanged();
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
  if (target == "window") return this;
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
      info.setInfo("Open project...", "Open a project folder", "File", 0);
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
    case cmdRender:
      info.setInfo("Render...", "Render the project to an audio file", "File", 0);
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
      openTool("render", "Render", true, [this] { return std::make_unique<RenderDialog>(shell_); });
      break;
    case cmdImportMidi: importMidi(); break;
    case cmdImportAudio: importAudio(); break;
    case cmdReload:
      // Comments are outside undo: what the file does not have would be gone for good.
      confirmDiscard("reloading from disk", [this] { runner_.run("project.reload"); });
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
    add({0, cmdSave, cmdSaveAs, cmdReload, 0, cmdImportMidi, cmdImportAudio, cmdRender, 0, cmdQuit});
  } else if (name == "Edit") {
    add({cmdUndo, cmdRedo, 0, cmdCut, cmdCopy, cmdPaste, cmdDelete, cmdDuplicate, 0, cmdSplit, cmdSelectAll, 0,
         cmdCommentSelection, cmdClearTimeSelection});
  } else if (name == "Track") {
    add({cmdAddTrack, cmdDuplicateTrack, cmdRemoveTrack, 0, cmdMuteTrack});
  } else if (name == "View") {
    add({cmdToggleMixer, cmdTogglePianoRoll, cmdToggleComments, 0, cmdShowResolved, 0, cmdZoomIn, cmdZoomOut, cmdZoomFit, 0,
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

void MainComponent::confirmDiscard(const juce::String& action, std::function<void()> proceed) {
  if (!context_.session.isDirty()) {
    proceed();
    return;
  }
  auto* window = new juce::AlertWindow("Unsaved changes",
                                       "'" + toJuce(context_.session.project().name) + "' has unsaved changes.\nSave them before " +
                                           action + "?",
                                       juce::MessageBoxIconType::QuestionIcon, this);
  window->addButton("Save", 1, juce::KeyPress(juce::KeyPress::returnKey));
  window->addButton("Don't save", 2);
  window->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
  juce::Component::SafePointer<MainComponent> self(this);
  window->enterModalState(true, juce::ModalCallbackFunction::create([self, proceed](int choice) {
                            if (self == nullptr) return;
                            if (choice == 1)
                              self->saveProject(proceed);
                            else if (choice == 2)
                              proceed();
                          }),
                          true);
}

void MainComponent::newProject() {
  confirmDiscard("starting a new project", [this] { runner_.run("project.new", json{{"discard", true}}); });
}

void MainComponent::openProjectDirectory(const std::string& directory) {
  runner_.run("project.open", json{{"dir", directory}, {"discard", true}});
}

void MainComponent::openProject() {
  confirmDiscard("opening another project", [this] {
    juce::File start = juce::File::getSpecialLocation(juce::File::userMusicDirectory);
    if (context_.session.hasDirectory())
      start = juce::File(toJuce(files::toUtf8(context_.session.directory()))).getParentDirectory();
    chooser_ = std::make_unique<juce::FileChooser>("Open project (choose the folder that holds project.json)", start);
    juce::Component::SafePointer<MainComponent> self(this);
    chooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
                          [self](const juce::FileChooser& chooser) {
                            const juce::File chosen = chooser.getResult();
                            if (self == nullptr || chosen == juce::File()) return;
                            self->openProjectDirectory(toStd(chosen.getFullPathName()));
                          });
  });
}

void MainComponent::saveProject(std::function<void()> afterSave) {
  if (!context_.session.hasDirectory()) {
    saveProjectAs(std::move(afterSave));
    return;
  }
  if (!runner_.run("project.save")) return;
  if (onTitleChanged) onTitleChanged();
  if (afterSave) afterSave();
}

void MainComponent::saveProjectAs(std::function<void()> afterSave) {
  juce::File start = juce::File::getSpecialLocation(juce::File::userMusicDirectory);
  if (context_.session.hasDirectory()) start = juce::File(toJuce(files::toUtf8(context_.session.directory()))).getParentDirectory();
  chooser_ = std::make_unique<juce::FileChooser>("Save project: choose (or create) its folder", start);
  juce::Component::SafePointer<MainComponent> self(this);
  chooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
                        [self, afterSave](const juce::FileChooser& chooser) {
                          const juce::File chosen = chooser.getResult();
                          if (self == nullptr || chosen == juce::File()) return;
                          if (!self->runner_.run("project.save", json{{"dir", toStd(chosen.getFullPathName())}})) return;
                          self->settings_.addRecentProject(files::toUtf8(self->context_.session.directory()));
                          self->menuItemsChanged();
                          if (self->onTitleChanged) self->onTitleChanged();
                          if (afterSave) afterSave();
                        });
}

void MainComponent::importMidi() {
  chooser_ = std::make_unique<juce::FileChooser>("Import MIDI file", juce::File::getSpecialLocation(juce::File::userMusicDirectory),
                                                 "*.mid;*.midi");
  juce::Component::SafePointer<MainComponent> self(this);
  chooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                        [self](const juce::FileChooser& chooser) {
                          const juce::File chosen = chooser.getResult();
                          if (self == nullptr || chosen == juce::File()) return;
                          self->runner_.run("midi.import", json{{"file", toStd(chosen.getFullPathName())},
                                                                {"start", self->monitor_.positionBeats()}});
                        });
}

void MainComponent::importAudio() {
  chooser_ = std::make_unique<juce::FileChooser>("Import audio file", juce::File::getSpecialLocation(juce::File::userMusicDirectory),
                                                 "*.wav;*.flac;*.aif;*.aiff;*.mp3;*.ogg");
  juce::Component::SafePointer<MainComponent> self(this);
  chooser_->launchAsync(
      juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles, [self](const juce::FileChooser& chooser) {
        const juce::File chosen = chooser.getResult();
        if (self == nullptr || chosen == juce::File()) return;
        // The track and the clip it receives are one undo step.
        const std::string gesture = self->runner_.newGesture();
        std::string trackId = self->state_.primaryTrack(self->context_.session.project());
        if (trackId.empty()) {
          const auto added = self->runner_.run(
              "track.add", json{{"name", toStd(chosen.getFileNameWithoutExtension())}, {"gesture", gesture}});
          if (!added || !added->contains("id")) return;
          trackId = added->at("id").get<std::string>();
        }
        self->runner_.run("audio.import", json{{"file", toStd(chosen.getFullPathName())},
                                               {"track", trackId},
                                               {"start", self->monitor_.positionBeats()},
                                               {"gesture", gesture}});
      });
}

void MainComponent::quit() {
  confirmDiscard("quitting", [this] { runner_.run("host.quit", json{{"discard", true}}); });
}

void MainComponent::requestClose() {
  // Closing the window of a host an agent started only hides it: nothing is lost,
  // so there is nothing to ask.
  if (!context_.closeEndsHost) {
    if (context_.requestClose) context_.requestClose();
    return;
  }
  confirmDiscard("closing", [this] {
    if (context_.requestClose)
      context_.requestClose();
    else
      juce::JUCEApplicationBase::quit();
  });
}

void MainComponent::showAbout() {
  juce::AlertWindow::showMessageBoxAsync(
      juce::MessageBoxIconType::InfoIcon, "About MaxDaw",
      juce::String("MaxDaw ") + kVersion +
          "\n\nAn agent-first DAW: every action in this window is a command that an AI agent can run "
          "too (maxdaw help), and everything an agent does shows up here as it happens.\n\n"
          "Help > Command log lists the commands this window ran and the changes agents made.",
      "OK", this);
}

// --- tool windows -----------------------------------------------------------------------

void MainComponent::openTool(const juce::String& key, const juce::String& title, bool resizable,
                             const std::function<std::unique_ptr<juce::Component>()>& factory) {
  if (const auto existing = tools_.find(key); existing != tools_.end()) {
    existing->second->toFront(true);
    return;
  }
  auto window = std::make_unique<ToolWindow>(title, factory(), this, resizable);
  window->onClose = [this, key] { closeTool(key); };
  tools_[key] = std::move(window);
  lastTool_ = key;
}

void MainComponent::closeTool(const juce::String& key) {
  // Deferred: the request usually comes from inside the window being closed.
  juce::Component::SafePointer<MainComponent> self(this);
  juce::MessageManager::callAsync([self, key] {
    if (self != nullptr) self->tools_.erase(key);
  });
}

}  // namespace maxdaw::ui
