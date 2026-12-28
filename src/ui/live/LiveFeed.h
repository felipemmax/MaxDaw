#pragma once

#include <functional>
#include <map>
#include <string>
#include <vector>

#include <juce_gui_basics/juce_gui_basics.h>

#include "core/live/LiveView.h"

namespace maxdaw::ui {

// Everything that happened to a song, newest at the bottom: what the agents did, what they
// said, what the human wrote to them and what became of it. A line with something to listen to
// plays it when it is clicked.
class LiveFeed final : public juce::Component {
 public:
  LiveFeed();

  void show(const live::Song* song);
  // The id of what plays, for its mark; empty: nothing.
  void setPlaying(const std::string& take);
  std::function<void(const std::string& take)> onPlay;

  // What a message of the human's has come to: "sent", "delivered 14:32", "read by opus".
  static juce::String fate(const live::Message& message);
  juce::String text() const;  // all of it, for tests and for whoever cannot see it

  void resized() override;

 private:
  struct Row {
    live::FeedLine line;
    juce::String text;
    juce::String below;  // small, under a message
    juce::String clock;
    int top = 0;
    int height = 0;
    juce::TextLayout layout;
  };
  class Rows final : public juce::Component {
   public:
    explicit Rows(LiveFeed& owner) : owner_(owner) {}
    void paint(juce::Graphics&) override;
    void mouseMove(const juce::MouseEvent&) override;
    void mouseUp(const juce::MouseEvent&) override;

   private:
    LiveFeed& owner_;
  };
  // Nobody has scrolled up to read something there.
  bool isAtEnd() const;
  void layOut(bool toEnd);
  const Row* rowAt(int y) const;

  juce::Viewport viewport_;
  Rows rows_{*this};
  std::vector<Row> all_;
  std::string shown_;
  std::vector<std::string> song_;  // its names
  std::string playing_;
};

// "14:32", or "25/12 14:32" for another day.
juce::String clockText(std::int64_t ms);

}  // namespace maxdaw::ui
