#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include "ui/arrange/ClipCanvas.h"
#include "ui/arrange/CommentStrip.h"
#include "ui/arrange/TimelineRuler.h"
#include "ui/arrange/TrackHeaderList.h"
#include "ui/util/Shell.h"
#include "ui/util/Widgets.h"

namespace maxdaw::ui {

// Track headers on the left, ruler on top, clips in the middle, with the scroll bars
// and the playhead that tie them together. Zoom and scroll live in UiState, so the
// three parts can never disagree.
class ArrangeView final : public juce::Component,
                          private Session::Listener,
                          private UiState::Listener,
                          private EngineMonitor::Listener,
                          private juce::ScrollBar::Listener {
 public:
  explicit ArrangeView(Shell& shell);
  ~ArrangeView() override;

  void paint(juce::Graphics&) override;
  void resized() override;
  void mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails&) override;

  // Horizontal zoom by `factor`, keeping the playhead (when visible) or the centre still.
  void zoomHorizontally(double factor);
  void zoomVertically(int deltaPixels);
  void zoomToFit();
  // Zooms so beats [start, end) fill the lanes, scrolled to `start`.
  void showRange(double start, double end);
  // Track rows as tall as fits every track in the lanes (within the height limits:
  // with many tracks the rows stay at their minimum and not all of them fit).
  void fitTrackHeights();
  // Indices of the first and last track rows wholly in view; {0, -1} when none is.
  std::pair<int, int> rowsInView() const;
  // Scrolls so `beat` (when >= 0) and track row `trackIndex` (when >= 0) are in view.
  void reveal(double beat, int trackIndex);
  // Where the comment's flag is drawn right now (lanes or the comments strip), in
  // this component's coordinates; empty when it is not on screen.
  juce::Rectangle<int> commentArea(const std::string& commentId) const;

 private:
  class Playhead;
  void updateCommentSummary();

  void projectChanged(const ChangeSet& changes, const Project& before) override;
  void viewChanged() override;
  void positionChanged(double beat) override;
  void transportStateChanged() override;
  void scrollBarMoved(juce::ScrollBar* bar, double newRangeStart) override;

  juce::Rectangle<int> timelineArea() const;
  void updateScrollBars();
  void updatePlayhead(bool follow);
  double contentBeats() const;

  Shell& shell_;
  juce::Label snapCaption_;
  juce::ComboBox snap_;
  FlatButton addTrack_{"+ Track"};
  FlatButton comments_;
  FlatButton addComment_{"+ Comment"};
  TimelineRuler ruler_;
  CommentStrip commentStrip_;
  TrackHeaderList headers_;
  ClipCanvas canvas_;
  juce::ScrollBar horizontal_{false};
  juce::ScrollBar vertical_{true};
  std::unique_ptr<Playhead> playhead_;
  bool updatingScrollBars_ = false;
};

}  // namespace maxdaw::ui
