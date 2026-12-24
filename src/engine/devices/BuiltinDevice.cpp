#include "engine/devices/BuiltinDevice.h"

#include <cmath>

#include "core/commands/CommandError.h"

namespace maxdaw::devices {

namespace {

// "440 Hz", "0.25 s", "-6.0 dB": enough digits to tell neighbouring values apart.
juce::String formatValue(float value, const juce::String& unit) {
  const float magnitude = std::abs(value);
  const int decimals = magnitude >= 100.0f ? 0 : magnitude >= 10.0f ? 1 : magnitude >= 1.0f ? 2 : 3;
  juce::String text(value, decimals);
  return unit.isEmpty() ? text : text + " " + unit;
}

}  // namespace

FloatParameter::FloatParameter(const juce::ParameterID& id, const juce::String& name, juce::NormalisableRange<float> range,
                               float defaultValue, juce::String unit)
    : juce::RangedAudioParameter(id, name, juce::AudioProcessorParameterWithIDAttributes().withLabel(unit)),
      range_(std::move(range)),
      unit_(std::move(unit)),
      default_(range_.convertTo0to1(range_.snapToLegalValue(defaultValue))),
      normalised_(default_),
      real_(range_.snapToLegalValue(range_.convertFrom0to1(default_))) {}

void FloatParameter::setValue(float newValue) {
  const float normalised = juce::jlimit(0.0f, 1.0f, newValue);
  normalised_.store(normalised, std::memory_order_relaxed);
  real_.store(range_.snapToLegalValue(range_.convertFrom0to1(normalised)), std::memory_order_relaxed);
}

juce::String FloatParameter::getText(float normalised, int maximumLength) const {
  const juce::String text = formatValue(range_.snapToLegalValue(range_.convertFrom0to1(juce::jlimit(0.0f, 1.0f, normalised))), unit_);
  return maximumLength > 0 ? text.substring(0, maximumLength) : text;
}

float FloatParameter::getValueForText(const juce::String& text) const {
  return range_.convertTo0to1(juce::jlimit(range_.start, range_.end, text.getFloatValue()));
}

juce::AudioProcessor::BusesProperties BuiltinDevice::busesFor(bool instrument, const ExtraBuses& extra) {
  const auto stereo = juce::AudioChannelSet::stereo();
  BusesProperties buses;
  if (!instrument) buses.addBus(true, "Input", stereo, true);
  if (extra.sidechain) buses.addBus(true, "Sidechain", stereo, false);
  buses.addBus(false, "Output", stereo, true);
  for (const auto& name : extra.outputs) buses.addBus(false, juce::String::fromUTF8(name.c_str()), stereo, false);
  return buses;
}

BuiltinDevice::BuiltinDevice(std::string deviceName, std::string displayName, bool instrument, const ExtraBuses& extra)
    : juce::AudioProcessor(busesFor(instrument, extra)),
      deviceName_(std::move(deviceName)),
      displayName_(std::move(displayName)),
      instrument_(instrument) {}

std::string BuiltinDevice::property(std::string_view name) const {
  throw CommandError(errc::notFound, "builtin:" + deviceName_ + " has no property '" + std::string(name) + "'");
}

void BuiltinDevice::setProperty(std::string_view name, const std::string&) {
  throw CommandError(errc::notFound, "builtin:" + deviceName_ + " has no property '" + std::string(name) + "'");
}

bool BuiltinDevice::isBusesLayoutSupported(const BusesLayout& layouts) const {
  const auto stereo = juce::AudioChannelSet::stereo();
  if (layouts.getMainOutputChannelSet() != stereo) return false;
  for (const auto* buses : {&layouts.inputBuses, &layouts.outputBuses})
    for (int i = 1; i < buses->size(); ++i)
      if (const auto& set = buses->getReference(i); !set.isDisabled() && set != stereo) return false;
  if (instrument_) return layouts.getMainInputChannelSet().isDisabled();
  return layouts.getMainInputChannelSet() == stereo;
}

juce::AudioProcessorEditor* BuiltinDevice::createEditor() { return new juce::GenericAudioProcessorEditor(*this); }

FloatParameter* BuiltinDevice::addFloat(const char* id, const char* name, float min, float max, float def, const char* unit,
                                        float centre, float step) {
  juce::NormalisableRange<float> range(min, max, step);
  if (centre > min && centre < max) range.setSkewForCentre(centre);
  auto* param = new FloatParameter(juce::ParameterID{id, 1}, name, range, def, juce::String(unit));
  addParameter(param);
  byId_[id] = param;
  return param;
}

juce::AudioParameterChoice* BuiltinDevice::addChoice(const char* id, const char* name, const juce::StringArray& choices,
                                                     int defaultIndex) {
  auto* param = new juce::AudioParameterChoice(juce::ParameterID{id, 1}, name, choices, defaultIndex);
  addParameter(param);
  byId_[id] = param;
  return param;
}

juce::AudioParameterBool* BuiltinDevice::addBool(const char* id, const char* name, bool def) {
  auto* param = new juce::AudioParameterBool(juce::ParameterID{id, 1}, name, def);
  addParameter(param);
  byId_[id] = param;
  return param;
}

void BuiltinDevice::setPrograms(std::vector<Program> programs) {
  programs_ = std::move(programs);
  currentProgram_ = 0;
  if (!programs_.empty()) setCurrentProgram(0);
}

void BuiltinDevice::resetParameters() {
  for (const auto& [id, param] : byId_) param->setValueNotifyingHost(param->getDefaultValue());
}

void BuiltinDevice::setRealValue(const std::string& id, float value) {
  const auto found = byId_.find(id);
  if (found == byId_.end()) return;
  auto* param = found->second;
  const auto& range = param->getNormalisableRange();
  param->setValueNotifyingHost(range.convertTo0to1(juce::jlimit(range.start, range.end, value)));
}

void BuiltinDevice::setCurrentProgram(int index) {
  if (programs_.empty()) return;
  currentProgram_ = juce::jlimit(0, static_cast<int>(programs_.size()) - 1, index);
  resetParameters();
  for (const auto& [id, value] : programs_[static_cast<std::size_t>(currentProgram_)].values) setRealValue(id, value);
}

const juce::String BuiltinDevice::getProgramName(int index) {
  if (index < 0 || index >= static_cast<int>(programs_.size())) return "Default";
  return juce::String::fromUTF8(programs_[static_cast<std::size_t>(index)].name.c_str());
}

void BuiltinDevice::getStateInformation(juce::MemoryBlock& destData) {
  json state = extraState();
  state["device"] = deviceName_;
  state["program"] = currentProgram_;
  json params = json::object();
  json exact = json::object();
  for (const auto& [id, param] : byId_) {
    params[id] = param->convertFrom0to1(param->getValue());
    exact[id] = param->getValue();
  }
  state["params"] = std::move(params);
  state["normalised"] = std::move(exact);
  const std::string text = state.dump();
  destData.replaceAll(text.data(), text.size());
}

void BuiltinDevice::setStateInformation(const void* data, int sizeInBytes) {
  if (data == nullptr || sizeInBytes <= 0) return;
  const json state = json::parse(static_cast<const char*>(data), static_cast<const char*>(data) + sizeInBytes, nullptr, false);
  if (!state.is_object()) return;  // not ours: keep the current settings

  // Start from the program (or the defaults) so that a state written by an older
  // build, which lacks newer parameters, still gives a defined result.
  const json program = state.value("program", json(0));
  if (!programs_.empty())
    setCurrentProgram(program.is_number_integer() ? program.get<int>() : 0);
  else
    resetParameters();
  if (const auto params = state.find("params"); params != state.end() && params->is_object()) {
    for (const auto& [id, value] : params->items())
      if (value.is_number()) setRealValue(id, value.get<float>());
  }
  // Converting a real-world value back to 0..1 is not exact on a skewed range. The
  // normalised copy makes a restored device bit-identical to the saved one; it is
  // used only where it agrees with "params", which a person may have edited.
  if (const auto exact = state.find("normalised"); exact != state.end() && exact->is_object()) {
    for (const auto& [id, value] : exact->items()) {
      const auto found = byId_.find(id);
      if (found == byId_.end() || !value.is_number()) continue;
      auto* param = found->second;
      const float normalised = juce::jlimit(0.0f, 1.0f, value.get<float>());
      const float current = param->convertFrom0to1(param->getValue());
      const float wanted = param->convertFrom0to1(normalised);
      if (std::abs(current - wanted) <= 1.0e-4f * std::max(1.0f, std::abs(current))) param->setValueNotifyingHost(normalised);
    }
  }
  restoreExtraState(state);
}

}  // namespace maxdaw::devices
