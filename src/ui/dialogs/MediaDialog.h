#pragma once

#include <functional>
#include <memory>
#include <vector>

#include <juce_gui_basics/juce_gui_basics.h>

#include "ui/dialogs/ToolWindow.h"
#include "ui/util/Shell.h"
#include "ui/util/Widgets.h"

namespace maxdaw::ui {

// Where the audio of this project is, how much there is and which drives have room
// (media.info); the media folder of every project on this computer (media.set); taking the
// files of this one there (media.move).
class MediaDialog final : public ToolContent,
                          private juce::ListBoxModel,
                          private Session::Listener,
                          private juce::Timer {
 public:
  explicit MediaDialog(Shell& shell);
  ~MediaDialog() override;

  void refresh() override;
  bool isLoading() const override { return !loaded_; }
  juce::Point<int> minimumSize() const override { return {600, 460}; }

  void paint(juce::Graphics&) override;
  void resized() override;

 private:
  struct Drive {
    juce::String root, label, kind;
    double freeGb = 0;
    double totalGb = 0;
    bool inUse = false;  // the audio of this project goes there
    bool recommended = false;
    bool operator==(const Drive&) const = default;
  };

  int getNumRows() override { return static_cast<int>(drives_.size()); }
  void paintListBoxItem(int row, juce::Graphics&, int width, int height, bool isSelected) override;
  void selectedRowsChanged(int) override { update(); }
  void returnKeyPressed(int) override { useSelectedDrive(); }
  void projectChanged(const ChangeSet& changes, const Project& before) override;
  void timerCallback() override;

  bool isBusy() const;
  void reload();
  void show(const std::optional<json>& info, const juce::String& failure);
  void run(const char* command, json params, std::function<void(const json& result)> done);
  void useSelectedDrive();
  void chooseFolder();
  void setRoot(const juce::String& root);  // empty = the project folders
  void move();
  void tell(std::vector<TextBlock::Paragraph> outcome);
  void update();
  const Drive* selectedDrive() const;
  static juce::String folderOn(const Drive& drive);  // the media folder it would get

  Shell& shell_;
  juce::Label projectCaption_, place_, sizes_;
  juce::String placeText_, rootText_;  // whole; the labels show what fits
  FlatButton showFolder_{"Show folder"};

  // The files that are elsewhere: how many, the button, and the progress while they move.
  TextBlock pending_;
  FlatButton move_{"Move this project's audio there"};
  double progress_ = 0;
  juce::ProgressBar progressBar_{progress_};

  juce::Label rootCaption_, root_;
  juce::ListBox drivesList_;
  FlatButton useDrive_;  // says which folder that is
  FlatButton choose_{"Choose folder..."};
  FlatButton inProject_{"Keep audio in the project folders"};
  TextBlock notes_;
  std::unique_ptr<juce::FileChooser> chooser_;

  json info_ = json::object();
  std::vector<Drive> drives_;
  std::vector<TextBlock::Paragraph> outcome_;  // of the last thing done here
  juce::String problem_;                       // why there is no information
  bool loaded_ = false;
  bool fetching_ = false;
  bool fetchAgain_ = false;
  bool wasBusy_ = false;
  int ticks_ = 0;
};

}  // namespace maxdaw::ui
