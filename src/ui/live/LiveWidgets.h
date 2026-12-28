#pragma once

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include <juce_gui_basics/juce_gui_basics.h>

#include "core/live/LiveView.h"
#include "ui/live/TakePlayer.h"

namespace maxdaw::ui {

// Turns something on or off, with a lamp that is lit while it is on.
class LampButton final : public juce::Button {
 public:
  struct Words {
    juce::String on;  // what it says when the mouse is over it
    juce::String off;
  };
  LampButton(const juce::String& text, juce::Colour colour, Words words);
  void setOn(bool on);
  bool isOn() const { return on_; }
  // Something is heard through it at this moment: the lamp beats.
  void setBusy(bool busy);
  int widthNeeded() const;

 private:
  void paintButton(juce::Graphics&, bool highlighted, bool down) override;
  const juce::Colour colour_;
  const Words words_;
  bool on_ = false;
  bool busy_ = false;
};

// Names in a row that wrap around; clicking one chooses it: the songs.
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
  void show(const juce::String& caption, std::vector<Chip> chips);
  bool isEmpty() const { return chips_.empty(); }
  const std::vector<Chip>& chips() const { return chips_; }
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
