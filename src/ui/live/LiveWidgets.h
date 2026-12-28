#pragma once

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include <juce_gui_basics/juce_gui_basics.h>

#include "core/live/LiveView.h"
#include "ui/live/LiveModel.h"
#include "ui/live/TakePlayer.h"

namespace maxdaw::ui {

// "Recordings" with a loudspeaker, crossed out when they are not to be heard.
class SoundButton final : public juce::Button {
 public:
  SoundButton();
  void setOn(bool on);
  bool isOn() const { return on_; }

 private:
  void paintButton(juce::Graphics&, bool highlighted, bool down) override;
  bool on_ = false;
};

// What is being done to the song at this moment, in large letters, how far it is, the step the
// agent says it is at, and what else runs side by side.
class NowPanel final : public juce::Component {
 public:
  void show(const live::Song* song, const LiveModel::Snapshot& snapshot);
  const juce::String& headline() const { return headline_; }
  const juce::String& detail() const { return detail_; }
  // With less than that it says how much more goes on instead of what.
  int heightNeeded() const;
  int leastHeight() const;
  void paint(juce::Graphics&) override;

 private:
  juce::String headline_;
  juce::String detail_;
  juce::String said_;
  juce::StringArray others_;
  double fraction_ = -1;
  bool working_ = false;
  bool recording_ = false;
};

// Names in a row that wrap around; clicking one chooses it: the songs, the finished parts.
// Those for which its height has no room are behind a last one, "+3", that opens a menu. It has
// the lamp when one of them does.
class ChipRow final : public juce::Component {
 public:
  struct Chip {
    std::string id;
    juce::String text;
    bool on = false;
    bool lamp = false;  // something goes on there
    bool operator==(const Chip&) const = default;
  };
  explicit ChipRow(bool playable) : playable_(playable) {}
  void show(const juce::String& caption, std::vector<Chip> chips);
  bool isEmpty() const { return chips_.empty(); }
  int heightFor(int width) const;  // for all of them
  static int heightOfRows(int rows);
  static int rowsIn(int height);
  std::function<void(const std::string& id)> onChoose;

  void paint(juce::Graphics&) override;
  void mouseMove(const juce::MouseEvent&) override;
  void mouseDown(const juce::MouseEvent&) override;
  void mouseUp(const juce::MouseEvent&) override;

 private:
  struct Boxes {
    std::vector<juce::Rectangle<int>> chips;    // as many as there is room for
    std::optional<juce::Rectangle<int>> rest;  // "+3", when some are left out
  };
  Boxes layOut(int width, int rows) const;
  juce::String restText(std::size_t shown) const;
  bool restLamp(std::size_t shown) const;
  void showRest(std::size_t shown, juce::Rectangle<int> at);
  struct Pressed {
    std::string id;  // empty: the rest
    juce::Rectangle<int> box;
  };
  const bool playable_;
  juce::String caption_;
  std::vector<Chip> chips_;
  std::optional<Pressed> pressed_;
};

// What plays and where it is; a click goes to that place.
class PlayBar final : public juce::Component {
 public:
  void show(const TakePlayer::State& state);
  const juce::String& label() const { return state_.label; }
  std::function<void(double seconds)> onSeek;
  void paint(juce::Graphics&) override;
  void mouseDown(const juce::MouseEvent&) override;

 private:
  TakePlayer::State state_;
};

// Asks or tells something, with up to two buttons, below the text where they would leave it no
// room; hidden while empty.
class NoticeBar final : public juce::Component {
 public:
  struct Action {
    juce::String text;
    std::function<void()> run;
  };
  NoticeBar();
  // `key` says what it is about: the same one again leaves the buttons alone. True when it
  // may need another height now.
  bool show(const std::string& key, const juce::String& text, std::vector<Action> actions, double fraction = -1);
  void hide();
  const std::string& key() const { return key_; }
  const juce::String& text() const { return text_; }
  int heightFor(int width) const;
  void press(int button);  // as a click does

  void paint(juce::Graphics&) override;
  void resized() override;

 private:
  int buttonsWidth() const;
  bool isStacked(int width) const;
  std::string key_;
  juce::String text_;
  double fraction_ = -1;
  std::vector<Action> actions_;
  juce::TextButton buttons_[2];
};

}  // namespace maxdaw::ui
