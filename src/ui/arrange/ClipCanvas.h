#pragma once

#include <optional>
#include <set>
#include <string>
#include <vector>

#include <juce_gui_basics/juce_gui_basics.h>

#include "ui/comments/CommentMarks.h"
#include "ui/util/Shell.h"

namespace maxdaw::ui {

// The arrange timeline: lanes, grid, clips and comments, painted straight from the
// session (no component per clip, note or comment). A drag shows a local preview and
// runs ONE command (or one batch) on mouse-up, so it is a single undo step. Dragging
// over empty lanes selects the clips it touches and sets the time selection.
class ClipCanvas final : public juce::Component,
                         public juce::FileDragAndDropTarget,
                         public juce::TooltipClient,
                         private Session::Listener,
                         private UiState::Listener {
 public:
  explicit ClipCanvas(Shell& shell);
  ~ClipCanvas() override;

  void paint(juce::Graphics&) override;
  void mouseDown(const juce::MouseEvent&) override;
  void mouseDrag(const juce::MouseEvent&) override;
  void mouseUp(const juce::MouseEvent&) override;
  void mouseMove(const juce::MouseEvent&) override;
  void mouseExit(const juce::MouseEvent&) override;
  void mouseDoubleClick(const juce::MouseEvent&) override;
  void mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails&) override;
  bool keyPressed(const juce::KeyPress&) override;

  // The hovered comment's thread summary.
  juce::String getTooltip() override;

  bool isInterestedInFileDrag(const juce::StringArray& files) override;
  void fileDragMove(const juce::StringArray& files, int x, int y) override;
  void fileDragExit(const juce::StringArray& files) override;
  void filesDropped(const juce::StringArray& files, int x, int y) override;

 private:
  enum class Part { None, Body, LeftEdge, RightEdge };
  enum class Drag { None, PendingClip, Move, Duplicate, ResizeLeft, ResizeRight, PendingBand, Band };

  struct Hit {
    std::string clipId;
    int trackIndex = -1;
    Part part = Part::None;
  };
  // A clip taking part in the current drag, as it was when the drag began.
  struct DragClip {
    std::string id;
    double start = 0;
    double length = 0;
    int trackIndex = 0;
  };

  void projectChanged(const ChangeSet& changes, const Project& before) override;
  void selectionChanged() override { repaint(); }
  void viewChanged() override { repaint(); }

  int rowAt(int y) const;
  Hit hitAt(juce::Point<int> point) const;
  juce::Rectangle<float> clipRect(double start, double length, int trackIndex) const;
  double snapped(double beat, const juce::ModifierKeys& mods) const;

  void paintLanes(juce::Graphics&, const Project&) const;
  void paintClip(juce::Graphics&, const Project&, const Clip&, juce::Colour colour, juce::Rectangle<float> rect,
                 bool selected, float alpha);
  void paintNotes(juce::Graphics&, const Clip&, juce::Rectangle<float> area, juce::Colour colour) const;
  void paintWaveform(juce::Graphics&, const Project&, const Clip&, juce::Rectangle<float> area, juce::Colour colour);

  void beginClipDrag(const Hit& hit, const juce::MouseEvent& e);
  void updateDrag(const juce::MouseEvent& e);
  void commitDrag();
  void cancelDrag();
  void updateBand(const juce::MouseEvent& e);
  void showClipMenu(const Hit& hit);
  void showLaneMenu(int row, double beat);

  void openCommentAt(const std::string& commentId);
  void setHoveredComment(const std::string& id);

  Shell& shell_;
  Drag drag_ = Drag::None;
  Part dragPart_ = Part::None;
  std::vector<DragClip> dragClips_;
  DragClip grabbed_;
  double grabOffset_ = 0;
  double deltaBeats_ = 0;
  int deltaRows_ = 0;
  double deltaLength_ = 0;
  bool collapseSelectionOnUp_ = false;
  juce::Point<double> bandAnchor_;  // (beat, content y)
  juce::Rectangle<float> band_;
  std::set<std::string> bandBase_;
  std::optional<std::pair<int, double>> dropTarget_;  // (row, beat)
  // Comment marks as last painted (hit-testing and tooltips use the same geometry).
  std::vector<CommentMark> marks_;
  std::string hoveredComment_;
};

}  // namespace maxdaw::ui
