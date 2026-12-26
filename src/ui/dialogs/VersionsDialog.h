#pragma once

#include <filesystem>
#include <functional>
#include <vector>

#include <juce_gui_basics/juce_gui_basics.h>

#include "ui/dialogs/ToolWindow.h"
#include "ui/util/Shell.h"
#include "ui/util/Widgets.h"

namespace maxdaw::ui {

// Keeps the project as a version (version.save), lists its versions (version.list) and goes
// back to one (version.restore), after a question asked in the dialog itself. Everything in
// it is what the commands say, so versions an agent saves are in the list too.
class VersionsDialog final : public ToolContent,
                             private juce::ListBoxModel,
                             private Session::Listener,
                             private juce::Timer {
 public:
  explicit VersionsDialog(Shell& shell);
  ~VersionsDialog() override;

  // Saves the project and goes on when that worked. It asks what there is to ask: for a
  // folder when the project has none yet, whether to replace a project.json that something
  // else has changed.
  std::function<void(std::function<void()> then)> saveProject;

  void refresh() override;
  bool isLoading() const override { return !loaded_; }
  juce::Point<int> minimumSize() const override { return {480, 360}; }
  // The keyboard goes to the message, or to the list.
  void focus(bool message);

  void paint(juce::Graphics&) override;
  void paintOverChildren(juce::Graphics&) override;
  void resized() override;
  bool keyPressed(const juce::KeyPress& key) override;

 private:
  struct Version {
    juce::String commit, when, by, message;
    bool operator==(const Version&) const = default;
  };

  int getNumRows() override { return static_cast<int>(versions_.size()); }
  void paintListBoxItem(int row, juce::Graphics&, int width, int height, bool isSelected) override;
  juce::String getTooltipForRow(int row) override;
  void selectedRowsChanged(int) override;
  void returnKeyPressed(int) override { asking_.isEmpty() ? askToRestore() : restore(); }
  void listBoxItemDoubleClicked(int, const juce::MouseEvent&) override { askToRestore(); }
  void projectChanged(const ChangeSet& changes, const Project&) override;
  void timerCallback() override;

  bool isBusy() const;
  const Version* selected() const;
  void reload();
  void show(const std::optional<json>& list, const juce::String& failure);
  void save();
  void askToRestore();
  void restore();
  void afterSaving(std::function<void()> then);
  void run(const char* command, json params, std::function<void(const json& result)> done);
  // What came of the last thing done here; stays until the next one.
  void tell(const juce::String& text, bool problem = false);
  void update();
  juce::String emptyText() const;  // instead of the list

  Shell& shell_;
  juce::TextEditor message_;
  FlatButton save_{"Save version"};
  juce::Label state_;  // how the project compares to its last version
  juce::ListBox list_;
  TextBlock note_;  // the outcome, or the question while asking_
  juce::Label about_, place_;
  FlatButton restore_{"Restore..."};
  FlatButton confirm_{"Restore"};
  FlatButton cancel_{"Cancel"};

  std::filesystem::path directory_;  // of the project the list is about
  std::vector<Version> versions_;    // newest first
  juce::String repository_, branch_;
  juce::String problem_;  // why there is no list
  bool unsaved_ = false;
  bool loaded_ = false;
  bool fetching_ = false;
  bool fetchAgain_ = false;
  bool dirty_ = false;   // as the last look at the session found it
  bool edited_ = false;  // since then, while it was not dirty
  bool wasBusy_ = false;
  int ticks_ = 0;
  int askAgainIn_ = 0;  // ticks; 0 = no need
  juce::String asking_;  // the commit to go back to, while the question is on the screen
  juce::String outcome_;
  bool outcomeIsProblem_ = false;
};

}  // namespace maxdaw::ui
