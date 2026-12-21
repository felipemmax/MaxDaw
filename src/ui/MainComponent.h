#pragma once

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <juce_gui_basics/juce_gui_basics.h>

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
  juce::KeyListener* keyMappings() { return commandManager_.getKeyMappings(); }
  juce::String windowTitle() const;
  std::function<void()> onTitleChanged;

  // For ui.screenshot: the component that shows `target` ("window", "arrange",
  // "mixer", "pianoroll", "comments", "dialog"), switching the lower pane to it when
  // needed. `clipId` (pianoroll only) opens that clip first. "dialog" is the most
  // recently opened dialog window's content. nullptr when the target cannot be shown.
  juce::Component* screenshotTarget(const std::string& target, const std::string& clipId);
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

  // File menu. Each one that would drop unsaved changes asks first.
  void confirmDiscard(const juce::String& action, std::function<void()> proceed);
  void newProject();
  void openProject();
  void openProjectDirectory(const std::string& directory);
  void saveProject(std::function<void()> afterSave = {});
  void saveProjectAs(std::function<void()> afterSave = {});
  void importMidi();
  void importAudio();
  void quit();
  void showAbout();

  // Non-modal dialogs, one of each kind at a time.
  void openTool(const juce::String& key, const juce::String& title, bool resizable,
                const std::function<std::unique_ptr<juce::Component>()>& factory);
  void closeTool(const juce::String& key);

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
  std::size_t lastUndoDepth_ = 0;
};

}  // namespace maxdaw::ui
