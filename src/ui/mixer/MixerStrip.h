#pragma once

#include <string>

#include <juce_gui_basics/juce_gui_basics.h>

#include "ui/mixer/StripRows.h"
#include "ui/util/Shell.h"
#include "ui/util/Widgets.h"

namespace maxdaw::ui {

// One channel of the mixer: a track, or the master when the id is "master".
// Like the track header it only keeps the id and reads everything else in refresh().
class MixerStrip final : public juce::Component {
 public:
  static constexpr int kWidth = 98;

  MixerStrip(Shell& shell, std::string id);

  const std::string& id() const { return id_; }
  bool isMaster() const { return id_ == kMasterId; }
  void refresh();
  void feedMeter(EngineMonitor::Levels levels) { meter_.feed(levels.left, levels.right); }

  void paint(juce::Graphics&) override;
  void resized() override;
  void mouseDown(const juce::MouseEvent&) override;

 private:
  const Track* track() const { return shell_.project().findTrack(id_); }
  void setFlag(const char* key, bool value);
  void commitVolume();
  void commit(const char* command, json params);  // a slider was moved
  void endGesture();
  void fxRowClicked(int index, const juce::MouseEvent& e);
  void sendRowClicked(int index, const juce::MouseEvent& e);
  void showAddSendMenu();
  void rebuildOutputChoices();

  Shell& shell_;
  std::string id_;
  juce::Colour colour_;
  juce::String name_;
  juce::ComboBox output_;
  std::vector<std::string> outputIds_;
  juce::Label fxCaption_, sendCaption_;
  StripRows fx_;
  StripRows sends_;
  juce::Slider pan_;
  ToggleChip mute_{"M", juce::Colour(0xff5b8def)};
  ToggleChip solo_{"S", juce::Colour(0xffe9b949)};
  ToggleChip arm_{"R", juce::Colour(0xffe5484d)};
  juce::Slider fader_;
  LevelMeter meter_{true};
  juce::Label volumeText_;
  std::string gesture_;
  int commentCount_ = 0;  // open comments on this track (or the master)
  juce::Colour commentColour_;
};

}  // namespace maxdaw::ui
