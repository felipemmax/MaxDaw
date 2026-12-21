#pragma once

#include <functional>
#include <memory>

#include <juce_gui_basics/juce_gui_basics.h>

#include "ui/comments/CommentsPanel.h"
#include "ui/mixer/MixerPane.h"
#include "ui/pianoroll/PianoRoll.h"
#include "ui/util/Shell.h"
#include "ui/util/Widgets.h"

namespace maxdaw::ui {

// The pane under the arrange view: the mixer, the piano roll or the comments, chosen
// by tabs (UiState::lowerPane). Its top edge is a drag handle that resizes it.
class LowerPane final : public juce::Component, private UiState::Listener, private Session::Listener {
 public:
  explicit LowerPane(Shell& shell);
  ~LowerPane() override;

  // Called with the wanted change in height while the top edge is dragged.
  std::function<void(int deltaPixels)> onResizeDrag;

  juce::Component& mixer() { return mixer_; }
  juce::Component& comments() { return comments_; }
  // nullptr when the piano roll could not be created.
  juce::Component* pianoRoll() { return pianoRoll_.get(); }

  // Marks the Comments tab: something about the human's comments happened (an agent
  // replied or resolved) that they have not looked at yet. Cleared when the tab shows.
  void flagCommentActivity();

  void paint(juce::Graphics&) override;
  void paintOverChildren(juce::Graphics&) override;
  void resized() override;
  void mouseDown(const juce::MouseEvent&) override;
  void mouseDrag(const juce::MouseEvent&) override;
  void mouseMove(const juce::MouseEvent&) override;

  static constexpr int kHeaderHeight = 26;

 private:
  void lowerPaneChanged() override;
  void projectChanged(const ChangeSet& changes, const Project& before) override;
  void updateTitle();
  void updateCommentsTab();

  Shell& shell_;
  FlatButton mixerTab_{"Mixer"};
  FlatButton pianoTab_{"Piano Roll"};
  FlatButton commentsTab_{"Comments"};
  FlatButton close_;
  juce::Label title_;
  MixerPane mixer_;
  CommentsPanel comments_;
  std::unique_ptr<PianoRoll> pianoRoll_;
  bool commentActivity_ = false;
  int dragStartY_ = 0;
  bool resizing_ = false;
};

}  // namespace maxdaw::ui
