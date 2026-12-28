#pragma once

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_events/juce_events.h>

#include "core/live/LiveView.h"

namespace maxdaw::ui {

// Plays finished audio files in the live window: what the human asks to hear, and by itself the
// recordings of the agents. It has nothing to do with the engine of any host, so whatever it
// does, no agent notices.
//
// One thread of its own reads, adds up and levels the files ahead of time; the audio device
// only takes what is ready. The device is opened with the first sound and closed when nothing
// has played for a while.
class TakePlayer final : private juce::AudioIODeviceCallback, private juce::Timer {
 public:
  struct Item {
    std::string id;                 // the caller's name for it
    juce::String label;             // "Violas"
    std::vector<live::Take> takes;  // played together, all from their beginning
    bool asked = true;              // by the human; else a recording that plays by itself
    std::vector<std::string> song;  // the keys of the song it belongs to
  };
  struct State {
    std::string id;  // empty: nothing plays
    juce::String label;
    bool asked = false;
    std::vector<std::string> song;
    double position = 0;  // seconds
    double length = 0;
    juce::String next;   // what waits
    juce::String error;  // the last thing that could not be played, or no sound device
  };

  // Without `useDevice` time passes, but nothing is heard.
  explicit TakePlayer(bool useDevice);
  ~TakePlayer() override;
  TakePlayer(const TakePlayer&) = delete;
  TakePlayer& operator=(const TakePlayer&) = delete;

  // At once, instead of what plays.
  void play(Item item);
  // When what plays has ended. Only the newest waits: whoever listens wants to know how the
  // work stands, not to hear every attempt.
  void offer(Item item);
  void stop();                 // and nothing waits any more
  void stopOffered();          // only what plays, or waits, by itself
  void next();                 // on to what waits
  void seek(double seconds);   // in what plays
  void setVolume(double volume);  // 0..1
  State state() const;

  // For tests: what the device would get.
  static constexpr double kRate = 48000;
  void pull(float* const* channels, int numChannels, int numSamples);

 private:
  struct Playing;

  void audioDeviceIOCallbackWithContext(const float* const*, int, float* const* output, int numOutputs, int numSamples,
                                        const juce::AudioIODeviceCallbackContext&) override;
  void audioDeviceAboutToStart(juce::AudioIODevice* device) override;
  void audioDeviceStopped() override {}
  void timerCallback() override;

  void loop();
  std::unique_ptr<Playing> open(const Item& item, double rate);
  void needDevice();  // message thread

  const bool useDevice_;
  std::unique_ptr<juce::AudioDeviceManager> device_;  // message thread
  juce::uint32 silentSince_ = 0;
  juce::uint32 pulledAt_ = 0;

  mutable std::mutex mutex_;
  std::condition_variable wake_;
  bool ending_ = false;
  std::optional<Item> now_;      // to begin at once
  std::optional<Item> waiting_;
  std::optional<double> seek_;
  bool stop_ = false;
  State state_;  // position is counted by the device
  juce::String deviceError_;

  // From the reading thread to the device. `flush_`: what is ready is not wanted any more; the
  // device fades it out and says so by clearing it.
  juce::AbstractFifo fifo_{1 << 15};
  juce::AudioBuffer<float> ready_{2, 1 << 15};
  std::atomic<bool> flush_{false};
  std::atomic<double> rate_{kRate};
  std::atomic<double> volume_{0.8};
  std::atomic<std::int64_t> played_{0};  // samples of the present item that were heard
  float gain_ = 0;                       // device thread: the volume on its way

  std::thread thread_;
};

}  // namespace maxdaw::ui
