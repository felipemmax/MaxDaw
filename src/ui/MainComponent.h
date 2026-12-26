#pragma once

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <juce_gui_basics/juce_gui_basics.h>

#include "ui/ExportOverlay.h"
#include "ui/LowerPane.h"
#include "ui/StatusBar.h"
#include "ui/arrange/ArrangeView.h"
#include "ui/arrange/ClipActions.h"
#include "ui/comments/CommentModel.h"
#include "ui/comments/CommentPopover.h"
#include "ui/dialogs/ToolWindow.h"
#include "ui/transport/TransportBar.h"
#include "ui/util/LookAndFeel.h"
#include "ui/util/Shell.h"
#include "ui/util/UiSettings.h"

namespace maxdaw::ui {

// Everything inside the window: menu bar, transport, arrange view, lower pane
// (mixer / piano roll) and status bar. It owns the shell's shared helpers, the menu
// and keyboard commands, the dialogs, and it is where a change made by an agent is
// noticed and announced.
class MainComponent final : public juce::Component,
                            public juce::ApplicationCommandTarget,
                            public juce::MenuBarModel,
                            private Session::Listener,
                            private UiState::Listener {
 public:
  explicit MainComponent(const UiContext& context);
  ~MainComponent() override;

  // For the window: the close button, and the keys that must work wherever focus is.
  void requestClose();
  // The system is about to end MaxDaw (deferQuit): asks what to do with unsaved changes,
  // and quits with the answer. While an export runs, its card is what there is to see.
  void askBeforeQuit();
  // See maxdaw::showAgentResult.
  void showAgentResult(const json& result);
  bool hasUnsavedChanges() const { return context_.session.isDirty(); }
  // Unsaved changes, or an export the human is waiting for.
  bool hasSomethingToLose() const { return hasUnsavedChanges() || export_.ownExportRunning(); }
  juce::KeyListener* keyMappings() { return commandManager_.getKeyMappings(); }
  juce::String windowTitle() const;
  std::function<void()> onTitleChanged;

  // For ui.screenshot: the component that shows `target` ("window", "arrange",
  // "mixer", "pianoroll", "comments", "dialog"), switching the lower pane to it when
  // needed. `clipId` (pianoroll only) opens that clip first. "dialog" is the most
  // recently opened dialog window's content. nullptr when the target cannot be shown.
  juce::Component* screenshotTarget(const std::string& target, const std::string& clipId);
  // For ui.showDialog: opens "export", "versions", "media", "devices", "plugins" or "log"
  // (again: asks for fresh data). False when an export's card covers the window.
  bool showDialog(const std::string& name);
  void closeDialog(const std::string& name) { closeTool(toolKey(name)); }
  // Whether the dialog still waits for what it shows.
  bool isDialogLoading(const std::string& name) const;
  // The export card over the window: "waiting", "running", "finished", "failed", or "" without one.
  std::string exportCard() const { return export_.cardName(); }
  // For ui.screenshot --fit / --bars: zooms the arrange view to the whole song, or
  // to beats [start, end), with as many track rows in view as fit at the smallest
  // row height. Returns the first and last row wholly in view ({0, -1}: none).
  std::pair<int, int> frameArrange(std::optional<std::pair<double, double>> range);

  // For ui.showComment: reveals the comment (cursor, scroll, selection) and opens its
  // thread unless `openThread` is false. False when there is no such comment.
  bool showComment(const std::string& commentId, bool openThread);
  // For ui.timeSelection: the highlighted range "Add comment on selection" uses.
  void setTimeSelection(double start, double end, std::vector<std::string> tracks);
  void clearTimeSelection();
  // Opens the New comment dialog for the current selection (Ctrl+Alt+M).
  void composeComment();
  // Stands in for the system's file chooser, which a test cannot click: gets its title and
  // calls `chosen` with the answer.
  std::function<void(const juce::String& title, std::function<void(const juce::File&)> chosen)> chooserForTests;

  // The dialogs are seen when the window is, and not while the export overlay is up: they
  // would cover it, and nothing in them works. Call it when either has changed.
  void placeTools();

  void paint(juce::Graphics&) override;
  void resized() override;

  // ApplicationCommandTarget
  juce::ApplicationCommandTarget* getNextCommandTarget() override { return nullptr; }
  void getAllCommands(juce::Array<juce::CommandID>& commands) override;
  void getCommandInfo(juce::CommandID id, juce::ApplicationCommandInfo& info) override;
  bool perform(const InvocationInfo& info) override;

  // MenuBarModel
  juce::StringArray getMenuBarNames() override;
  juce::PopupMenu getMenuForIndex(int index, const juce::String& name) override;
  void menuItemSelected(int, int) override {}

 private:
  void projectChanged(const ChangeSet& changes, const Project& before) override;
  void selectionChanged() override;
  void lowerPaneChanged() override;

  void announceAgentChange(const ChangeSet& changes);
  void announceCommentActivity(const Project& before);
  bool focusIsInPianoRoll() const;

  // Comments: the New comment dialog, and a thread in a call-out box.
  void openCommentDialog(const CommentDraft& draft);
  void openCommentPopover(const std::string& commentId, juce::Component* target, juce::Rectangle<int> area);
  void closeCommentPopover();
  void askUserName();
  void applyCallerName();

  // The name, the star of unsaved changes and the folder are shown in several places, and
  // nobody is told when a project is saved: looks, and updates them.
  void refreshProjectIdentity();

  // Once the project that was opened is in sight, by whoever and also before there was this
  // window, says which of its sounds are not there: in a message when the project is the
  // human's, in the status line when an agent put it there.
  void tellMissingSounds();

  // A question in front of the window. One at a time: another one takes its place, and
  // the first counts as not answered; the same one again only comes to the front.
  struct Answer {
    juce::String text;
    std::function<void()> then;
    juce::KeyPress key;
  };
  void ask(const juce::String& title, const juce::String& text, const std::vector<Answer>& answers);
  // Something to read, with an OK button. While an export's card covers the window, where
  // nothing else can be clicked, it waits.
  void tell(juce::MessageBoxIconType icon, const juce::String& title, const juce::String& text, std::function<void()> then = {});
  void tellFailure(const juce::String& title, const juce::String& failure);
  // The system's chooser for a folder, or with a `pattern` ("*.mid;*.midi") for a file.
  // `chosen` is not called when the human closes it without an answer.
  void choose(const juce::String& title, const juce::File& start, const juce::String& pattern,
              std::function<void(const juce::File&)> chosen);
  juce::File folderOfProjects() const;  // where to look for another one first

  // File menu. Each one that would drop unsaved changes asks first. `without`: the button
  // that goes on without saving; `more`: what that means, when it does not just drop them.
  void confirmDiscard(const juce::String& action, std::function<void()> proceed, const juce::String& without = "Don't save",
                      const juce::String& more = {});
  void newProject();
  void reloadProject();
  void openProject();
  void openProjectDirectory(const std::string& directory);
  void openVersions(bool writeMessage);
  void showFolder(const std::filesystem::path& folder, const juce::String& whenMissing);
  void saveProject(std::function<void()> afterSave = {});
  void saveProjectAs(std::function<void()> afterSave = {});
  // project.save with `params`. What it refuses to do unasked is a question here.
  // `afterSave` runs only when the project has been saved.
  void save(const json& params, std::function<void()> afterSave);
  void importMidi();
  void importAudio();
  void importAudioFile(const juce::File& file);
  void quit();
  void showAbout();

  // Non-modal dialogs, one of each kind at a time.
  void openTool(const juce::String& key, const juce::String& title, bool resizable,
                const std::function<std::unique_ptr<juce::Component>()>& factory);
  void closeTool(const juce::String& key);
  static juce::String toolKey(const std::string& dialog) { return dialog == "export" ? juce::String("render") : juce::String(dialog); }

  UiContext context_;
  MaxDawLookAndFeel lookAndFeel_;
  UiSettings settings_;
  CommandRunner runner_;
  UiState state_;
  EngineMonitor monitor_;
  PluginCatalog catalog_;
  PeakCache peaks_;
  ClipClipboard clipboard_;
  Shell shell_;

  juce::ApplicationCommandManager commandManager_;
  juce::TooltipWindow tooltips_{this, 600};
  juce::MenuBarComponent menuBar_;
  TransportBar transport_;
  ArrangeView arrange_;
  LowerPane lower_;
  StatusBar status_;
  int lowerHeight_ = 340;
  bool userSizedLower_ = false;
  std::map<juce::String, std::unique_ptr<ToolWindow>> tools_;
  juce::String lastTool_;  // key of the most recently opened dialog
  // The open comment thread, if any. Owned here (not by JUCE's modal manager) so it
  // never outlives the shell it reads from.
  std::unique_ptr<CommentPopover> popoverContent_;
  std::unique_ptr<juce::CallOutBox> popoverBox_;
  int popoverGeneration_ = 0;
  std::unique_ptr<juce::FileChooser> chooser_;
  juce::Component::SafePointer<juce::AlertWindow> question_;  // see ask()
  juce::String questionText_;
  juce::StringArray toldProblems_;  // of saving: each is shown once, not at every save
  bool soundsToTell_ = true;        // see tellMissingSounds
  bool reopenedByAgent_ = false;
  std::vector<std::function<void()>> afterExport_;  // see tell()
  std::size_t lastUndoDepth_ = 0;
  std::filesystem::path shownDirectory_;
  std::string shownName_;
  bool shownDirty_ = false;
  juce::TimedCallback identityTimer_{[this] {
    refreshProjectIdentity();
    tellMissingSounds();
  }};
  ExportOverlay export_;  // over everything else
};

}  // namespace maxdaw::ui
