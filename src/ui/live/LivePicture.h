#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <juce_gui_basics/juce_gui_basics.h>

#include "core/live/LiveView.h"
#include "ui/live/LiveModel.h"

namespace maxdaw::ui {

// The song at a glance: a lane for every track of every host that works on it, the notes in
// it, what the agent has just changed lighting up, and the recording that sweeps across. A
// song made of many small projects, one per instrument, builds up here part by part.
//
// Dragging over the lanes selects a stretch to talk about.
class LivePicture final : public juce::Component, private juce::Timer {
 public:
  struct Lane {
    long long pid = 0;
    int number = 0;     // which project of that host: HostSeen::number
    std::string track;  // id
    std::string key;    // of what it is a lane, also when another host goes on with it
    juce::String name;
    juce::Colour colour;
    std::shared_ptr<const Project> project;
    const Track* data = nullptr;  // in `project`
    std::string take;             // id of what can be heard of it; empty: nothing
  };

  LivePicture();

  void show(const live::Song* song, const LiveModel::Snapshot& snapshot);
  // How high it wants to be so that every lane can be read.
  int heightNeeded() const;
  // What the human has selected: "Violas, bars 5-8". Empty: nothing.
  juce::String about() const;
  void clearSelection();
  bool isDragging() const { return anchor_.has_value(); }
  const std::vector<Lane>& lanes() const { return lanes_; }

  std::function<void()> onSelection;
  std::function<void(const std::string& take)> onPlay;

  void paint(juce::Graphics&) override;
  void paintOverChildren(juce::Graphics&) override;
  void resized() override;
  void mouseDown(const juce::MouseEvent&) override;
  void mouseDrag(const juce::MouseEvent&) override;
  void mouseUp(const juce::MouseEvent&) override;
  void mouseMove(const juce::MouseEvent&) override;

 private:
  // The part that changes seldom, kept as an image.
  class Notes final : public juce::Component {
   public:
    explicit Notes(LivePicture& owner) : owner_(owner) { setInterceptsMouseClicks(false, false); }
    void paint(juce::Graphics&) override;

   private:
    LivePicture& owner_;
  };
  // Lanes come and go while the human points at some, and their tempo changes: the bars they
  // meant stay the same.
  struct Selection {
    std::vector<std::string> lanes;  // Lane::key
    std::string of;                  // the one where it began, whose beats these are
    std::shared_ptr<const Project> project;  // that lane's
    double from = 0;                 // the same as `to`: all of the lanes
    double to = 0;
  };
  struct Glow {
    long long pid = 0;
    std::vector<std::string> tracks;
    std::vector<std::string> clips;
    std::int64_t at = 0;
  };
  struct Sweep {
    long long pid = 0;
    double from = 0;  // seconds
    double to = 0;
    double at = 0;
    double shown = 0;  // moves towards `at`
  };

  void timerCallback() override;
  juce::Rectangle<int> laneArea(int index) const;
  int laneAt(int y) const;
  int laneOf(const std::string& key) const;  // -1: it is gone
  float xOf(double seconds) const;
  double secondsAt(int x) const;
  // The bar lines around a moment, in beats of the lane's own project.
  juce::Range<double> barAround(int lane, double seconds) const;
  // Finds in `lanes`, which are to be shown now, what `selection` had among those before.
  void carryOver(Selection& selection, const std::vector<Lane>& lanes) const;
  void select(juce::Point<int> to);
  void paintLane(juce::Graphics&, const Lane& lane, juce::Rectangle<int> area, bool even) const;
  void paintRuler(juce::Graphics&) const;

  Notes notes_{*this};
  std::vector<Lane> lanes_;
  std::shared_ptr<const Project> ruler_;  // whose bars are numbered
  std::vector<Glow> glows_;
  std::vector<Sweep> sweeps_;
  double length_ = 0;  // seconds
  std::string shown_;  // what notes_ has painted
  std::optional<Selection> selection_;
  std::optional<Selection> anchor_;  // where the mouse went down: one lane
  juce::Point<int> pressed_;
};

}  // namespace maxdaw::ui
