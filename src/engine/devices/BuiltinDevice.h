#pragma once

#include <atomic>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <juce_audio_processors/juce_audio_processors.h>

#include "core/Json.h"

// Base class of the built-in devices ("builtin:<name>"). A device is an ordinary
// juce::AudioProcessor, so the plugin host and the graph treat it exactly like a
// hosted plugin: real parameters, factory programs, opaque state, an editor.
//
// Rules every device follows:
//   * deterministic: no unseeded randomness and no wall-clock state; after reset()
//     the same input produces the same output, so offline renders are reproducible;
//   * stereo main output; effects take a stereo main input, instruments none;
//   * a sidechain input or extra outputs are stereo too and off by default; with all of
//     them off a device sounds as if it had none;
//   * state is a small JSON document {"device", "program", "params": {id: value}}
//     in real-world units, so it stays readable and survives added parameters
//     (plus the exact 0..1 values, so a reloaded project renders identically).

namespace maxdaw::devices {

// A continuous parameter whose real-world value is a pure function of its 0..1
// value. juce::AudioParameterFloat keeps the real value instead, so its default
// (0.002 s) and the same setting restored from a state (0.00199999986 s) differ in
// the last bit and a reloaded project would not render bit-identically.
class FloatParameter final : public juce::RangedAudioParameter {
 public:
  FloatParameter(const juce::ParameterID& id, const juce::String& name, juce::NormalisableRange<float> range, float defaultValue,
                 juce::String unit);

  float get() const noexcept { return real_.load(std::memory_order_relaxed); }

  float getValue() const override { return normalised_.load(std::memory_order_relaxed); }
  void setValue(float newValue) override;
  float getDefaultValue() const override { return default_; }
  juce::String getText(float normalised, int maximumLength) const override;
  float getValueForText(const juce::String& text) const override;
  const juce::NormalisableRange<float>& getNormalisableRange() const override { return range_; }

 private:
  juce::NormalisableRange<float> range_;
  juce::String unit_;
  float default_;
  std::atomic<float> normalised_;
  std::atomic<float> real_;
};

// One factory program: the device's defaults with these parameters changed.
struct Program {
  std::string name;
  std::vector<std::pair<std::string, float>> values;  // param id -> real-world value
  std::string description;                            // for the instrument library
  std::vector<std::string> tags;
  int rangeLow = 0;  // useful playing range, MIDI notes
  int rangeHigh = 127;
};

// Buses of a device beyond its main ones (engine/plugins/PluginBuses.h turns them on).
struct ExtraBuses {
  bool sidechain = false;            // effects: a sidechain input
  std::vector<std::string> outputs;  // instruments: names of outputs 2, 3, ...
};

class BuiltinDevice : public juce::AudioProcessor {
 public:
  BuiltinDevice(std::string deviceName, std::string displayName, bool instrument, const ExtraBuses& extra = {});

  const std::string& deviceName() const { return deviceName_; }  // "synth" in "builtin:synth"
  bool isInstrument() const { return instrument_; }
  const std::vector<Program>& programs() const { return programs_; }

  // Settings that are not numbers (the sampler's file). Listed after the numeric
  // parameters by plugin.params and set with plugin.setParam --valueText.
  virtual std::vector<std::string> propertyNames() const { return {}; }
  virtual std::string property(std::string_view name) const;
  // Throws CommandError (E_NOT_FOUND unknown property, E_IO / E_INVALID bad value).
  virtual void setProperty(std::string_view name, const std::string& value);

  // --- juce::AudioProcessor ------------------------------------------------------
  const juce::String getName() const override { return juce::String::fromUTF8(displayName_.c_str()); }
  bool acceptsMidi() const override { return instrument_; }
  bool producesMidi() const override { return false; }
  bool isMidiEffect() const override { return false; }
  double getTailLengthSeconds() const override { return 0.0; }
  bool isBusesLayoutSupported(const BusesLayout& layouts) const override;
  void releaseResources() override {}

  bool hasEditor() const override { return true; }
  juce::AudioProcessorEditor* createEditor() override;

  int getNumPrograms() override { return programs_.empty() ? 1 : static_cast<int>(programs_.size()); }
  int getCurrentProgram() override { return currentProgram_; }
  void setCurrentProgram(int index) override;
  const juce::String getProgramName(int index) override;
  void changeProgramName(int, const juce::String&) override {}

  void getStateInformation(juce::MemoryBlock& destData) override;
  void setStateInformation(const void* data, int sizeInBytes) override;

 protected:
  // Parameters are created in the constructor of the concrete device. `unit` is
  // appended to the displayed text ("440 Hz"); `centre` > 0 skews the range so that
  // value sits in the middle of the control (frequencies, times).
  FloatParameter* addFloat(const char* id, const char* name, float min, float max, float def, const char* unit = "",
                           float centre = 0.0f, float step = 0.0f);
  juce::AudioParameterChoice* addChoice(const char* id, const char* name, const juce::StringArray& choices,
                                        int defaultIndex);
  juce::AudioParameterBool* addBool(const char* id, const char* name, bool def);
  void setPrograms(std::vector<Program> programs);

  // Extra, non-parameter state of the concrete device (merged into the state JSON).
  virtual json extraState() const { return json::object(); }
  virtual void restoreExtraState(const json&) {}

 private:
  static BusesProperties busesFor(bool instrument, const ExtraBuses& extra);
  void resetParameters();
  void setRealValue(const std::string& id, float value);

  std::string deviceName_;
  std::string displayName_;
  bool instrument_;
  std::vector<Program> programs_;
  int currentProgram_ = 0;
  std::map<std::string, juce::RangedAudioParameter*> byId_;
};

// The catalogue of built-in devices.
struct DeviceInfo {
  std::string name;         // "synth"
  std::string displayName;  // "MaxDaw Synth"
  bool instrument = false;
  std::string description;
};
const std::vector<DeviceInfo>& builtinDevices();
// nullptr for an unknown name.
std::unique_ptr<BuiltinDevice> createBuiltinDevice(std::string_view name);

}  // namespace maxdaw::devices
