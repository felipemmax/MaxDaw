#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_events/juce_events.h>

#include "core/live/LiveView.h"
#include "ui/live/TrackSound.h"

namespace maxdaw::ui {

// Plays audio files in the live window: what the human asks to hear, and by itself the recordings
// of the agents, also one that is still being made: it follows that and waits where there is no
// more of it yet. It has nothing to do with the engine of any host, so whatever it does, no agent
// notices.
//
// The parts of a song play together, and each can be muted or heard alone while they do. With a
// mix of them that one is heard instead, until the human mutes something.
//
// One thread of its own reads, adds up and levels the files ahead of time; the audio device
// only takes what is ready. The device is opened with the first sound and closed when nothing
// has played for a while.
class TakePlayer final : private juce::AudioIODeviceCallback, private juce::Timer {
 public:
  // The lines that the human has muted, and those they want to hear alone.
  struct Hearing {
    std::set<std::string> muted;
    std::set<std::string> soloed;
    bool isAll() const { return muted.empty() && soloed.empty(); }
    bool operator==(const Hearing&) const = default;
  };
  struct Item {
    std::string id;                 // the caller's name for it
    juce::String label;             // "Violas"
    std::vector<live::Take> takes;  // played together, each where it belongs in the song
    bool asked = true;              // by the human; else a recording that plays by itself
    std::vector<std::string> song;  // the keys of the song it belongs to
    // The song itself: what each of the takes is called in Hearing. Without them it plays whatever
    // is muted there.
    std::vector<std::string> lines = {};
    std::optional<live::Take> mix = {};  // of those lines
    double startAt = 0;                  // where in the song to begin, in seconds
    // Those of `takes` that no file has as a whole: tracks of a project, by the id of the take.
    std::map<std::string, std::shared_ptr<const TrackSound>> tracks = {};
    std::optional<Hearing> hearing = {};  // from when it begins; else what hear() said last
    // One recording can be that of several lines: here by the one that it has in `lines`, itself
    // among them. It is silent when all of them are muted, and heard alone with any of them.
    std::map<std::string, std::set<std::string>> with = {};
  };
  struct State {
    std::string id;  // empty: nothing plays
    juce::String label;
    bool asked = false;
    std::vector<std::string> song;
    double position = 0;  // seconds
    double length = 0;
    double from = 0;      // where in the song it begins: `position` later is what is heard
    bool parts = false;   // its lines are heard, one by one, not the mix of them
    bool waits = false;   // for the recording to go on
    float level = 0;      // of what is heard at this moment, 0..1
    std::map<std::string, float> levels;  // of each line, or of the one take by its id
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
  // When what plays has ended, or when the human has not asked for that and heard some of it.
  // Only the newest waits: whoever listens wants to know how the work stands, not to hear every
  // attempt.
  void offer(Item item);
  // What plays by itself goes on from where it is, but as `item`: the same recording, with other
  // things beside it. One that waits goes on waiting, as `item`. Nothing happens to anything else.
  void exchange(Item item);
  void stop();                 // and nothing waits any more
  void stopOffered();          // only what plays, or waits, by itself
  void next();                 // on to what waits
  void seek(double seconds);      // in what plays
  void seekSong(double seconds);  // the same, where in the song: also while it is still being opened
  void hear(Hearing hearing);  // from now on, also in what plays, without a stop
  void setVolume(double volume);  // 0..1
  State state() const;

  // For tests: what the device would get.
  static constexpr double kRate = 48000;
  static constexpr double kLeastHeardSec = 8;  // of a recording, before the next one takes its place
  void pull(float* const* channels, int numChannels, int numSamples);

 private:
  struct Playing;
  // How loud it is at a moment that is still to be heard.
  struct Level {
    std::int64_t at = 0;
    float all = 0;
    std::vector<float> lines;
  };

  struct Seek {
    double to = 0;
    bool inSong = false;
  };

  void audioDeviceIOCallbackWithContext(const float* const*, int, float* const* output, int numOutputs, int numSamples,
                                        const juce::AudioIODeviceCallbackContext&) override;
  void audioDeviceAboutToStart(juce::AudioIODevice* device) override;
  void audioDeviceStopped() override {}
  void timerCallback() override;

  void loop();
  std::unique_ptr<Playing> open(const Item& item, double rate);
  bool isWanted();  // reading thread: nothing else has been asked for meanwhile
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
  std::optional<Seek> seek_;
  std::optional<Hearing> hear_;
  bool stop_ = false;
  std::deque<Level> levels_;
  std::vector<std::string> levelNames_;
  State state_;  // position is counted by the device
  juce::String deviceError_;

  // From the reading thread to the device. `flush_`: what is ready is not wanted any more; the
  // device fades it out and says so by clearing it.
  juce::AbstractFifo fifo_{1 << 15};
  juce::AudioBuffer<float> ready_{2, 1 << 15};
  std::atomic<bool> flush_{false};
  std::atomic<bool> dry_{false};  // there is no more of a recording yet
  std::atomic<double> rate_{kRate};
  std::atomic<double> volume_{0.8};
  std::atomic<std::int64_t> played_{0};  // samples of the present item that were heard
  float gain_ = 0;                       // device thread: the volume on its way

  std::thread thread_;
};

}  // namespace maxdaw::ui
