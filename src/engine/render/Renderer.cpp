#include "engine/render/Renderer.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iterator>
#include <map>
#include <set>
#include <system_error>

#include "core/commands/CommandError.h"
#include "core/model/Comments.h"
#include "core/live/Instruments.h"
#include "core/model/TempoMap.h"
#include "core/music/Theory.h"
#include "core/session/MediaFolder.h"
#include "core/util/Files.h"
#include "core/util/Text.h"
#include "engine/Engine.h"
#include "engine/io/Transport.h"
#include "engine/render/ExportFiles.h"

namespace maxdaw {

namespace {

constexpr double kPrerollSec = 0.5;     // silence after the switch to non-realtime mode
constexpr double kMaxSettleWaitSec = 60.0;
constexpr double kMaxRenderSeconds = 3.0 * 3600.0;
constexpr std::size_t kRememberedExports = 8;  // RenderService::endedExports
constexpr auto kTurnPoll = std::chrono::milliseconds(50);
constexpr double kWholeSong = 0.9;  // an export up to here is of the song: the last clip often ends in silence
constexpr const char* kBuiltinPrefix = "builtin:";

double round1(double value) { return std::round(value * 10.0) / 10.0; }
double round3(double value) { return std::round(value * 1000.0) / 1000.0; }

std::optional<double> optionalNumber(const json& options, const char* key) {
  const auto it = options.find(key);
  if (it == options.end() || !it->is_number()) return std::nullopt;
  return it->get<double>();
}

std::optional<std::filesystem::path> optionalPath(const json& options, const char* key) {
  const auto it = options.find(key);
  if (it == options.end() || !it->is_string() || it->get<std::string>().empty()) return std::nullopt;
  return files::fromUtf8(it->get<std::string>());
}

// "vst3:BBC Symphony Orchestra" -> "BBC Symphony Orchestra".
std::string pluginName(const std::string& pluginId) {
  const auto colon = pluginId.find(':');
  return colon == std::string::npos ? pluginId : pluginId.substr(colon + 1);
}

void report(const RenderProgress& progress, double fraction, const std::string& message) {
  if (progress) progress(fraction, message);
}

analysis::AnalyzeOptions analyzeOptions(const json& options) {
  analysis::AnalyzeOptions out;
  if (const auto step = optionalNumber(options, "loudnessStepSec")) out.loudnessStepSec = *step;
  return out;
}

// The images of the audio a caller can ask for, by option and result key.
struct ImageKind {
  const char* key;
  void (*write)(const juce::AudioBuffer<float>&, double, const std::filesystem::path&);
};
constexpr ImageKind kImages[] = {{"spectrogram", analysis::writeSpectrogramPng}, {"waveform", analysis::writeWaveformPng}};

void writeImages(const json& options, const juce::AudioBuffer<float>& audio, double sampleRate, json& result) {
  for (const auto& image : kImages) {
    const auto file = optionalPath(options, image.key);
    if (!file) continue;
    image.write(audio, sampleRate, *file);
    result[image.key] = files::toUtf8(*file);
  }
}

constexpr double kExpectedTailSec = 30.0;  // the longest automatic tail

std::filesystem::path normalPath(const std::filesystem::path& path) { return std::filesystem::absolute(path).lexically_normal(); }

// The file the caller asked for, with the extension of its format; empty when they named none.
std::filesystem::path askedFile(const json& options, const std::string& format) {
  auto file = optionalPath(options, "file");
  if (!file) return {};
  if (file->extension().empty()) file->replace_extension("." + format);
  return normalPath(*file);
}

// "composer's export", for those who wait until it ends.
std::string workOf(const CallerInfo& caller, const std::string& work) {
  return (caller.name.empty() ? std::string("another ") : caller.name + "'s ") + work;
}

CommandError cancelledError() {
  return CommandError(errc::cancelled, "The export was cancelled", "Nothing was written; an older file of that name is as it was.");
}

// --- what the tracks played ----------------------------------------------------------------

constexpr double kNoteSilentDb = -80.0;  // a note whose start never exceeds this made no sound
constexpr double kNoteProbeSec = 0.3;    // how much of a note's start is looked at
constexpr double kAudibleFaderDb = -60.0;

// Whether the output of the track leads through the other one.
bool goesThrough(const Project& project, const Track& track, const Track& other) {
  const Track* at = &track;
  for (std::size_t i = 0; i < project.tracks.size() && at != nullptr; ++i) {
    at = project.findTrack(at->output);
    if (at == &other) return true;
  }
  return false;
}

// Silenced by the solo of another. Of a soloed bus one hears what goes through it, and of a soloed
// track what it goes through (PlaybackGraph).
bool soloExcluded(const Project& project, const Track& track) {
  bool anySolo = false;
  for (const Track& other : project.tracks) {
    if (!other.solo) continue;
    if (&other == &track || goesThrough(project, track, other) || goesThrough(project, other, track)) return false;
    anySolo = true;
  }
  return anySolo;
}

// Whether an instrument plays into other tracks too: its notes may sound there instead
// of on its own track, so the track being quiet says nothing about a single note.
bool playsElsewhere(const Track& track) { return track.instrument && !track.instrument->outputs.empty(); }

// A track whose instrument should be heard in the render: not muted, not left out by
// solo, fader up, an instrument that is not bypassed.
bool expectsSound(const Project& project, const Track& track) {
  return track.instrument && !track.instrument->bypass && !track.mute && !soloExcluded(project, track) &&
         track.volumeDb > kAudibleFaderDb;
}

struct NoteSpan {
  std::int64_t start = 0;  // samples from the range start
  std::int64_t end = 0;
  int pitch = 0;
  double beat = 0;  // project beat
};

std::vector<NoteSpan> notesInRange(const Track& track, const Timebase& timebase, std::int64_t rangeStart, double startBeat,
                                   double endBeat) {
  std::vector<NoteSpan> notes;
  for (const auto& clip : track.clips) {
    if (clip.type != ClipType::Midi) continue;
    for (const auto& note : clip.notes) {
      if (note.start < 0 || note.start >= clip.length || note.velocity <= 0) continue;
      const double beat = clip.start + note.start;
      if (beat < startBeat - 1e-9 || beat >= endBeat - 1e-9) continue;
      const double endOfNote = std::min(clip.start + std::min(note.start + note.length, clip.length), endBeat);
      notes.push_back(NoteSpan{timebase.beatToSample(beat) - rangeStart, timebase.beatToSample(endOfNote) - rangeStart,
                               note.pitch, beat});
    }
  }
  std::sort(notes.begin(), notes.end(), [](const NoteSpan& a, const NoteSpan& b) { return a.start < b.start; });
  return notes;
}

std::string pitchSpan(const std::vector<int>& pitches) {
  const auto [low, high] = std::minmax_element(pitches.begin(), pitches.end());
  return *low == *high ? music::noteName(*low) : music::noteName(*low) + "-" + music::noteName(*high);
}

// Per track: notes played in the range, notes that made no sound, how long it kept
// sounding after the range; warnings for an instrument that stayed silent.
void reportTracks(const Project& project, const OfflineRenderOutput& audio, const std::vector<std::string>& trackIds,
                  const std::set<std::string>& loadedSlots, const Timebase& timebase, std::int64_t rangeStart,
                  double startBeat, double endBeat, std::vector<json>& extras, std::vector<std::string>& warnings) {
  const double sampleRate = audio.sampleRate;
  const double silentNote = std::pow(10.0, kNoteSilentDb / 20.0);
  extras.assign(trackIds.size(), json::object());
  std::vector<std::string> stillSounding;
  for (std::size_t i = 0; i < trackIds.size() && i < audio.trackLevels.size(); ++i) {
    const auto& level = audio.trackLevels[i];
    const int latency = i < audio.trackLatencySamples.size() ? audio.trackLatencySamples[i] : 0;
    json& extra = extras[i];
    // How long after the range the track still sounded.
    if (level.lastActiveEnd > 0) {
      const double after = static_cast<double>(level.lastActiveEnd - latency - audio.rangeSamples) / sampleRate;
      if (after > 0.05) extra["tailSec"] = std::round(after * 100.0) / 100.0;
      const std::int64_t captured = level.samples;
      if (audio.tailTruncated && level.lastActiveEnd >= captured - static_cast<std::int64_t>(0.25 * sampleRate)) {
        extra["soundingAtEnd"] = true;
        stillSounding.push_back(trackIds[i]);
      }
    }

    const Track* track = project.findTrack(trackIds[i]);
    if (track == nullptr) continue;
    const std::vector<NoteSpan> notes = notesInRange(*track, timebase, rangeStart, startBeat, endBeat);
    if (notes.empty()) continue;
    extra["notes"] = notes.size();
    // A slot that did not load is already a graph warning.
    if (!expectsSound(project, *track) || loadedSlots.count(track->instrument->id) == 0) continue;
    if (playsElsewhere(*track)) {
      const auto& routes = track->instrument->outputs;
      const auto heard = [&](const std::string& id) {
        const auto at = std::find(trackIds.begin(), trackIds.end(), id);
        const auto index = static_cast<std::size_t>(at - trackIds.begin());
        return index < audio.trackLevels.size() && !audio.trackLevels[index].toJson()["silent"].get<bool>();
      };
      if (std::any_of(routes.begin(), routes.end(), [&](const OutputRoute& route) { return heard(route.to); })) continue;
    }
    const std::string label = track->id + " \"" + track->name + "\" (" + pluginName(track->instrument->plugin) + ")";
    if (level.toJson()["silent"].get<bool>()) {
      warnings.push_back(label + " rendered silent although " + std::to_string(notes.size()) +
                         " notes play in the range: the plugin may have no sound loaded (plugin.slots shows its "
                         "program; plugin.setProgram loads one), may still be loading samples (plugin.slots "
                         "settlingSec), or the notes are outside what its patch plays.");
      continue;
    }
    if (level.envelope.empty() || playsElsewhere(*track)) continue;

    // Notes heard on their own (nothing else of the track starts during their first
    // moment) whose start stayed silent: outside the patch's range, most likely.
    const auto probe = static_cast<std::int64_t>(kNoteProbeSec * sampleRate);
    const int window = std::max(1, level.windowSamples);
    std::vector<int> silentPitches;
    double firstSilentBeat = -1;
    std::size_t alone = 0;
    for (std::size_t n = 0; n < notes.size(); ++n) {
      const std::int64_t from = notes[n].start;
      const std::int64_t to = std::min(notes[n].end, from + probe);
      if (to <= from) continue;
      const bool overlapped = std::any_of(notes.begin(), notes.end(), [&](const NoteSpan& other) {
        return &other != &notes[n] && other.start < to && other.end > from;
      });
      if (overlapped) continue;
      ++alone;
      const auto firstWindow = static_cast<std::size_t>(std::max<std::int64_t>(0, from + latency) / window);
      const auto lastWindow = static_cast<std::size_t>(std::max<std::int64_t>(0, to + latency) / window);
      if (firstWindow >= level.envelope.size()) continue;
      float loudest = 0.0f;
      for (std::size_t w = firstWindow; w <= lastWindow && w < level.envelope.size(); ++w)
        loudest = std::max(loudest, level.envelope[w]);
      if (loudest < silentNote) {
        silentPitches.push_back(notes[n].pitch);
        if (firstSilentBeat < 0) firstSilentBeat = notes[n].beat;
      }
    }
    if (silentPitches.empty()) continue;
    extra["silentNotes"] = silentPitches.size();
    warnings.push_back(label + ": " + std::to_string(silentPitches.size()) + " of " + std::to_string(alone) +
                       " notes played alone made no sound (pitches " + pitchSpan(silentPitches) + ", first at bar " +
                       comments::barBeatText(project, firstSilentBeat) +
                       "): outside the range of the loaded patch, or too quiet (velocity, CC1/CC11 for "
                       "orchestral libraries)?");
  }
  if (!stillSounding.empty())
    warnings.push_back("The tail was cut at " + text::formatNumber(audio.tailSec) + " s while " +
                       text::join(stillSounding, ", ") +
                       " still sounded (a long reverb or delay, or a held note): pass tailSec to choose the length.");
}

}  // namespace

Renderer::Renderer(Session& session, PluginInstances* instances, Transport* transport)
    : session_(session), instances_(instances), transport_(transport) {}

// One export, from the moment it is asked for: waiting, running, ended. Every export ends
// with end(): the editors take input again, and the project is unlocked last.
class Renderer::ExportScope {
 public:
  ExportScope(Renderer& renderer, const json& options, const std::string& format, const CallerInfo& caller,
              const RenderProgress& progress)
      : renderer_(renderer), progress_(progress), work_(workOf(caller, "export")) {
    request_.since = std::chrono::steady_clock::now();
    request_.status.byKind = caller.kind;
    request_.status.byName = caller.name;
    request_.status.ref = options.value("ref", std::string());
    request_.status.file = files::toUtf8(askedFile(options, format));
    const std::lock_guard<std::mutex> lock(renderer_.statusMutex_);
    request_.status.id = ++renderer_.lastId_;
  }
  ~ExportScope() { end("failed", "The export stopped unexpectedly"); }
  ExportScope(const ExportScope&) = delete;
  ExportScope& operator=(const ExportScope&) = delete;

  // Waits until nobody else renders or measures, then makes this the running export. Throws
  // E_CANCELLED when it was cancelled before that.
  void takeTurn(std::unique_lock<std::timed_mutex>& turn) {
    if (!turn.try_lock()) {
      {
        const std::lock_guard<std::mutex> lock(renderer_.statusMutex_);
        renderer_.waiting_.push_back(request_);
      }
      report(progress_, 0.0, renderer_.waitingText());
      while (!turn.try_lock_for(kTurnPoll)) {
        renderer_.throwIfShuttingDown();
        const std::lock_guard<std::mutex> lock(renderer_.statusMutex_);
        throwIfCancelledWaiting();
      }
    }
    const std::lock_guard<std::mutex> lock(renderer_.statusMutex_);
    throwIfCancelledWaiting();
    stopWaiting();
    request_.status.active = true;
    request_.status.message = "preparing";
    renderer_.status_ = request_.status;
    renderer_.startedAt_ = std::chrono::steady_clock::now();
    renderer_.finishing_ = false;
    renderer_.cancelRequested_.store(false);
    renderer_.turnHolder_ = work_;
    started_ = true;
  }

  void checkpoint() const {
    renderer_.throwIfShuttingDown();
    if (renderer_.cancelRequested_.load(std::memory_order_relaxed)) throw cancelledError();
  }

  void progress(double fraction, const std::string& message) {
    {
      const std::lock_guard<std::mutex> lock(renderer_.statusMutex_);
      renderer_.status_.fraction = std::clamp(fraction, renderer_.status_.fraction, 1.0);
      renderer_.status_.message = message;
    }
    report(progress_, fraction, message);
  }

  void setFile(const std::filesystem::path& file) {
    const std::lock_guard<std::mutex> lock(renderer_.statusMutex_);
    renderer_.status_.file = files::toUtf8(file);
  }

  // What is about to be rendered, for exportStatus and the monitor.
  void beginAudio(const Range& range, const Project& project) {
    {
      const std::lock_guard<std::mutex> lock(renderer_.statusMutex_);
      renderer_.status_.startBeat = renderer_.status_.beat = range.startBeat;
      renderer_.status_.endBeat = range.endBeat;
    }
    monitor_ = renderer_.monitor_.load();
    if (monitor_ == nullptr) return;
    RenderMonitor::Recording recording;
    recording.exportId = request_.status.id;
    recording.by = {request_.status.byKind, request_.status.byName};
    recording.sampleRate = range.sampleRate;
    recording.startBeat = range.startBeat;
    recording.endBeat = range.endBeat;
    recording.startSec = beatsToSeconds(project, range.startBeat);
    recording.seconds = range.seconds;
    recording.project = project.name;
    recording.tracks = live::tracksWithMusic(project);
    double endOfClips = 0;
    bool solo = false;
    bool allAudio = true;  // what sounds
    std::size_t mutedNotes = 0;
    const auto isMuted = [&](const Track& track) {
      return std::any_of(project.tracks.begin(), project.tracks.end(), [&](const Track& other) { return other.mute && (&other == &track || goesThrough(project, track, other)); });
    };
    for (const auto& track : project.tracks) {
      const bool inRange = std::any_of(track.clips.begin(), track.clips.end(), [&](const Clip& clip) { return clip.start < range.endBeat && clip.end() > range.startBeat; });
      // A muted track is one that was left out of the song, a soloed one is what is being tried.
      if (isMuted(track)) {
        if (inRange && live::recordedAs(project, track) == nullptr) ++(live::isAudio(track) ? recording.leftOut : mutedNotes);
        continue;
      }
      for (const auto& clip : track.clips) endOfClips = std::max(endOfClips, clip.end());
      if (!inRange) continue;
      if (soloExcluded(project, track)) {
        solo = true;
        continue;
      }
      recording.sounding.push_back(track.name);
      allAudio = allAudio && live::isAudio(track);
    }
    if (!allAudio) recording.leftOut += mutedNotes;
    recording.everything = !solo;
    // Heard of the others is only what they send to it: a reverb, the snare of a kit.
    if (solo && recording.sounding.empty())
      for (const auto& track : project.tracks)
        if (track.solo && !isMuted(track)) recording.sounding.push_back(track.name);
    recording.wholeSong = recording.everything && range.startBeat <= 0 && range.endBeat >= endOfClips * kWholeSong;
    monitor_->recordingBegins(recording);
  }

  void audio(double beat, const float* left, const float* right, int numSamples) {
    if (monitor_ != nullptr) monitor_->recordingAudio(left, right, numSamples);
    // The position is for a picture: often enough, without a lock for every block.
    const auto now = std::chrono::steady_clock::now();
    if (now - positionAt_ < std::chrono::milliseconds(30)) return;
    positionAt_ = now;
    const std::lock_guard<std::mutex> lock(renderer_.statusMutex_);
    renderer_.status_.beat = std::min(beat, renderer_.status_.endBeat);
  }

  // Message thread: open plugin windows stop taking input.
  void lockEditors() {
    if (renderer_.instances_ == nullptr) return;
    renderer_.instances_->setEditorsEnabled(false);
    editorsLocked_ = true;
  }

  // The last moment a cancel is honoured: from here on the files are put in place.
  void beginFinishing() {
    const std::lock_guard<std::mutex> lock(renderer_.statusMutex_);
    checkpoint();
    renderer_.finishing_ = true;
  }

  void end(const std::string& outcome, const std::string& error, std::shared_ptr<const json> result = nullptr) {
    if (ended_) return;
    ended_ = true;
    if (monitor_ != nullptr) monitor_->recordingEnds(result != nullptr ? result->value("file", std::string()) : std::string());
    if (editorsLocked_) {
      try {
        renderer_.session_.callOnMainThread([&] { renderer_.instances_->setEditorsEnabled(true); });
      } catch (const std::exception&) {
        // The host is shutting down, and its plugin windows with it.
      }
    }
    const std::lock_guard<std::mutex> lock(renderer_.statusMutex_);
    if (!started_) stopWaiting();
    // One that never ran leaves the status of the one that did.
    ExportStatus& status = started_ ? renderer_.status_ : request_.status;
    const auto since = started_ ? renderer_.startedAt_ : request_.since;
    status.elapsedSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - since).count();
    status.active = false;
    status.cancelling = false;
    status.outcome = outcome;
    status.error = error;
    status.result = std::move(result);
    renderer_.ended_.push_back(status);
    if (renderer_.ended_.size() > kRememberedExports) renderer_.ended_.pop_front();
  }

 private:
  // Both under statusMutex_.
  auto placeInQueue() const {
    return std::find_if(renderer_.waiting_.begin(), renderer_.waiting_.end(),
                        [&](const Waiting& waiting) { return waiting.status.id == request_.status.id; });
  }
  void throwIfCancelledWaiting() const {
    const auto place = placeInQueue();
    if (place != renderer_.waiting_.end() && place->status.cancelling) throw cancelledError();
  }
  void stopWaiting() {
    if (const auto place = placeInQueue(); place != renderer_.waiting_.end()) renderer_.waiting_.erase(place);
  }

  Renderer& renderer_;
  const RenderProgress& progress_;
  const std::string work_;
  Waiting request_;
  bool started_ = false;
  bool editorsLocked_ = false;
  bool ended_ = false;
  RenderMonitor* monitor_ = nullptr;  // set while it hears this export
  std::chrono::steady_clock::time_point positionAt_{};
};

ExportStatus Renderer::exportStatus() const {
  const std::lock_guard<std::mutex> lock(statusMutex_);
  ExportStatus status = status_;
  if (status.active)
    status.elapsedSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - startedAt_).count();
  return status;
}

std::string Renderer::waitingText() const {
  const std::lock_guard<std::mutex> lock(statusMutex_);
  return "waiting for " + (turnHolder_.empty() ? std::string("another render") : turnHolder_) + " to end";
}

std::vector<ExportStatus> Renderer::waitingExports() const {
  const std::string text = waitingText();
  const std::lock_guard<std::mutex> lock(statusMutex_);
  std::vector<ExportStatus> out;
  for (const auto& waiting : waiting_) {
    out.push_back(waiting.status);
    out.back().message = text;
    out.back().elapsedSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - waiting.since).count();
  }
  return out;
}

std::vector<ExportStatus> Renderer::endedExports(std::uint64_t afterId) const {
  const std::lock_guard<std::mutex> lock(statusMutex_);
  const auto known = std::find_if(ended_.begin(), ended_.end(), [&](const ExportStatus& one) { return one.id == afterId; });
  if (known != ended_.end()) return {std::next(known), ended_.end()};
  std::vector<ExportStatus> out;  // `afterId` is 0, or it is no longer remembered
  std::copy_if(ended_.begin(), ended_.end(), std::back_inserter(out), [&](const ExportStatus& one) { return one.id > afterId; });
  return out;
}

bool Renderer::cancelRunning() {
  if (finishing_) return false;
  status_.cancelling = true;
  cancelRequested_.store(true);
  return true;
}

bool Renderer::cancelExport() {
  const std::lock_guard<std::mutex> lock(statusMutex_);
  if (status_.active) return cancelRunning();
  for (auto& waiting : waiting_) waiting.status.cancelling = true;
  return !waiting_.empty();
}

bool Renderer::cancelExport(std::uint64_t id) {
  const std::lock_guard<std::mutex> lock(statusMutex_);
  if (status_.active && status_.id == id) return cancelRunning();
  for (auto& waiting : waiting_)
    if (waiting.status.id == id) {
      waiting.status.cancelling = true;
      return true;
    }
  return false;
}

void Renderer::throwIfShuttingDown() const {
  if (shuttingDown_.load(std::memory_order_relaxed)) throw CommandError(errc::cancelled, "MaxDaw is closing");
}

void Renderer::finishRecording() {
  if (transport_ != nullptr && transport_->isRecording()) transport_->stopAndCommit();
}

Renderer::Range Renderer::rangeOf(const Setup& setup, const Project& project) {
  Range range;
  double endOfClips = 0;
  for (const auto& track : project.tracks)
    for (const auto& clip : track.clips) endOfClips = std::max(endOfClips, clip.end());
  range.startBeat = std::max(0.0, setup.startBeat.value_or(0.0));
  range.endBeat = setup.endBeat.value_or(endOfClips);
  if (range.endBeat <= range.startBeat)
    throw CommandError(errc::state,
                       setup.endBeat || setup.startBeat ? "The render range is empty" : "The project has no clips to render",
                       "Add clips first, or pass start and end (in beats) with end > start.");
  range.sampleRate = setup.sampleRate.value_or(project.sampleRate);
  const Timebase timebase(project, range.sampleRate);
  range.seconds = timebase.beatToSeconds(range.endBeat) - timebase.beatToSeconds(range.startBeat);
  if (range.seconds > kMaxRenderSeconds)
    throw CommandError(errc::invalid, "The render range is longer than three hours", "Pass a shorter start..end range.");
  for (const auto& id : setup.stemTracks) {
    if (id == "*") {
      for (std::size_t i = 0; i < project.tracks.size(); ++i) range.stems.insert(static_cast<int>(i));
    } else {
      project.requireTrack(id);
      range.stems.insert(project.trackIndex(id));
    }
  }
  return range;
}

Renderer::Product Renderer::run(const Setup& setup, const RenderProgress& progress, const std::function<void()>& checkpoint) {
  report(progress, 0.0, "preparing plugins");
  Product product;
  std::shared_ptr<const PlaybackGraph> graph;
  Range range;
  std::set<std::string> loadedSlots;
  bool thirdParty = false;
  bool offlineBegun = false;
  double settleWait = 0;
  std::string settleFor;

  // Whatever happens below, realtime gets its processors back.
  struct Restore {
    Renderer& renderer;
    bool& begun;
    ~Restore() {
      if (!begun || renderer.transport_ == nullptr) return;
      try {
        renderer.session_.callOnMainThread([&] { renderer.transport_->endOffline(); });
      } catch (const std::exception&) {
        // The host is shutting down: there is no realtime side left to restore.
      }
    }
  } restore{*this, offlineBegun};

  session_.callOnMainThread([&] {
    if (setup.project == nullptr) finishRecording();
    product.project = setup.project != nullptr ? setup.project : std::make_shared<const Project>(session_.project());
    const Project& project = *product.project;
    if (session_.hasDirectory()) product.projectDir = session_.directory();
    product.mediaDir = session_.mediaDirectory();
    range = rangeOf(setup, project);
    product.startBeat = range.startBeat;
    product.endBeat = range.endBeat;
    project.forEachSlot([&](const PluginSlot& slot) {
      thirdParty = thirdParty || slot.plugin.rfind(kBuiltinPrefix, 0) != 0;
    });

    GraphConfig config;
    config.sampleRate = range.sampleRate;
    config.maxBlockSize = Transport::kBlockSize;
    config.offline = true;

    if (transport_ != nullptr) {
      transport_->beginOffline();
      offlineBegun = true;
    }
    ProcessorPreparer& preparer = transport_ != nullptr ? transport_->preparer() : ownPreparer_;
    AudioFilePool& files = transport_ != nullptr ? transport_->files() : ownFiles_;
    if (instances_ != nullptr) {
      instances_->sync(project);
      // Forced: every render starts from freshly reset processors.
      preparer.prepareAll(project, *instances_, config.sampleRate, config.maxBlockSize, true, true);

      // Settle policy (header): how long until the least settled instrument has had its time.
      for (const auto& track : project.tracks) {
        if (!track.instrument || track.instrument->bypass) continue;
        const PluginSlot& slot = *track.instrument;
        const bool playsMidi = std::any_of(track.clips.begin(), track.clips.end(),
                                           [](const Clip& clip) { return clip.type == ClipType::Midi; });
        if (slot.plugin.rfind(kBuiltinPrefix, 0) == 0 || !playsMidi || instances_->processorFor(slot.id) == nullptr)
          continue;
        const auto ready = instances_->readiness(slot.id);
        const double needed = setup.settleSec.value_or(ready ? ready->settleSec : 0.0);
        const double remaining = needed - (ready ? ready->loadedSec : 0.0);
        if (remaining > settleWait) {
          settleWait = remaining;
          settleFor = pluginName(slot.plugin);
        }
      }
      settleWait = std::min(settleWait, kMaxSettleWaitSec);
      project.forEachSlot([&](const PluginSlot& slot) {
        if (instances_->processorFor(slot.id) != nullptr) loadedSlots.insert(slot.id);
      });
    }
    PlaybackGraph::CompileInput input{project, product.projectDir, config,  instances_,
                                      &files,  nullptr,            nullptr, product.mediaDir};
    graph = PlaybackGraph::compile(input);
  });

  if (checkpoint) checkpoint();
  const Timebase& timebase = graph->timebase();
  OfflineRenderInput input;
  input.graph = graph;
  input.start = timebase.beatToSample(product.startBeat);
  input.end = timebase.beatToSample(product.endBeat);
  input.tailSec = setup.tailSec;
  input.stemTracks = range.stems;
  input.checkpoint = checkpoint;
  if (setup.heard)
    input.heard = [&, heardSamples = std::int64_t{0}](const float* left, const float* right, int numSamples) mutable {
      heardSamples += numSamples;
      setup.heard(timebase.sampleToBeat(input.start + heardSamples), left, right, numSamples);
    };
  // Envelopes for the tracks whose notes are checked (reportTracks).
  for (int i = 0; i < graph->trackCount(); ++i)
    if (const Track* track = product.project->findTrack(graph->trackId(i)); track != nullptr && track->instrument)
      input.envelopeTracks.insert(i);
  input.settleWaitSec = settleWait;
  input.settleFor = settleFor;
  input.prerollSec = thirdParty ? kPrerollSec : 0.0;
  if (progress)
    input.progress = [&progress](double fraction, const std::string& message) { progress(0.02 + 0.88 * fraction, message); };
  product.audio = renderOffline(input);
  product.latencySamples = graph->latencySamples();
  product.warnings = graph->warnings();
  for (int i = 0; i < graph->trackCount(); ++i) product.trackIds.push_back(graph->trackId(i));
  reportTracks(*product.project, product.audio, product.trackIds, loadedSlots, timebase, input.start, product.startBeat,
               product.endBeat, product.trackExtras, product.warnings);
  // The envelopes have served; a long render's are not kept.
  for (auto& level : product.audio.trackLevels) std::vector<float>().swap(level.envelope);
  return product;
}

json Renderer::render(const json& options, const RenderProgress& progress, const CallerInfo& caller) {
  Setup setup;
  setup.startBeat = optionalNumber(options, "start");
  setup.endBeat = optionalNumber(options, "end");
  setup.tailSec = optionalNumber(options, "tailSec");
  setup.sampleRate = optionalNumber(options, "sampleRate");
  setup.settleSec = optionalNumber(options, "settleSec");
  if (const auto it = options.find("tracks"); it != options.end() && it->is_array())
    for (const auto& id : *it)
      if (id.is_string()) setup.stemTracks.push_back(id.get<std::string>());

  // Output format: the param, else the file's extension, else WAV.
  std::string format = options.value("format", std::string());
  if (const auto file = optionalPath(options, "file"); format.empty() && file)
    if (text::toLower(files::toUtf8(file->extension())) == ".flac") format = "flac";
  if (format.empty()) format = "wav";
  const int bitDepth = options.value("bitDepth", 24);
  requireBitDepth(format, bitDepth);

  std::unique_lock<std::timed_mutex> turn(turn_, std::defer_lock);
  ExportScope scope(*this, options, format, caller, progress);  // ends before the turn passes on
  try {
    scope.takeTurn(turn);
    json result = exportFiles(options, setup, format, bitDepth, scope);
    scope.end("done", {}, std::make_shared<const json>(result));
    return result;
  } catch (const CommandError& e) {
    scope.end(e.code == errc::cancelled ? "cancelled" : "failed", e.what());
    throw;
  } catch (const std::exception& e) {
    scope.end("failed", e.what());
    throw;
  }
}

json Renderer::exportFiles(const json& options, const Setup& given, const std::string& format, int bitDepth, ExportScope& scope) {
  const auto started = std::chrono::steady_clock::now();
  const RenderProgress progress = [&scope](double fraction, const std::string& message) { scope.progress(fraction, message); };
  const std::function<void()> checkpoint = [&scope] { scope.checkpoint(); };

  Setup setup = given;
  Range range;
  std::filesystem::path mediaDir;  // empty: the project has not been saved
  session_.callOnMainThread([&] {
    scope.lockEditors();
    finishRecording();
    setup.project = std::make_shared<const Project>(session_.project());
    range = rangeOf(setup, *setup.project);
    mediaDir = session_.mediaDirectory();
  });

  // --- where it goes, checked before anything is rendered ---------------------------------------
  std::filesystem::path file = askedFile(options, format);
  const bool keepPrevious = options.value("keepPrevious", false);
  if (file.empty() || keepPrevious) media::requireAvailable(mediaDir);
  if (file.empty()) {
    // An unsaved project has no folder yet.
    const std::filesystem::path directory =
        !mediaDir.empty() ? mediaDir / Session::kRendersDir : std::filesystem::temp_directory_path() / "maxdaw-renders";
    file = normalPath(directory / files::fromUtf8(exportFileName(setup.project->name) + "." + format));
  }
  scope.setFile(file);

  struct Output {
    std::filesystem::path target;
    std::filesystem::path part;
  };
  std::filesystem::path history;
  if (keepPrevious) history = (mediaDir.empty() ? file.parent_path() : mediaDir) / Session::kHistoryDir;
  ExportFiles output(history);
  const auto announce = [&output](const std::filesystem::path& target, bool audio) {
    return Output{target, output.add(target, audio)};
  };
  const Output mixOutput = announce(file, true);
  std::map<int, Output> stemOutputs;
  for (const int index : range.stems) {
    std::filesystem::path stem = file;
    stem.replace_extension();
    stem += files::fromUtf8("." + setup.project->tracks[static_cast<std::size_t>(index)].id + "." + format);
    stemOutputs.emplace(index, announce(stem, true));
  }
  std::map<std::string, Output> imageOutputs;
  for (const auto& image : kImages)
    if (const auto target = optionalPath(options, image.key))
      imageOutputs.emplace(image.key, announce(normalPath(*target), false));
  // Stereo files, as if nothing compressed them.
  requireFreeSpace(file.parent_path(),
                   (range.seconds + setup.tailSec.value_or(kExpectedTailSec)) * range.sampleRate * 2.0 * (bitDepth / 8.0) *
                       static_cast<double>(1 + stemOutputs.size()),
                   "the export",
                   "Free some space, or export to another drive: pass file, or choose the folder for exports with "
                   "media.set (media.info lists the drives).");

  // --- the audio ----------------------------------------------------------------------------------
  scope.beginAudio(range, *setup.project);
  setup.heard = [&scope](double beat, const float* left, const float* right, int numSamples) {
    scope.audio(beat, left, right, numSamples);
  };
  Product product = run(setup, progress, checkpoint);
  juce::AudioBuffer<float>& mix = product.audio.mix;
  const double sampleRate = product.audio.sampleRate;

  json result = {{"file", files::toUtf8(file)},
                 {"format", format},
                 {"sampleRate", sampleRate},
                 {"bitDepth", bitDepth},
                 {"startBeat", product.startBeat},
                 {"endBeat", product.endBeat},
                 {"tailSec", round3(product.audio.tailSec)}};
  if (product.audio.tailTruncated) result["tailTruncated"] = true;

  if (options.value("normalize", false)) {
    // One gain for the mix, the stems and the per-track levels, so stems still add up to the mix.
    const double target = options.value("normalizePeakDb", -1.0);
    const double peak = mix.getMagnitude(0, mix.getNumSamples());
    if (peak > 1e-6) {
      const double gainDb = target - analysis::gainToDb(peak);
      const double gain = std::pow(10.0, gainDb / 20.0);
      mix.applyGain(static_cast<float>(gain));
      for (auto& [index, stem] : product.audio.stems) stem.applyGain(static_cast<float>(gain));
      for (auto& level : product.audio.trackLevels) level.applyGain(gain);
      result["normalizeGainDb"] = round1(gainDb);
    }
  }

  if (options.value("analyze", true)) {
    progress(0.9, "analysing");
    analysis::AnalyzeOptions analyzing = analyzeOptions(options);
    analyzing.checkpoint = checkpoint;
    result.update(analysis::analyze(mix, sampleRate, analyzing));
    result["sampleRate"] = sampleRate;
  } else {
    result["durationSec"] = round3(mix.getNumSamples() / sampleRate);
    result["peakDb"] = round1(analysis::gainToDb(mix.getMagnitude(0, mix.getNumSamples())));
  }

  json perTrack = json::object();
  for (std::size_t i = 0; i < product.trackIds.size(); ++i) {
    json entry = product.audio.trackLevels[i].toJson(sampleRate);
    if (i < product.trackExtras.size()) entry.update(product.trackExtras[i]);
    perTrack[product.trackIds[i]] = std::move(entry);
  }
  result["perTrack"] = perTrack;

  // --- the files, all of them beside their targets first ----------------------------------------------
  const double share = 0.05 / static_cast<double>(1 + stemOutputs.size());  // of the progress, per file
  double written = 0.94;
  const auto write = [&](const juce::AudioBuffer<float>& audio, const Output& target) {
    const std::string message = "writing " + files::toUtf8(target.target.filename());
    writeAudioFile(audio, sampleRate, target.part, format, bitDepth, [&](double fraction) {
      checkpoint();
      progress(written + share * fraction, message);
    });
    written += share;
  };
  write(mix, mixOutput);
  if (!stemOutputs.empty()) {
    json stems = json::object();
    for (const auto& [index, target] : stemOutputs) {
      write(product.audio.stems.at(index), target);
      stems[setup.project->tracks[static_cast<std::size_t>(index)].id] = files::toUtf8(target.target);
    }
    result["stems"] = stems;
  }
  for (const auto& image : kImages) {
    const auto target = imageOutputs.find(image.key);
    if (target == imageOutputs.end()) continue;
    checkpoint();
    image.write(mix, sampleRate, target->second.part);
    result[image.key] = files::toUtf8(target->second.target);
  }

  scope.beginFinishing();
  output.commit();
  if (const auto previous = output.previousOf(file); !previous.empty()) result["previous"] = files::toUtf8(previous);

  if (product.latencySamples > 0) result["latencyCompensatedSamples"] = product.latencySamples;
  if (!product.warnings.empty()) result["warnings"] = product.warnings;
  result["waitedSec"] = round1(product.audio.waitedSec);
  result["renderSec"] = round3(std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count());
  progress(1.0, "done");
  return result;
}

json Renderer::analyze(const json& options, const RenderProgress& progress, const CallerInfo& caller) {
  const std::function<void()> checkpoint = [this] { throwIfShuttingDown(); };
  analysis::AnalyzeOptions analyzing = analyzeOptions(options);
  analyzing.checkpoint = checkpoint;
  const auto file = optionalPath(options, "file");
  const std::string track = options.value("track", std::string());
  if (file.has_value() == !track.empty())
    throw CommandError(errc::invalid, "analyze needs exactly one of 'file' and 'track'",
                       "Pass --file <audio file>, or --track <id> with an optional --start/--end range in beats.");

  json result;
  if (file) {
    double sampleRate = 0;
    report(progress, 0.0, "reading " + files::toUtf8(file->filename()));
    const juce::AudioBuffer<float> audio = readAudioFile(*file, sampleRate, checkpoint);
    report(progress, 0.5, "analysing");
    result = analysis::analyze(audio, sampleRate, analyzing);
    result["file"] = files::toUtf8(*file);
    writeImages(options, audio, sampleRate, result);
    report(progress, 1.0, "done");
    return result;
  }

  Setup setup;
  setup.startBeat = optionalNumber(options, "start");
  setup.endBeat = optionalNumber(options, "end");
  setup.tailSec = optionalNumber(options, "tailSec");
  setup.settleSec = optionalNumber(options, "settleSec");
  setup.stemTracks = {track};
  std::unique_lock<std::timed_mutex> turn(turn_, std::try_to_lock);
  if (!turn.owns_lock()) {
    report(progress, 0.0, waitingText());
    while (!turn.try_lock_for(kTurnPoll)) checkpoint();
  }
  {
    const std::lock_guard<std::mutex> lock(statusMutex_);
    turnHolder_ = workOf(caller, "analysis of " + track);
  }
  Product product = run(setup, progress, checkpoint);
  const int index = product.project->trackIndex(track);
  const juce::AudioBuffer<float>& audio = product.audio.stems.at(index);
  report(progress, 0.9, "analysing");
  result = analysis::analyze(audio, product.audio.sampleRate, analyzing);
  result["track"] = track;
  result["startBeat"] = product.startBeat;
  result["endBeat"] = product.endBeat;
  if (index >= 0 && static_cast<std::size_t>(index) < product.trackExtras.size()) {
    const json& extra = product.trackExtras[static_cast<std::size_t>(index)];
    for (const char* key : {"notes", "silentNotes"})
      if (extra.contains(key)) result[key] = extra[key];
    const json level = product.audio.trackLevels[static_cast<std::size_t>(index)].toJson(product.audio.sampleRate);
    for (const char* key : {"activeSec", "activeRmsDb"})
      if (level.contains(key)) result[key] = level[key];
  }
  if (product.audio.tailTruncated) result["tailTruncated"] = true;
  writeImages(options, audio, product.audio.sampleRate, result);
  if (!product.warnings.empty()) result["warnings"] = product.warnings;
  if (product.audio.waitedSec > 0) result["waitedSec"] = round1(product.audio.waitedSec);
  report(progress, 1.0, "done");
  return result;
}

Renderer& rendererOf(Engine& engine) {
  auto* renderer = static_cast<Renderer*>(engine.renderer());
  if (renderer == nullptr) throw CommandError(errc::unsupported, "This engine has no render module");
  return *renderer;
}

}  // namespace maxdaw
