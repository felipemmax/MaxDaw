#pragma once

#include <map>
#include <memory>
#include <vector>

#include <juce_gui_basics/juce_gui_basics.h>

#include "ui/util/Shell.h"
#include "ui/util/Widgets.h"

namespace maxdaw::ui {

// Audio output and MIDI inputs. Everything shown comes from device.audio.list /
// device.audio.status / device.midi.list and every change is device.audio.set /
// device.midi.set, so an agent can do (and sees) exactly the same.
class DeviceSettingsDialog final : public juce::Component, private juce::Timer {
 public:
  explicit DeviceSettingsDialog(Shell& shell);
  ~DeviceSettingsDialog() override;

  void paint(juce::Graphics&) override;
  void resized() override;

 private:
  class MidiRow;

  void timerCallback() override;
  void reloadAudio();
  void fillOutputs();
  void applyAudio();
  void refreshStatus();
  void refreshMidi();

  Shell& shell_;
  juce::Label audioTitle_, typeCaption_, outputCaption_, rateCaption_, bufferCaption_, status_;
  juce::ComboBox type_, output_, rate_, buffer_;
  FlatButton apply_{"Apply"};
  juce::Label midiTitle_, midiHint_;
  juce::Viewport midiViewport_;
  juce::Component midiHolder_;
  std::vector<std::unique_ptr<MidiRow>> midiRows_;
  json audioList_ = json::object();
  bool audioAvailable_ = false;
  // Per input: the last value of whatever activity counter the engine reports.
  std::map<std::string, double> lastActivity_;
};

}  // namespace maxdaw::ui
