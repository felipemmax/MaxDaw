#pragma once

#include <functional>
#include <string>

#include <juce_gui_basics/juce_gui_basics.h>

#include "ui/util/Shell.h"
#include "ui/util/Widgets.h"

namespace maxdaw::ui {

// One row of the track list: name, mute/solo/arm, instrument and FX buttons, volume,
// pan and a meter. It keeps only the track id; everything it shows is read from the
// session in refresh(), and every control runs a command.
class TrackHeader final : public juce::Component {
 public:
  TrackHeader(Shell& shell, std::string trackId);

  const std::string& trackId() const { return trackId_; }
  void refresh();
  void feedMeter(EngineMonitor::Levels levels) { meter_.feed(levels.left, levels.right); }

  // Reordering is the list's business: it is told about drags that start on the row.
  std::function<void(TrackHeader&, const juce::MouseEvent&)> onReorderDrag;
  std::function<void(TrackHeader&, const juce::MouseEvent&)> onReorderEnd;

  void paint(juce::Graphics&) override;
  void paintOverChildren(juce::Graphics&) override;
  void resized() override;
  void mouseDown(const juce::MouseEvent&) override;
  void mouseDrag(const juce::MouseEvent&) override;
  void mouseUp(const juce::MouseEvent&) override;

 private:
  // Open comments shown as a badge: how many, and in which colour.
  struct Badge {
    int count = 0;
    juce::Colour colour;
    bool operator==(const Badge&) const = default;
  };

  const Track* track() const { return shell_.project().findTrack(trackId_); }
  void setFlag(const char* key, bool value);
  void commit(const char* key, double value);  // a slider was moved
  void endGesture();
  void showContextMenu();
  void addCommentItems(juce::PopupMenu& menu);
  void showTrackComments();

  Shell& shell_;
  std::string trackId_;
  int index_ = 0;
  juce::Colour colour_;
  juce::Label name_;
  ToggleChip mute_{"M", juce::Colour(0xff5b8def)};
  ToggleChip solo_{"S", juce::Colour(0xffe9b949)};
  ToggleChip arm_{"R", juce::Colour(0xffe5484d)};
  FlatButton instrument_;
  FlatButton instrumentMenu_;
  FlatButton fx_;
  juce::Slider volume_;
  juce::Slider pan_;
  juce::Label volumeText_;
  LevelMeter meter_;
  std::string gesture_;
  bool dragging_ = false;
  // On the track (any anchor), on its instrument, on its effects.
  Badge trackBadge_, instrumentBadge_, fxBadge_;
  juce::Rectangle<int> trackBadgeArea_;  // empty when the track has no open comment
};

}  // namespace maxdaw::ui
