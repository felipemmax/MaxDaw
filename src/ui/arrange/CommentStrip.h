#pragma once

#include <string>
#include <vector>

#include <juce_gui_basics/juce_gui_basics.h>

#include "ui/comments/CommentMarks.h"
#include "ui/util/Shell.h"

namespace maxdaw::ui {

// A thin strip under the ruler for comments about the whole project at a position
// ("bars 9-16: the chorus needs more energy"). Click a flag to open its thread,
// right-click to add one, drag to set a time selection that covers no track.
class CommentStrip final : public juce::Component,
                           public juce::TooltipClient,
                           private Session::Listener,
                           private UiState::Listener {
 public:
  explicit CommentStrip(Shell& shell);
  ~CommentStrip() override;

  void paint(juce::Graphics&) override;
  void mouseDown(const juce::MouseEvent&) override;
  void mouseDrag(const juce::MouseEvent&) override;
  void mouseUp(const juce::MouseEvent&) override;
  void mouseMove(const juce::MouseEvent&) override;
  void mouseExit(const juce::MouseEvent&) override;
  void mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails&) override;
  juce::String getTooltip() override;

 private:
  void projectChanged(const ChangeSet& changes, const Project& before) override;
  void selectionChanged() override { repaint(); }
  void viewChanged() override { repaint(); }
  double snapped(const juce::MouseEvent& e) const;
  void showMenu(double beat);

  Shell& shell_;
  std::vector<CommentMark> marks_;
  std::string hovered_;
  double dragAnchor_ = 0;
  bool dragging_ = false;
};

}  // namespace maxdaw::ui
