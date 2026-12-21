#pragma once

#include <atomic>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <juce_events/juce_events.h>

#include "core/commands/services/TransportService.h"
#include "core/session/Session.h"
#include "engine/graph/AudioFilePool.h"
#include "engine/graph/Player.h"
#include "engine/io/DeviceHub.h"
#include "engine/io/ProcessorPreparer.h"
#include "engine/plugins/PluginInstances.h"

namespace maxdaw {

class Engine;

// The transport module: keeps a PlaybackGraph compiled from the session's project,
// runs it through a Player, and implements play / stop / seek / record.
//
// Graph upkeep (message thread): every committed change is looked at through its
// ChangeSet. Marker- and comment-only changes (ChangeSet::audible() false, loop
// unchanged) compile nothing and touch no plugin; a loop change, a fader move or a
// note drag recompiles, but only the tracks whose clips changed have their events
// rebuilt (the rest are shared with the previous graph), so a recompile per mouse
// move is cheap. Plugin instances are synchronised and prepared before a graph that
// uses them is published.
//
// Recording: transport.record plays from the start position (after an optional
// count-in, during which the metronome is forced on and the transport runs through
// the bars before the start) and captures live MIDI from every enabled input. All
// armed tracks record the same performance. stop() commits ONE undo step that adds a
// MIDI clip to each track that was armed when recording started (see Recorder.h for
// what the clip holds). The loop is ignored while recording: the transport runs on
// linearly. Recorded times are corrected for the output latency of the device and of
// the graph, because that is when the player heard what they played to.
//
// Without a DeviceHub (unit tests) nothing drives the Player: the owner of the
// Transport calls player().process() itself.
class Transport final : public TransportService, private Session::Listener, private AudioClient, private juce::Timer {
 public:
  static constexpr int kBlockSize = 512;  // the largest block a graph is asked to process

  // `instances` and `devices` may be nullptr; both must outlive the transport.
  Transport(Session& session, PluginInstances* instances, DeviceHub* devices);
  ~Transport() override;

  // --- TransportService ---------------------------------------------------------------
  bool isPlaying() const override { return player_.isPlaying(); }
  bool isRecording() const override { return player_.isRecording(); }
  double positionBeats() const override { return player_.positionBeats(); }
  void setPositionBeats(double beat) override;
  void play() override { playFrom(std::nullopt); }
  void record() override { recordFrom(std::nullopt, std::nullopt); }
  void stop() override { stopAndCommit(); }
  void addListener(TransportService::Listener* listener) override;
  void removeListener(TransportService::Listener* listener) override;
  json meterLevels() override;

  // --- what the engine's own commands use ------------------------------------------------
  void playFrom(std::optional<double> beat);
  // Throws E_STATE when no track is armed.
  void recordFrom(std::optional<double> beat, std::optional<int> countInBars);
  // Stops; a recording is committed. Returns {"recorded": [{"track", "clip", "notes"}]}
  // (empty array when nothing was recorded or nothing was played).
  json stopAndCommit();
  // {"playing", "recording", "beat", "bar", "beatInBar", "seconds", "tempo", "loop", ...}
  json status() const;

  struct MetronomeSettings {
    bool enabled = false;
    double volumeDb = -6;
    int countInBars = 1;
  };
  const MetronomeSettings& metronome() const { return metronome_; }
  void setMetronome(const MetronomeSettings& settings);

  // Plays a note on one track's instrument now (audition); throws E_NOT_FOUND.
  void sendNote(const std::string& trackId, int pitch, int velocity, double durationMs);
  void panic();

  // Recompiles the graph from the current project and plugin instances. Call it after
  // replacing a plugin instance or when a plugin's latency changed: such changes are
  // not visible in a ChangeSet.
  void refresh();

  // Timer work (released graphs, recorded input, device upkeep, listener
  // notifications). Runs by itself in a host; tests call it.
  void pump();

  Player& player() { return player_; }
  AudioFilePool& files() { return files_; }
  ProcessorPreparer& preparer() { return preparer_; }
  PluginInstances* instances() { return instances_; }
  Session& session() { return session_; }
  // The rate the realtime graph runs at: the device's, or the project's without one.
  double sampleRate() const;
  // Plugin slots that could not be loaded at the last synchronisation.
  const std::vector<std::string>& failedSlots() const { return failedSlots_; }

  // Exclusive use of the plugin instances for an offline render. begin stops the
  // transport and parks the realtime side; end prepares the processors for realtime
  // again and recompiles. Message thread; calls must pair.
  void beginOffline();
  void endOffline();

 private:
  void projectChanged(const ChangeSet& changes, const Project& before) override;
  void audioStarting(double sampleRate, int blockSize, int outputLatencySamples) override;
  void audioBlock(float* const* outputs, int numChannels, int numSamples, double sampleRate,
                  double timeSeconds) override;
  void audioStopped() override;
  void midiInput(const juce::MidiMessage& message, double timeSeconds) override;
  void timerCallback() override { pump(); }

  void rebuild(const std::set<std::string>* dirtyTracks, bool syncInstances);
  void ensureRunning();
  void drainRecorded();
  void notifyListeners();

  Session& session_;
  PluginInstances* instances_ = nullptr;
  DeviceHub* devices_ = nullptr;
  AudioFilePool files_;
  ProcessorPreparer preparer_;
  Player player_;
  std::vector<TransportService::Listener*> listeners_;
  std::vector<std::string> failedSlots_;

  std::atomic<double> deviceSampleRate_{0.0};
  std::atomic<bool> rateChanged_{false};
  double graphSampleRate_ = 0;

  MetronomeSettings metronome_;
  std::vector<std::string> recordTracks_;
  std::vector<RecordedMidi> recordedEvents_;

  int offlineDepth_ = 0;
  bool rebuildPending_ = false;
  bool lastPlaying_ = false;
  bool lastRecording_ = false;
  std::uint32_t lastWraps_ = 0;
};

// The transport module of an engine. Throws CommandError E_UNSUPPORTED when it has none.
Transport& transportOf(Engine& engine);

}  // namespace maxdaw
