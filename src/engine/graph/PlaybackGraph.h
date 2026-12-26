#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include <juce_audio_processors/juce_audio_processors.h>

#include "core/Json.h"
#include "core/model/Project.h"
#include "engine/graph/AudioFilePool.h"
#include "engine/graph/Timebase.h"
#include "engine/plugins/PluginInstances.h"

// PlaybackGraph: the Project compiled into what one audio block needs.
//
// A graph is built on the message thread (compile), handed to exactly one processing
// thread at a time (the audio callback, or an offline render), and released on the
// message thread. Its topology and event lists never change after compile. The DSP
// state that must survive an edit made during playback (held notes, gain smoothing,
// delay lines, meters) lives in runtime objects that a new graph takes over from the
// graph it replaces, so swapping graphs neither clicks nor leaves a note hanging.
//
// Signal flow of a track, in order:
//   bus input (tracks routed or sending here) + audio clips + instrument (fed with
//   the track's MIDI) -> FX chain (bypassed slots skipped) -> pre-fader sends ->
//   fader, pan, mute/solo -> post-fader sends -> output to a bus track or the master.
//   Master: sum -> master FX -> master volume.
//   An effect with a sidechain source also gets that track's signal, taken after the
//   source's FX chain and before its fader, pan, mute and solo: a muted "ghost" kick
//   still ducks a pad. An extra output of an instrument (PluginSlot::outputs) becomes bus
//   input of the track it is routed to; it does not pass the FX, fader or mute of the
//   instrument's own track.
//   A bypassed instrument gets no MIDI; when it is enabled again its first block starts
//   with sustain off + all notes off on every channel, so a note it held across the
//   bypass (whose note-off it never saw) does not hang.
//
// Mixing rules:
//   * Pan is constant-power balance, unity at centre: L = sqrt(2) cos(a), R = sqrt(2) sin(a),
//     a = (pan + 1) * pi / 4. Hard left/right is +3 dB on that side, silence on the other.
//   * Automation: "volume" (dB), "pan" (-1..1) and "mute" (>= 0.5 = muted) lanes REPLACE
//     the track's static value; "<slotId>:<param>" lanes set a plugin parameter (0..1,
//     param = index, name or parameter id) once per block while playing. Points are joined
//     by straight lines in beats; the first/last value holds outside the lane. Gains
//     move in a straight line across each block (at most maxBlockSize samples).
//   * Mute silences everything leaving the track, pre-fader sends included.
//   * Solo is solo-in-place: with any track soloed, a track's output is heard when it
//     is soloed, when a soloed track feeds it (through outputs or sends, so buses and
//     reverb returns of a soloed track stay audible), or when its output chain leads
//     into a soloed bus. A track outside that set still feeds its sends to a soloed
//     bus (or to a bus routed into one). Extra plugin outputs count as feeding their
//     destination; a sidechain does not make its source heard.
//
// Latency compensation: every processor's reported latency is summed along a track
// and, at every summing point (bus input, master input), each incoming path —
// outputs, pre/post sends and the bus's own clips/instrument — is delayed so all
// paths arrive aligned. A sidechain is a summing point too: the signal at the effect and
// the source's signal are delayed to meet. latencySamples() is the constant delay of the whole mix; the
// offline renderer removes it, realtime playback does not move the playhead for it.
// Not compensated: bypassed slots (counted as zero; bypassing a latent plugin shifts
// its track earlier), live MIDI input and the metronome. A plugin that changes its
// latency is compensated from the next compile (the transport checks latencyChanged()
// on its timer and recompiles).
//
// Transport for plugins: process() publishes the block's position (sample, beat, bar
// start, tempo, signature, playing, loop) through PluginPlayHead before it runs any
// processor, so tempo-synced plugins follow the project in playback and in renders.
//
// MIDI channel: a track's events go to its instrument on Track::extra "midiChannel"
// (1..16; midi.import sets 10 for drums), else on channel 1. With an explicit channel,
// live input and auditions are re-channelled to it too.

namespace maxdaw {

struct GraphConfig {
  double sampleRate = 48000;
  int maxBlockSize = 512;  // process() is never called with more samples than this
  // Offline: audio files are read synchronously and processor locks are waited for.
  bool offline = false;
  bool operator==(const GraphConfig&) const = default;
};

// Stable 64-bit key of a track id for messages crossing into the audio thread. Never 0.
std::uint64_t trackKey(std::string_view trackId);

// A MIDI message for this block that is not part of the sequence: live input,
// auditioned notes. `track` 0 addresses every armed track.
struct LiveMidiEvent {
  std::uint64_t track = 0;
  int offset = 0;  // sample within the block
  std::uint8_t size = 3;
  std::array<std::uint8_t, 3> data{};
};

// Receives every track's post-fader output during process(); used for stems and
// per-track measurements. The signal is `latency(track)` samples late.
struct TrackTap {
  virtual ~TrackTap() = default;
  virtual void trackOutput(int trackIndex, const float* left, const float* right, int numSamples) = 0;
};

struct ProcessArgs {
  float* left = nullptr;  // master output, overwritten
  float* right = nullptr;
  int numSamples = 0;
  std::int64_t position = 0;  // timeline sample of the first frame (may be negative: count-in)
  bool playing = false;       // false: sequence and clips are idle, live MIDI and tails still run
  bool jumped = false;        // position is not where the previous block ended: release + chase
  bool releaseNotes = false;  // end every note the sequence started (stop)
  bool graphChanged = false;  // first block on this graph after another one
  bool panic = false;         // all notes / all sound off on every instrument
  const LiveMidiEvent* live = nullptr;
  int numLive = 0;
  TrackTap* tap = nullptr;
};

class PlaybackGraph {
 public:
  struct CompileInput {
    const Project& project;
    std::filesystem::path projectDir;      // resolves relative audio file paths; may be empty
    GraphConfig config;
    PluginInstances* instances = nullptr;  // nullptr: no plugins, tracks play their audio clips only
    AudioFilePool* files = nullptr;        // nullptr: audio clips are skipped
    // The graph being replaced: runtime state is taken over and unchanged tracks
    // reuse their compiled events.
    const PlaybackGraph* previous = nullptr;
    // Tracks whose clips may differ from `previous`; nullptr = all of them.
    const std::set<std::string>* dirtyTracks = nullptr;
    // Session::mediaDirectory(): where relative audio files are looked up before
    // `projectDir`; empty = only there.
    std::filesystem::path mediaDir = {};
  };

  // Message thread. Processors must already be prepared for `config`.
  static std::shared_ptr<const PlaybackGraph> compile(const CompileInput& input);

  ~PlaybackGraph();
  PlaybackGraph(const PlaybackGraph&) = delete;
  PlaybackGraph& operator=(const PlaybackGraph&) = delete;

  // The one block function, used by realtime playback and by offline render.
  void process(const ProcessArgs& args) const;

  const GraphConfig& config() const { return config_; }
  const Timebase& timebase() const { return timebase_; }
  const LoopRegion& loop() const { return loop_; }

  // Delay of the master output in samples (see "Latency compensation").
  int latencySamples() const { return totalLatency_; }
  // True when a processor now reports another latency than it did at compile, so a
  // recompile is needed to compensate it. Message thread.
  bool latencyChanged() const;
  int trackCount() const;
  const std::string& trackId(int index) const;
  const std::string& trackName(int index) const;
  int trackIndex(std::string_view id) const;  // -1 when unknown
  // Delay of the track's post-fader output as seen by a TrackTap.
  int trackLatency(int index) const;
  bool anyTrackArmed() const { return anyArmed_; }

  // End of the last clip, in samples.
  std::int64_t contentEndSample() const { return contentEnd_; }
  // Problems found while compiling (missing audio files, unknown automation targets,
  // slots without a processor). The graph plays without the affected part.
  const std::vector<std::string>& warnings() const { return warnings_; }

  // Loads the audio-file data needed to play from `position` without a gap. Blocking;
  // call it before starting realtime playback there.
  void prime(std::int64_t position) const;

  // {"master": {"peakDb": [L, R], "rmsDb": [L, R]}, "tracks": {"t1": {...}}}. Peaks are
  // the maximum since the previous call. Any thread except the processing one.
  json meterLevels() const;

  struct Detail;

 private:
  PlaybackGraph();

  struct TrackNode;
  struct Scratch;

  GraphConfig config_;
  Timebase timebase_;
  LoopRegion loop_;
  std::vector<TrackNode> nodes_;  // project order
  std::vector<int> order_;        // processing order: sources before the tracks they feed or key
  std::unique_ptr<Detail> detail_;
  int totalLatency_ = 0;
  bool anyArmed_ = false;
  std::int64_t contentEnd_ = 0;
  std::vector<std::string> warnings_;
};

}  // namespace maxdaw
