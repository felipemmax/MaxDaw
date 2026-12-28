#pragma once

#include <cstdint>
#include <string>

#include <juce_gui_basics/juce_gui_basics.h>

#include "core/live/LiveView.h"
#include "ui/live/LiveModel.h"

namespace maxdaw::ui {

// The agent, in one place for the whole song however many hosts it works with: what it is doing at
// this moment, what it thinks in its own words (live.say, or its last answer), what comes next, and
// at which step it is. Its light moves while it works, and fills up with a recording.
class LiveThought final : public juce::Component, private juce::Timer {
 public:
  void show(const live::Song* song, const LiveModel::Snapshot& snapshot);
  void setLevel(float level);  // of what is heard

  const juce::String& headline() const { return headline_; }  // "Recording Violas"
  const juce::String& detail() const { return detail_; }      // "bars 1-8 · 50% · opus"
  const juce::String& thought() const { return thought_; }
  const juce::String& next() const { return next_; }

  // With less than that it says less.
  int heightFor(int width) const;
  int leastHeight() const;
  void paint(juce::Graphics&) override;

 private:
  enum class Mood { Quiet, Waits, Thinks, Writes, Records };
  void timerCallback() override;
  bool isLively() const { return mood_ == Mood::Thinks || mood_ == Mood::Writes || mood_ == Mood::Records; }
  juce::Colour colour() const;
  void paintLight(juce::Graphics&, juce::Rectangle<float> area) const;
  juce::String shownThought() const;

  Mood mood_ = Mood::Quiet;
  juce::String headline_;
  juce::String detail_;
  juce::String thought_;
  bool inItsWords_ = false;  // else it is what the agent did last
  juce::String next_;
  juce::StringArray others_;
  int step_ = 0;
  int of_ = 0;
  double fraction_ = -1;
  float level_ = 0;
  double turned_ = 0;      // of the light
  double written_ = 1e9;   // characters of the thought that are there already
};

}  // namespace maxdaw::ui
