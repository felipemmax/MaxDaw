#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <vector>

#include <juce_audio_basics/juce_audio_basics.h>

#include "engine/graph/PlaybackGraph.h"
#include "engine/graph/SpscQueue.h"

namespace maxdaw {

// A MIDI message captured while recording, placed on the timeline. In beats, converted
// with the tempo map that was playing when it was captured, so a tempo or sample-rate
// change later in the take leaves it where it was played.
struct RecordedMidi {
  double beat = 0;
  std::uint8_t size = 3;
  std::array<std::uint8_t, 3> data{};
};

// The realtime front of the engine: owns the transport position and runs the current
// PlaybackGraph block by block. One thread at a time calls process() (the audio
// device callback, the internal clock thread, or a test); the message thread steers
// it through a lock-free command queue and swaps graphs in atomically.
//
// process() never locks, allocates or touches the Session. Old graphs travel back to
// the message thread, which is the only place they are released.
//
// Loop: while playing (and not recording) the position wraps from the loop end to
// the loop start inside the block, sample-accurately; every sounding sequence note is
// released at the wrap and controllers are chased at the loop start.
// Recording: the loop is ignored while recording, the transport runs on linearly.
class Player {
 public:
  Player();
  ~Player();
  Player(const Player&) = delete;
  Player& operator=(const Player&) = delete;

  // --- message thread --------------------------------------------------------------
  // Publishes a graph. The processing thread picks it up at its next block; without
  // one attached it is installed immediately.
  void setGraph(std::shared_ptr<const PlaybackGraph> graph);
  // The most recently published graph.
  std::shared_ptr<const PlaybackGraph> graph() const { return latest_; }
  // Releases graphs the processing thread has finished with.
  void collectGarbage();

  void play(std::optional<double> fromBeat = std::nullopt);
  // Plays from `prerollBeat` with the metronome forced on until `startBeat`, and
  // records live input from `startBeat` on.
  void record(double startBeat, double prerollBeat);
  void stop();
  void seek(double beat);
  void setMetronome(bool enabled, float gain);
  // Note-on now on one track's instrument, note-off after `seconds`.
  void audition(std::uint64_t track, int pitch, int velocity, double seconds);
  void panic();
  // Waits until the processing thread has executed every command sent so far and
  // published the result, so isPlaying()/positionBeats() reflect them (runs them inline
  // when no thread is attached). False on timeout.
  bool sync(int timeoutMs = 250);

  // Exclusive access for an offline render: after suspend() returns the processing
  // thread outputs silence and uses neither a graph nor a processor. Live input that
  // arrives meanwhile is discarded, and the first block after resume() sends a panic,
  // so a key released during the render does not leave its note hanging.
  void suspend();
  void resume();

  // Whether a processing thread is calling process(). Set by whoever owns that thread.
  void setAttached(bool attached);
  bool attached() const { return attached_.load(); }
  void setOutputLatency(int samples) { outputLatency_.store(samples); }

  bool popRecorded(RecordedMidi& event) { return recorded_.pop(event); }

  // --- any thread -----------------------------------------------------------------
  bool isPlaying() const { return playingPublished_.load(std::memory_order_relaxed); }
  bool isRecording() const { return recordingPublished_.load(std::memory_order_relaxed); }
  double positionBeats() const { return beatPublished_.load(std::memory_order_relaxed); }
  // Counts position jumps made by the processing thread itself (loop wraps).
  std::uint32_t wrapCount() const { return wraps_.load(std::memory_order_relaxed); }
  // Live MIDI from an input device (any thread; callers are serialised internally).
  // `timeSeconds` is on the clock that process() is given.
  void pushLiveMidi(const juce::MidiMessage& message, double timeSeconds);

  // --- processing thread ------------------------------------------------------------
  // Fills `outputs` (any channel count; the mix goes to the first two) with the next
  // `numSamples`. `blockTimeSeconds` is the time of the block's start on the clock
  // live MIDI is stamped with; it only serves to spread input events over the block.
  void process(float* const* outputs, int numChannels, int numSamples, double sampleRate, double blockTimeSeconds);

 private:
  struct Command {
    enum class Type { Play, Record, Stop, Seek, Metronome, Audition, Panic };
    Type type = Type::Stop;
    double a = 0;
    double b = 0;
    std::uint64_t track = 0;
    int i1 = 0;
    int i2 = 0;
    bool flag = false;
  };
  struct LiveItem {
    double time = 0;
    std::uint8_t size = 3;
    std::array<std::uint8_t, 3> data{};
  };
  struct PendingOff {
    std::uint64_t track = 0;
    std::uint8_t pitch = 0;
    std::int64_t remaining = 0;
    bool used = false;
  };

  void send(const Command& command);
  void pump();  // graph swap + commands; processing thread, or message thread when detached
  void execute(const Command& command);
  void publish();
  // False when this block's live events are full (the event is not added).
  bool addLive(std::uint64_t track, int offset, std::uint8_t status, std::uint8_t d1, std::uint8_t d2,
               std::uint8_t size = 3);
  // Empties the live input queue unplayed; the next block that plays sends a panic.
  void discardLiveInput();
  void renderClick(float* left, float* right, int numSamples, std::int64_t position, bool playing);

  // Message thread.
  std::shared_ptr<const PlaybackGraph> latest_;
  std::vector<std::shared_ptr<const PlaybackGraph>> keepAlive_;
  std::atomic<std::uint64_t> commandsSent_{0};

  // Shared.
  std::atomic<const PlaybackGraph*> pending_{nullptr};
  std::atomic<const PlaybackGraph*> retired_{nullptr};
  SpscQueue<Command, 256> commands_;
  std::atomic<std::uint64_t> commandsDone_{0};
  // commandsDone_ as of the last publish(): what isPlaying() and friends already show.
  std::atomic<std::uint64_t> commandsPublished_{0};
  SpscQueue<LiveItem, 2048> liveIn_;
  juce::SpinLock liveProducers_;
  SpscQueue<RecordedMidi, 8192> recorded_;
  std::atomic<bool> attached_{false};
  std::atomic<bool> suspended_{false};
  std::atomic<bool> processing_{false};
  std::atomic<int> outputLatency_{0};
  std::atomic<bool> playingPublished_{false};
  std::atomic<bool> recordingPublished_{false};
  std::atomic<double> beatPublished_{0.0};
  std::atomic<std::uint32_t> wraps_{0};

  // Processing thread (or the message thread while detached).
  const PlaybackGraph* current_ = nullptr;
  std::int64_t position_ = 0;
  bool playing_ = false;
  bool recording_ = false;
  std::int64_t recordFrom_ = 0;
  std::int64_t clickForcedUntil_ = std::numeric_limits<std::int64_t>::min();
  bool jumped_ = false;
  bool release_ = false;
  bool panic_ = false;
  bool liveLost_ = false;  // live input was discarded unplayed
  bool graphChanged_ = false;
  bool metronome_ = false;
  float metronomeGain_ = 0.5f;
  int clickRemaining_ = 0;
  int clickLength_ = 0;
  double clickPhase_ = 0;
  double clickStep_ = 0;
  float clickLevel_ = 0;
  std::array<PendingOff, 64> pendingOffs_{};
  std::array<LiveMidiEvent, 512> live_{};
  int numLive_ = 0;
  std::array<float, 2048> mixLeft_{};
  std::array<float, 2048> mixRight_{};
};

}  // namespace maxdaw
