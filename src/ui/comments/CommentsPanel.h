#pragma once

#include <memory>
#include <string>

#include <juce_gui_basics/juce_gui_basics.h>

#include "ui/Theme.h"
#include "ui/util/Shell.h"
#include "ui/util/Widgets.h"

namespace maxdaw::ui {

// The comments tab of the lower pane: every comment of the project, filtered (open /
// all; for the agent / for the human / mine) and sorted by position. A click jumps
// there; a double-click opens the thread. It follows the session live, so replies and
// resolutions from agents appear as they happen.
class CommentsPanel final : public juce::Component, private Session::Listener, private UiState::Listener, private juce::Timer {
 public:
  explicit CommentsPanel(Shell& shell);
  ~CommentsPanel() override;

  void paint(juce::Graphics&) override;
  void resized() override;

 private:
  class Rows;
  enum class Status { Open, All };
  enum class Who { Everyone, Agent, Human, Mine };

  void projectChanged(const ChangeSet& changes, const Project& before) override;
  void viewChanged() override;
  void timerCallback() override;
  void visibilityChanged() override;
  void rebuild();
  void setStatus(Status status);
  void setWho(Who who);

  Shell& shell_;
  Status status_ = Status::Open;
  Who who_ = Who::Everyone;
  ToggleChip open_{"Open", theme::accent};
  ToggleChip all_{"All", theme::accent};
  ToggleChip everyone_{"Everyone", theme::accent};
  ToggleChip forAgent_{"For agent", theme::commentAgent};
  ToggleChip forHuman_{"For human", theme::commentHuman};
  ToggleChip mine_{"Mine", theme::accent};
  ToggleChip showResolved_{"Show resolved in arrange", theme::commentDone};
  FlatButton newComment_{"+ New comment"};
  juce::Label summary_;
  juce::Viewport viewport_;
  std::unique_ptr<Rows> rows_;
};

}  // namespace maxdaw::ui
