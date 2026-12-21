#include "engine/io/Transport.h"

#include <algorithm>
#include <cmath>

#include <juce_gui_basics/juce_gui_basics.h>

#include "core/commands/CommandError.h"
#include "core/model/TempoMap.h"
#include "core/util/Text.h"
#include "engine/Engine.h"
#include "engine/io/Recorder.h"

namespace maxdaw {

namespace {

constexpr int kTimerMs = 30;

double round3(double value) { return std::round(value * 1000.0) / 1000.0; }

bool hasMessageLoop() { return juce::MessageManager::getInstanceWithoutCreating() != nullptr; }

bool onMessageThreadOrNoLoop() {
  auto* manager = juce::MessageManager::getInstanceWithoutCreating();
  return manager == nullptr || manager->isThisTheMessageThread();
}

}  // namespace

Transport::Transport(Session& session, PluginInstances* instances, DeviceHub* devices)
    : session_(session), instances_(instances), devices_(devices) {
  session_.addListener(this);
  if (devices_ != nullptr) devices_->setClient(this);
  rebuild(nullptr, true);
  if (hasMessageLoop()) startTimer(kTimerMs);
}

Transport::~Transport() {
  stopTimer();
  session_.removeListener(this);
  if (devices_ != nullptr) {
    devices_->stop();
    devices_->setClient(nullptr);
  }
  player_.setAttached(false);
}

double Transport::sampleRate() const {
  const double device = deviceSampleRate_.load();
  return device > 0 ? device : session_.project().sampleRate;
}

// ---------------------------------------------------------------------------------
// graph upkeep
// ---------------------------------------------------------------------------------

void Transport::rebuild(const std::set<std::string>* dirtyTracks, bool syncInstances) {
  if (offlineDepth_ > 0) {
    // The processors belong to the render until endOffline, which rebuilds everything.
    rebuildPending_ = true;
    return;
  }
  const Project& project = session_.project();
  GraphConfig config;
  config.sampleRate = sampleRate();
  config.maxBlockSize = kBlockSize;
  if (instances_ != nullptr) {
    if (syncInstances) failedSlots_ = instances_->sync(project);
    preparer_.prepareAll(project, *instances_, config.sampleRate, config.maxBlockSize, false);
  }
  const auto previous = player_.graph();
  PlaybackGraph::CompileInput input{project,
                                    session_.hasDirectory() ? session_.directory() : std::filesystem::path(),
                                    config,
                                    instances_,
                                    &files_,
                                    previous.get(),
                                    dirtyTracks};
  graphSampleRate_ = config.sampleRate;
  player_.setGraph(PlaybackGraph::compile(input));
}

void Transport::refresh() { rebuild(nullptr, true); }

void Transport::projectChanged(const ChangeSet& changes, const Project& before) {
  const Project& project = session_.project();
  // Markers and comments change nothing that is heard; the loop region is compiled
  // into the graph, so a loop edit still recompiles.
  if (!changes.audible() && before.loop == project.loop) return;

  if (devices_ != nullptr && before.sampleRate != project.sampleRate) devices_->setClockSampleRate(project.sampleRate);

  const bool everything =
      changes.reset || changes.tempo || before.sampleRate != project.sampleRate || graphSampleRate_ != sampleRate();
  const bool syncInstances = changes.reset || changes.structure || !changes.slots.empty();
  if (everything) {
    rebuild(nullptr, syncInstances);
  } else {
    // Only tracks that gained, lost or changed a clip need their events recompiled.
    std::set<std::string> dirty;
    for (const auto& clipId : changes.clips) {
      if (const auto now = project.findClip(clipId)) dirty.insert(now.track->id);
      if (const auto was = before.findClip(clipId)) dirty.insert(was.track->id);
    }
    rebuild(&dirty, syncInstances);
  }

  if (changes.reset) {
    // Another project: whatever was playing or being recorded belongs to the old one.
    recordTracks_.clear();
    recordedEvents_.clear();
    player_.stop();
    player_.seek(0);
    player_.sync();
    notifyListeners();
  }
}

void Transport::audioStarting(double sampleRate, int, int outputLatencySamples) {
  deviceSampleRate_.store(sampleRate);
  player_.setOutputLatency(outputLatencySamples);
  rateChanged_.store(true);
  // Until a graph for this rate is published the player stays silent. On the message
  // thread that can happen before the first block; otherwise the timer does it.
  if (onMessageThreadOrNoLoop() && !session_.inTransaction()) {
    rateChanged_.store(false);
    if (graphSampleRate_ != sampleRate) rebuild(nullptr, false);
  }
  player_.setAttached(true);
}

void Transport::audioBlock(float* const* outputs, int numChannels, int numSamples, double sampleRate,
                           double timeSeconds) {
  player_.process(outputs, numChannels, numSamples, sampleRate, timeSeconds);
}

void Transport::audioStopped() {
  player_.setAttached(false);
  deviceSampleRate_.store(0.0);
  rateChanged_.store(true);
}

void Transport::midiInput(const juce::MidiMessage& message, double timeSeconds) {
  player_.pushLiveMidi(message, timeSeconds);
}

void Transport::ensureRunning() {
  if (devices_ == nullptr) return;
  devices_->start(session_.project().sampleRate);
  if (rateChanged_.exchange(false) && graphSampleRate_ != sampleRate()) rebuild(nullptr, false);
}

void Transport::pump() {
  player_.collectGarbage();
  drainRecorded();
  if (offlineDepth_ == 0) {
    if (rateChanged_.exchange(false) && graphSampleRate_ != sampleRate()) rebuild(nullptr, false);
    if (const auto graph = player_.graph(); graph != nullptr && graph->latencyChanged()) {
      // A plugin changed its latency (another program, oversampling, lookahead): only
      // the compensation delays change, every track keeps its compiled events.
      const std::set<std::string> noTrackChanged;
      rebuild(&noTrackChanged, false);
    }
    if (devices_ != nullptr && !devices_->isRunning()) {
      // Someone is looking at the application, or playback lost its device: get audio going.
      bool wanted = player_.isPlaying();
      for (int i = 0; i < juce::TopLevelWindow::getNumTopLevelWindows() && !wanted; ++i)
        if (auto* window = juce::TopLevelWindow::getTopLevelWindow(i)) wanted = window->isVisible();
      if (wanted) ensureRunning();
    }
  }
  const std::uint32_t wraps = player_.wrapCount();
  if (player_.isPlaying() != lastPlaying_ || player_.isRecording() != lastRecording_ || wraps != lastWraps_)
    notifyListeners();
}

void Transport::notifyListeners() {
  lastPlaying_ = player_.isPlaying();
  lastRecording_ = player_.isRecording();
  lastWraps_ = player_.wrapCount();
  const auto listeners = listeners_;  // a listener may remove itself while being told
  for (auto* listener : listeners)
    if (std::find(listeners_.begin(), listeners_.end(), listener) != listeners_.end()) listener->transportChanged();
}

void Transport::addListener(TransportService::Listener* listener) {
  if (listener != nullptr && std::find(listeners_.begin(), listeners_.end(), listener) == listeners_.end())
    listeners_.push_back(listener);
}

void Transport::removeListener(TransportService::Listener* listener) {
  listeners_.erase(std::remove(listeners_.begin(), listeners_.end(), listener), listeners_.end());
}

json Transport::meterLevels() {
  const auto graph = player_.graph();
  if (graph == nullptr || !player_.attached()) return json::object();
  return graph->meterLevels();
}

// ---------------------------------------------------------------------------------
// transport
// ---------------------------------------------------------------------------------

void Transport::setPositionBeats(double beat) {
  player_.seek(std::max(0.0, beat));
  player_.sync();
  if (const auto graph = player_.graph(); graph != nullptr && player_.isPlaying())
    graph->prime(graph->timebase().beatToSample(std::max(0.0, beat)));
  notifyListeners();
}

void Transport::playFrom(std::optional<double> beat) {
  if (offlineDepth_ > 0)
    throw CommandError(errc::state, "A render is in progress", "Wait for it to finish, then play.");
  if (player_.isRecording()) stopAndCommit();
  ensureRunning();
  const double from = std::max(0.0, beat.value_or(player_.positionBeats()));
  if (const auto graph = player_.graph()) graph->prime(graph->timebase().beatToSample(from));
  player_.play(from);
  player_.sync();
  notifyListeners();
}

void Transport::recordFrom(std::optional<double> beat, std::optional<int> countInBars) {
  if (offlineDepth_ > 0)
    throw CommandError(errc::state, "A render is in progress", "Wait for it to finish, then record.");
  const Project& project = session_.project();
  std::vector<std::string> armed;
  for (const auto& track : project.tracks)
    if (track.arm) armed.push_back(track.id);
  if (armed.empty())
    throw CommandError(errc::state, "No track is armed for recording",
                       "Arm the track to record into first, e.g. track.set --id t1 --arm.");
  if (player_.isPlaying() || player_.isRecording()) stopAndCommit();

  ensureRunning();
  drainRecorded();
  recordedEvents_.clear();
  recordTracks_ = std::move(armed);

  const double start = std::max(0.0, beat.value_or(player_.positionBeats()));
  const int bars = std::max(0, countInBars.value_or(metronome_.countInBars));
  const double preroll = start - bars * timeSigAt(project, start).barLength();
  if (const auto graph = player_.graph()) graph->prime(graph->timebase().beatToSample(preroll));
  player_.record(start, preroll);
  player_.sync();
  notifyListeners();
}

void Transport::drainRecorded() {
  RecordedMidi event;
  while (player_.popRecorded(event)) recordedEvents_.push_back(event);
}

json Transport::stopAndCommit() {
  const bool wasRecording = player_.isRecording();
  player_.stop();
  player_.sync();
  json recorded = json::array();

  if (wasRecording) {
    drainRecorded();
    const auto graph = player_.graph();
    std::vector<RecordedMidi> events = std::move(recordedEvents_);
    recordedEvents_.clear();
    std::vector<std::string> tracks = std::move(recordTracks_);
    recordTracks_.clear();
    if (graph != nullptr) {
      const Timebase& timebase = graph->timebase();
      const std::int64_t stopSample = timebase.beatToSample(player_.positionBeats());
      if (const auto clip = buildRecordedClip(events, timebase, stopSample)) {
        session_.transact("transport.record", [&](Project& project) {
          for (const auto& trackId : tracks) {
            Track* track = project.findTrack(trackId);
            if (track == nullptr) continue;  // removed while recording
            Clip take = *clip;
            take.id = project.allocId(idPrefix::clip);
            take.name = "Take " + take.id;
            recorded.push_back({{"track", trackId},
                                {"clip", take.id},
                                {"start", take.start},
                                {"length", take.length},
                                {"notes", take.notes.size()}});
            track->clips.push_back(std::move(take));
          }
        });
      }
    }
  }
  notifyListeners();
  return json{{"recorded", recorded}};
}

json Transport::status() const {
  const Project& project = session_.project();
  // Rounded first, so that a position a hair before a bar line (sample positions do
  // not convert back to exact beats) reads as that bar, not as beat 5 of the previous.
  const double beat = round3(player_.positionBeats());
  const BarPosition position = beatToBarPosition(project, std::max(0.0, beat));
  json status = {{"playing", player_.isPlaying()},
                 {"recording", player_.isRecording()},
                 {"beat", beat},
                 {"bar", position.bar},
                 {"beatInBar", round3(position.beat)},
                 {"seconds", round3(beatsToSeconds(project, beat))},
                 {"tempo", bpmAt(project, std::max(0.0, beat))},
                 {"loop", {{"start", project.loop.start}, {"end", project.loop.end}, {"enabled", project.loop.enabled}}},
                 {"metronome", metronome_.enabled}};
  if (beat < 0) status["countIn"] = true;
  status["audio"] = devices_ == nullptr ? "none" : devices_->isDeviceOpen() ? "device" : devices_->isRunning() ? "internal" : "idle";
  if (const auto graph = player_.graph()) {
    if (graph->latencySamples() > 0) status["latencySamples"] = graph->latencySamples();
    if (!graph->warnings().empty()) status["warnings"] = graph->warnings();
  }
  return status;
}

void Transport::setMetronome(const MetronomeSettings& settings) {
  metronome_ = settings;
  metronome_.countInBars = std::clamp(metronome_.countInBars, 0, 8);
  player_.setMetronome(metronome_.enabled, static_cast<float>(std::pow(10.0, metronome_.volumeDb / 20.0)));
  player_.sync();
}

void Transport::sendNote(const std::string& trackId, int pitch, int velocity, double durationMs) {
  const Track& track = session_.project().requireTrack(trackId);
  if (!track.instrument)
    throw CommandError(errc::state, "Track " + trackId + " has no instrument to play the note",
                       "Give it one first: track.setInstrument --track " + trackId + " --plugin builtin:synth.");
  if (offlineDepth_ > 0)
    throw CommandError(errc::state, "A render is in progress", "Wait for it to finish.");
  ensureRunning();
  player_.audition(trackKey(trackId), pitch, velocity, durationMs / 1000.0);
}

void Transport::panic() {
  player_.panic();
  player_.sync();
}

// ---------------------------------------------------------------------------------
// offline render support
// ---------------------------------------------------------------------------------

void Transport::beginOffline() {
  if (offlineDepth_ == 0) {
    stopAndCommit();
    player_.suspend();
  }
  ++offlineDepth_;
}

void Transport::endOffline() {
  if (offlineDepth_ <= 0) return;
  if (--offlineDepth_ > 0) return;
  rebuildPending_ = false;
  // The render left the processors in non-realtime mode at its own rate: rebuild()
  // prepares them for realtime again before the player may touch them.
  try {
    rebuild(nullptr, true);
  } catch (...) {
    player_.resume();
    throw;
  }
  player_.resume();
}

Transport& transportOf(Engine& engine) {
  auto* transport = static_cast<Transport*>(engine.transport());
  if (transport == nullptr) throw CommandError(errc::unsupported, "This engine has no transport module");
  return *transport;
}

}  // namespace maxdaw
