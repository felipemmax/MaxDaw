#include "engine/io/DeviceHub.h"

#include <algorithm>
#include <cmath>

#include "core/commands/CommandError.h"
#include "core/util/AppPaths.h"
#include "core/util/Files.h"
#include "core/util/Text.h"
#include "engine/Engine.h"

namespace maxdaw {

namespace {

constexpr const char* kNoOutput = "none";

std::string toStd(const juce::String& text) { return text.toStdString(); }
juce::String toJuce(const std::string& text) { return juce::String::fromUTF8(text.c_str()); }

double nowSeconds() { return juce::Time::getMillisecondCounterHiRes() * 0.001; }

std::vector<std::string> toStd(const juce::StringArray& names) {
  std::vector<std::string> out;
  for (const auto& name : names) out.push_back(toStd(name));
  return out;
}

}  // namespace

DeviceHub::DeviceHub(std::filesystem::path settingsFile)
    : juce::Thread("MaxDaw internal audio clock"), settingsFile_(std::move(settingsFile)) {
  loadSettings();
}

DeviceHub::~DeviceHub() {
  stop();
  if (manager_ != nullptr && callbackAdded_) manager_->removeAudioCallback(this);
  manager_.reset();
}

void DeviceHub::setClient(AudioClient* client) { client_.store(client); }

bool DeviceHub::hardwareAllowed() const {
  const std::string mode = text::toLower(environmentVariable("MAXDAW_AUDIO"));
  if (mode == "off" || mode == "0" || mode == "none" || mode == "false") return false;
  // juce::AudioDeviceManager needs a message loop to work at all.
  return juce::MessageManager::getInstanceWithoutCreating() != nullptr;
}

// ---------------------------------------------------------------------------------
// settings
// ---------------------------------------------------------------------------------

void DeviceHub::loadSettings() {
  if (settingsFile_.empty()) return;
  std::error_code ec;
  if (!std::filesystem::exists(settingsFile_, ec)) return;
  try {
    const json settings = json::parse(files::readText(settingsFile_));
    if (settings.contains("audio") && settings["audio"].is_object()) audioSettings_ = settings["audio"];
    if (settings.contains("midi") && settings["midi"].is_object())
      for (const auto& name : settings["midi"].value("disabledInputs", json::array()))
        if (name.is_string()) disabledMidi_.insert(name.get<std::string>());
  } catch (const std::exception&) {
    // A damaged settings file must not keep the host from starting: use the defaults.
    audioSettings_ = json::object();
    disabledMidi_.clear();
  }
  audioDisabledBySetting_ = audioSettings_.value("output", std::string()) == kNoOutput;
}

void DeviceHub::saveSettings() const {
  if (settingsFile_.empty()) return;
  json disabled = json::array();
  for (const auto& name : disabledMidi_) disabled.push_back(name);
  const json settings = {{"audio", audioSettings_}, {"midi", {{"disabledInputs", disabled}}}};
  files::createDirectories(settingsFile_.parent_path());
  files::writeTextAtomic(settingsFile_, settings.dump(2) + "\n");
}

// ---------------------------------------------------------------------------------
// audio
// ---------------------------------------------------------------------------------

void DeviceHub::start(double clockSampleRate) {
  clockSampleRate_.store(clockSampleRate > 0 ? clockSampleRate : 48000.0);
  if (hardwareAllowed() && !midiStarted_) {
    midiStarted_ = true;
    refreshMidiInputs();
    midiListConnection_ = juce::MidiDeviceListConnection::make([this] { refreshMidiInputs(); });
  }
  if (isRunning()) return;
  if (hardwareAllowed() && !audioDisabledBySetting_ && openDevice()) return;
  startClock(clockSampleRate_.load());
}

void DeviceHub::stop() {
  stopClock();
  closeDevice();
  midiListConnection_ = {};
  for (auto& port : midiPorts_)
    if (port.second.input != nullptr) port.second.input->stop();
  midiPorts_.clear();
  midiStarted_ = false;
}

void DeviceHub::setClockSampleRate(double sampleRate) {
  if (sampleRate <= 0 || sampleRate == clockSampleRate_.load()) return;
  clockSampleRate_.store(sampleRate);
  if (!isThreadRunning()) return;
  stopClock();
  startClock(sampleRate);
}

bool DeviceHub::openDevice() {
  if (manager_ == nullptr) manager_ = std::make_unique<juce::AudioDeviceManager>();
  manager_->getAvailableDeviceTypes();  // creates the device types on first use

  const std::string type = audioSettings_.value("type", std::string());
  if (!type.empty()) manager_->setCurrentAudioDeviceType(toJuce(type), true);

  juce::AudioDeviceManager::AudioDeviceSetup setup;
  setup.outputDeviceName = toJuce(audioSettings_.value("output", std::string()));
  setup.inputDeviceName = {};
  setup.useDefaultInputChannels = false;
  setup.inputChannels.clear();
  setup.useDefaultOutputChannels = true;
  setup.sampleRate = audioSettings_.value("sampleRate", 0.0);
  setup.bufferSize = audioSettings_.value("bufferSize", 0);

  const juce::String error = manager_->initialise(0, 2, nullptr, true, {}, &setup);
  lastOpenError_ = toStd(error);
  if (!callbackAdded_) {
    manager_->addAudioCallback(this);
    callbackAdded_ = true;
  }
  return manager_->getCurrentAudioDevice() != nullptr;
}

void DeviceHub::closeDevice() {
  if (manager_ != nullptr) manager_->closeAudioDevice();
  deviceOpen_.store(false);
}

void DeviceHub::startClock(double sampleRate) {
  if (isThreadRunning()) return;
  clockSampleRate_.store(sampleRate);
  if (auto* client = client_.load()) client->audioStarting(sampleRate, static_cast<int>(sampleRate / 100.0), 0);
  startThread(juce::Thread::Priority::high);
}

void DeviceHub::stopClock() {
  if (!isThreadRunning()) return;
  stopThread(4000);
  if (auto* client = client_.load()) client->audioStopped();
}

void DeviceHub::run() {
  const double sampleRate = clockSampleRate_.load();
  const int blockSize = std::max(16, static_cast<int>(sampleRate / 100.0));
  const double blockMs = 1000.0 * blockSize / sampleRate;
  juce::AudioBuffer<float> discard(2, blockSize);
  double next = juce::Time::getMillisecondCounterHiRes();
  while (!threadShouldExit()) {
    const double now = juce::Time::getMillisecondCounterHiRes();
    // After a stall (debugger, suspended machine) carry on from now instead of racing to catch up.
    if (now - next > 250.0) next = now;
    while (next <= now && !threadShouldExit()) {
      const juce::ScopedNoDenormals noDenormals;
      if (auto* client = client_.load())
        client->audioBlock(discard.getArrayOfWritePointers(), 2, blockSize, sampleRate, next * 0.001);
      next += blockMs;
    }
    wait(2);
  }
}

void DeviceHub::audioDeviceAboutToStart(juce::AudioIODevice* device) {
  deviceSampleRate_.store(device->getCurrentSampleRate());
  deviceOpen_.store(true);
  if (auto* client = client_.load())
    client->audioStarting(device->getCurrentSampleRate(), device->getCurrentBufferSizeSamples(),
                          device->getOutputLatencyInSamples());
}

void DeviceHub::audioDeviceStopped() {
  deviceOpen_.store(false);
  if (auto* client = client_.load()) client->audioStopped();
}

void DeviceHub::audioDeviceIOCallbackWithContext(const float* const*, int, float* const* outputs, int numOutputs,
                                                 int numSamples, const juce::AudioIODeviceCallbackContext&) {
  const juce::ScopedNoDenormals noDenormals;
  if (auto* client = client_.load()) {
    client->audioBlock(outputs, numOutputs, numSamples, deviceSampleRate_.load(std::memory_order_relaxed),
                       nowSeconds());
    return;
  }
  for (int ch = 0; ch < numOutputs; ++ch)
    if (outputs[ch] != nullptr) juce::FloatVectorOperations::clear(outputs[ch], numSamples);
}

json DeviceHub::audioDeviceStatus() const {
  json status = {{"open", false}};
  juce::AudioIODevice* device = manager_ != nullptr ? manager_->getCurrentAudioDevice() : nullptr;
  if (device != nullptr && deviceOpen_.load()) {
    const double sampleRate = device->getCurrentSampleRate();
    status["open"] = true;
    status["clock"] = "device";
    status["name"] = toStd(device->getName());
    status["type"] = toStd(device->getTypeName());
    status["sampleRate"] = sampleRate;
    status["bufferSize"] = device->getCurrentBufferSizeSamples();
    status["outputChannels"] = device->getActiveOutputChannels().countNumberOfSetBits();
    status["outputLatencyMs"] =
        std::round(10000.0 * device->getOutputLatencyInSamples() / std::max(1.0, sampleRate)) / 10.0;
    status["xruns"] = std::max(0, device->getXRunCount());
    // What this device accepts (in WASAPI shared mode Windows fixes the rate).
    json rates = json::array();
    for (const double rate : device->getAvailableSampleRates()) rates.push_back(rate);
    json sizes = json::array();
    for (const int size : device->getAvailableBufferSizes()) sizes.push_back(size);
    status["sampleRates"] = rates;
    status["bufferSizes"] = sizes;
    return status;
  }
  if (isThreadRunning()) {
    status["clock"] = "internal";
    status["sampleRate"] = clockSampleRate_.load();
    status["note"] = "No audio device is open: the transport runs on an internal clock and nothing is audible.";
  } else {
    status["clock"] = "idle";
    status["note"] = "Not started yet: the device opens on the first transport.play, midi.send or device command.";
  }
  if (!hardwareAllowed()) status["hardware"] = false;
  if (!lastOpenError_.empty()) status["error"] = lastOpenError_;
  return status;
}

json DeviceHub::listAudio() {
  json types = json::array();
  if (hardwareAllowed()) {
    if (manager_ == nullptr) manager_ = std::make_unique<juce::AudioDeviceManager>();
    for (auto* type : manager_->getAvailableDeviceTypes()) {
      type->scanForDevices();
      const juce::StringArray outputs = type->getDeviceNames(false);
      json entry = {{"type", toStd(type->getTypeName())}, {"outputs", toStd(outputs)}};
      const int defaultIndex = type->getDefaultDeviceIndex(false);
      if (defaultIndex >= 0 && defaultIndex < outputs.size()) entry["defaultOutput"] = toStd(outputs[defaultIndex]);
      types.push_back(std::move(entry));
    }
  }
  return json{{"types", types}, {"current", audioDeviceStatus()}};
}

json DeviceHub::configureAudio(const json& params) {
  const json previous = audioSettings_;
  const bool previousDisabled = audioDisabledBySetting_;
  for (const char* key : {"type", "output", "sampleRate", "bufferSize"})
    if (const auto it = params.find(key); it != params.end()) audioSettings_[key] = *it;
  const std::string output = audioSettings_.value("output", std::string());

  if (output == kNoOutput) {
    audioDisabledBySetting_ = true;
    closeDevice();
    saveSettings();
    start(clockSampleRate_.load());
    return audioDeviceStatus();
  }

  const auto restore = [&] {
    audioSettings_ = previous;
    audioDisabledBySetting_ = previousDisabled;
    closeDevice();
    start(clockSampleRate_.load());
  };
  if (!hardwareAllowed()) {
    audioSettings_ = previous;
    throw CommandError(errc::unsupported, "Audio hardware is not available in this host",
                       "It was started with MAXDAW_AUDIO=off or without a message loop; offline render still works.");
  }

  audioDisabledBySetting_ = false;
  if (manager_ == nullptr) manager_ = std::make_unique<juce::AudioDeviceManager>();
  const std::string type = audioSettings_.value("type", std::string());
  juce::AudioIODeviceType* chosenType = nullptr;
  std::vector<std::string> typeNames;
  for (auto* candidate : manager_->getAvailableDeviceTypes()) {
    typeNames.push_back(toStd(candidate->getTypeName()));
    if (!type.empty() && candidate->getTypeName().equalsIgnoreCase(toJuce(type))) chosenType = candidate;
  }
  if (!type.empty() && chosenType == nullptr) {
    restore();
    throw CommandError(errc::notFound, "Unknown audio device type '" + type + "'",
                       "Available types: " + text::join(typeNames, ", ") + ".");
  }
  if (chosenType != nullptr) audioSettings_["type"] = toStd(chosenType->getTypeName());

  stopClock();
  closeDevice();
  const bool opened = openDevice();
  juce::AudioIODevice* device = manager_->getCurrentAudioDevice();
  const bool rightDevice =
      opened && (output.empty() || (device != nullptr && device->getName().equalsIgnoreCase(toJuce(output))));
  if (!rightDevice) {
    const std::string reason = !lastOpenError_.empty() ? lastOpenError_ : std::string("the device could not be opened");
    restore();
    throw CommandError(errc::io, "Could not open audio output '" + (output.empty() ? "default" : output) + "': " + reason,
                       "Run device.audio.list for the exact names; the previous device was restored.");
  }
  if (device != nullptr) {
    // What the device actually accepted may differ from what was asked for.
    if (params.contains("sampleRate") && std::abs(device->getCurrentSampleRate() - params["sampleRate"].get<double>()) > 1.0) {
      const double got = device->getCurrentSampleRate();
      restore();
      throw CommandError(errc::io, "The device does not run at the requested sample rate (it offers " +
                                       text::formatNumber(got) + " Hz)",
                         "In WASAPI shared mode the rate is set in the Windows sound settings.");
    }
  }
  saveSettings();
  return audioDeviceStatus();
}

// ---------------------------------------------------------------------------------
// MIDI
// ---------------------------------------------------------------------------------

void DeviceHub::refreshMidiInputs() {
  const auto available = juce::MidiInput::getAvailableDevices();
  for (auto it = midiPorts_.begin(); it != midiPorts_.end();) {
    const bool present = std::any_of(available.begin(), available.end(), [&](const juce::MidiDeviceInfo& info) {
      return toStd(info.identifier) == it->first;
    });
    it = present ? std::next(it) : midiPorts_.erase(it);
  }
  for (const auto& info : available) {
    MidiPort& port = midiPorts_[toStd(info.identifier)];
    port.info = info;
    const bool enabled = disabledMidi_.count(toStd(info.name)) == 0;
    if (!enabled) {
      if (port.input != nullptr) port.input->stop();
      port.input.reset();
    } else if (port.input == nullptr) {
      if (port.listener == nullptr) port.listener = std::make_unique<PortListener>(*this);
      port.input = juce::MidiInput::openDevice(info.identifier, port.listener.get());
      if (port.input != nullptr) port.input->start();
    }
  }
}

void DeviceHub::PortListener::handleIncomingMidiMessage(juce::MidiInput*, const juce::MidiMessage& message) {
  // Clock, active sensing and other system messages carry nothing for an instrument,
  // and would keep the activity LED lit.
  if (message.getRawDataSize() < 1 || message.getRawData()[0] >= 0xF0) return;
  const double now = juce::Time::getMillisecondCounterHiRes();
  lastMs_.store(now, std::memory_order_relaxed);
  hub_.forwardMidi(message, now * 0.001);
}

void DeviceHub::forwardMidi(const juce::MidiMessage& message, double timeSeconds) {
  if (auto* client = client_.load()) client->midiInput(message, timeSeconds);
}

std::vector<std::string> DeviceHub::midiInputNames() const {
  std::vector<std::string> names;
  if (!hardwareAllowed()) return names;
  for (const auto& info : juce::MidiInput::getAvailableDevices()) names.push_back(toStd(info.name));
  return names;
}

json DeviceHub::listMidi() {
  constexpr double kActiveMs = 300.0;
  json inputs = json::array();
  std::set<std::string> seen;
  const double now = juce::Time::getMillisecondCounterHiRes();
  if (hardwareAllowed()) {
    for (const auto& info : juce::MidiInput::getAvailableDevices()) {
      const std::string name = toStd(info.name);
      seen.insert(name);
      const auto port = midiPorts_.find(toStd(info.identifier));
      const bool open = port != midiPorts_.end() && port->second.input != nullptr;
      const double last = open && port->second.listener != nullptr ? port->second.listener->lastMessageMs() : -1.0;
      const double ago = last < 0 ? -1.0 : std::max(0.0, now - last);
      inputs.push_back({{"name", name},
                        {"enabled", disabledMidi_.count(name) == 0},
                        {"connected", true},
                        {"open", open},
                        {"lastMessageMsAgo", ago < 0 ? json(nullptr) : json(std::round(ago))},
                        {"active", ago >= 0 && ago < kActiveMs}});
    }
  }
  for (const auto& name : disabledMidi_)
    if (seen.count(name) == 0)
      inputs.push_back({{"name", name},
                        {"enabled", false},
                        {"connected", false},
                        {"open", false},
                        {"lastMessageMsAgo", nullptr},
                        {"active", false}});
  return inputs;
}

json DeviceHub::setMidiInputEnabled(const std::string& name, bool enabled) {
  std::vector<std::string> known = midiInputNames();
  for (const auto& disabled : disabledMidi_)
    if (std::find(known.begin(), known.end(), disabled) == known.end()) known.push_back(disabled);

  std::string resolved;
  const std::string wanted = text::toLower(name);
  std::vector<std::string> partial;
  for (const auto& candidate : known) {
    const std::string lower = text::toLower(candidate);
    if (lower == wanted) resolved = candidate;
    if (lower.find(wanted) != std::string::npos) partial.push_back(candidate);
  }
  if (resolved.empty() && partial.size() == 1) resolved = partial.front();
  if (resolved.empty() && partial.size() > 1)
    throw CommandError(errc::invalid, "'" + name + "' matches several MIDI inputs",
                       "Use one of: " + text::join(partial, ", ") + ".");
  // An input that is not plugged in right now: remember the choice under the name given.
  const bool connected = !resolved.empty() && std::find(known.begin(), known.end(), resolved) != known.end() &&
                         [&] {
                           const auto names = midiInputNames();
                           return std::find(names.begin(), names.end(), resolved) != names.end();
                         }();
  if (resolved.empty()) resolved = name;

  if (enabled)
    disabledMidi_.erase(resolved);
  else
    disabledMidi_.insert(resolved);
  saveSettings();
  if (midiStarted_) refreshMidiInputs();
  json result = {{"input", resolved}, {"enabled", enabled}, {"connected", connected}};
  if (!connected)
    result["note"] = "This input is not connected right now; the setting applies when it appears.";
  return result;
}

DeviceHub& deviceHub(Engine& engine) {
  auto* hub = static_cast<DeviceHub*>(engine.devices());
  if (hub == nullptr) throw CommandError(errc::unsupported, "This engine has no device module");
  return *hub;
}

}  // namespace maxdaw
