#pragma once

#include <atomic>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <juce_audio_devices/juce_audio_devices.h>

#include "core/commands/services/DeviceService.h"

namespace maxdaw {

class Engine;

// What the device module drives: implemented by the transport.
class AudioClient {
 public:
  virtual ~AudioClient() = default;
  // Before the first block at these settings. Usually on the message thread; a device
  // the OS restarts may call it from another one.
  virtual void audioStarting(double sampleRate, int blockSize, int outputLatencySamples) = 0;
  // The realtime block. `timeSeconds` is on the clock midiInput is stamped with.
  virtual void audioBlock(float* const* outputs, int numChannels, int numSamples, double sampleRate,
                          double timeSeconds) = 0;
  virtual void audioStopped() = 0;
  // A MIDI input thread.
  virtual void midiInput(const juce::MidiMessage& message, double timeSeconds) = 0;
};

// Audio and MIDI hardware.
//
// Nothing is opened at construction: a host that only edits and renders never
// touches the sound card. start() opens the audio device (WASAPI shared by default)
// and every enabled MIDI input the first time something needs realtime audio:
// transport.play/record, midi.send, device.audio.set, or a visible window.
//
// No audio device (none installed, it cannot be opened, MAXDAW_AUDIO=off, or a
// process without a JUCE message loop such as the unit tests): an internal clock
// thread drives the engine in real time instead, with the output discarded. Transport,
// metering, live MIDI and recording behave the same; only the sound is missing.
// Offline render needs neither.
//
// Settings live in <dataRoot>/devices.json:
//   {"audio": {"type", "output", "sampleRate", "bufferSize"}, "midi": {"disabledInputs": [...]}}
// MIDI inputs are enabled unless listed, so a keyboard plugged in later just works.
//
// Message thread only, except the callbacks JUCE makes.
class DeviceHub final : public DeviceService,
                        private juce::AudioIODeviceCallback,
                        private juce::Thread {
 public:
  // An empty `settingsFile` keeps the settings in memory.
  explicit DeviceHub(std::filesystem::path settingsFile);
  ~DeviceHub() override;

  // --- DeviceService -------------------------------------------------------------------
  json audioDeviceStatus() const override;
  std::vector<std::string> midiInputNames() const override;

  void setClient(AudioClient* client);

  // Makes sure the client is being driven (see the class comment). `clockSampleRate`
  // is the rate of the internal clock when it is the one to run. Idempotent.
  void start(double clockSampleRate);
  // Closes the device and inputs and stops the clock. The client is told.
  void stop();
  bool isRunning() const { return deviceOpen_.load() || isThreadRunning(); }
  bool isDeviceOpen() const { return deviceOpen_.load(); }
  // Restarts the internal clock at another rate (the project's sample rate changed).
  void setClockSampleRate(double sampleRate);

  // {"types": [{"type", "outputs": [...], "defaultOutput"}], "current": {...}}
  json listAudio();
  // Applies the given keys of {type, output, sampleRate, bufferSize}; output "none"
  // closes the device and runs the internal clock. Persists. Throws E_IO / E_NOT_FOUND.
  json configureAudio(const json& params);

  // [{"name", "enabled", "connected", "open", "lastMessageMsAgo", "active"}] — known
  // inputs, connected or remembered as disabled. lastMessageMsAgo is null until the open
  // input delivered a channel message; active means one arrived in the last 300 ms.
  json listMidi();
  // Enables or disables an input by name (case-insensitive, unique substring allowed).
  json setMidiInputEnabled(const std::string& name, bool enabled);

 private:
  // Receives one input's messages (on its MIDI thread) and remembers when the last
  // one arrived, for the activity LED.
  class PortListener final : public juce::MidiInputCallback {
   public:
    explicit PortListener(DeviceHub& hub) : hub_(hub) {}
    void handleIncomingMidiMessage(juce::MidiInput* source, const juce::MidiMessage& message) override;
    // Milliseconds on juce::Time::getMillisecondCounterHiRes; negative = never.
    double lastMessageMs() const { return lastMs_.load(std::memory_order_relaxed); }

   private:
    DeviceHub& hub_;
    std::atomic<double> lastMs_{-1.0};
  };
  struct MidiPort {
    juce::MidiDeviceInfo info;
    std::unique_ptr<PortListener> listener;  // declared first: outlives `input`
    std::unique_ptr<juce::MidiInput> input;
  };

  void audioDeviceIOCallbackWithContext(const float* const* inputs, int numInputs, float* const* outputs,
                                        int numOutputs, int numSamples,
                                        const juce::AudioIODeviceCallbackContext& context) override;
  void audioDeviceAboutToStart(juce::AudioIODevice* device) override;
  void audioDeviceStopped() override;
  void forwardMidi(const juce::MidiMessage& message, double timeSeconds);
  void run() override;

  bool hardwareAllowed() const;
  bool openDevice();
  void closeDevice();
  void startClock(double sampleRate);
  void stopClock();
  void refreshMidiInputs();
  void loadSettings();
  void saveSettings() const;

  std::filesystem::path settingsFile_;
  json audioSettings_ = json::object();
  std::set<std::string> disabledMidi_;
  bool audioDisabledBySetting_ = false;  // output "none"

  std::atomic<AudioClient*> client_{nullptr};
  std::unique_ptr<juce::AudioDeviceManager> manager_;
  bool callbackAdded_ = false;
  std::atomic<bool> deviceOpen_{false};
  std::atomic<double> deviceSampleRate_{0.0};
  std::atomic<double> clockSampleRate_{48000.0};
  std::string lastOpenError_;

  std::map<std::string, MidiPort> midiPorts_;  // by device identifier
  juce::MidiDeviceListConnection midiListConnection_;
  bool midiStarted_ = false;
};

// The device module of an engine. Throws CommandError E_UNSUPPORTED when it has none.
DeviceHub& deviceHub(Engine& engine);

}  // namespace maxdaw
