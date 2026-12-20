#pragma once

#include <memory>
#include <vector>

#include <juce_gui_basics/juce_gui_basics.h>

#include "ui/arrange/TrackHeader.h"
#include "ui/util/Shell.h"

namespace maxdaw::ui {

// The vertical list of track headers, scrolled and zoomed together with the clip
// canvas (UiState::scrollY / trackHeight). Dragging a header reorders tracks.
class TrackHeaderList final : public juce::Component,
                              private Session::Listener,
                              private UiState::Listener,
                              private EngineMonitor::Listener {
 public:
  explicit TrackHeaderList(Shell& shell);
  ~TrackHeaderList() override;

  void paint(juce::Graphics&) override;
  void paintOverChildren(juce::Graphics&) override;
  void resized() override;
  void mouseDown(const juce::MouseEvent&) override;
  void mouseDoubleClick(const juce::MouseEvent&) override;

 private:
  void projectChanged(const ChangeSet& changes, const Project& before) override;
  void selectionChanged() override;
  void viewChanged() override;
  void metersUpdated() override;

  void rebuild();
  void layout();
  void reorderDrag(TrackHeader& header, const juce::MouseEvent& e);
  void reorderEnd(TrackHeader& header, const juce::MouseEvent& e);
  int insertionIndexAt(int y) const;

  Shell& shell_;
  std::vector<std::unique_ptr<TrackHeader>> headers_;
  int insertionIndex_ = -1;
};

}  // namespace maxdaw::ui
