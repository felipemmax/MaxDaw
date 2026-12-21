#pragma once

#include <optional>

#include <juce_gui_basics/juce_gui_basics.h>

#include "ui/util/Shell.h"

namespace maxdaw::ui {

// Bars and beats, markers and the loop region. The top strip is the loop lane (drag
// to set the region, drag an end to adjust it); a click below it moves the playhead,
// and Shift+drag there sets a time selection that covers no track (the whole project).
class TimelineRuler final : public juce::Component, private Session::Listener, private UiState::Listener {
 public:
  explicit TimelineRuler(Shell& shell);
  ~TimelineRuler() override;

  void paint(juce::Graphics&) override;
  void mouseDown(const juce::MouseEvent&) override;
  void mouseDrag(const juce::MouseEvent&) override;
  void mouseUp(const juce::MouseEvent&) override;
  void mouseMove(const juce::MouseEvent&) override;
  void mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails&) override;

  static constexpr int kLoopLaneHeight = 11;

 private:
  enum class Drag { None, Seek, LoopNew, LoopStart, LoopEnd, TimeSelect };

  void projectChanged(const ChangeSet& changes, const Project& before) override;
  void viewChanged() override { repaint(); }
  void selectionChanged() override { repaint(); }
  double snapped(const juce::MouseEvent& e) const;
  Drag loopHandleAt(juce::Point<int> point) const;
  const Marker* markerAt(int x) const;
  void showMenu(const juce::MouseEvent& e);

  Shell& shell_;
  Drag drag_ = Drag::None;
  double dragAnchor_ = 0;
  std::optional<std::pair<double, double>> previewLoop_;
};

}  // namespace maxdaw::ui
