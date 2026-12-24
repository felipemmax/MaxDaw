#include "engine/render/Renderer.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <set>

#include "core/commands/CommandError.h"
#include "core/model/Comments.h"
#include "core/music/Theory.h"
#include "core/util/Files.h"
#include "core/util/Text.h"
#include "engine/Engine.h"
#include "engine/io/Transport.h"

namespace maxdaw {

namespace {

constexpr double kPrerollSec = 0.5;     // silence after the switch to non-realtime mode
constexpr double kMaxSettleWaitSec = 60.0;
constexpr double kMaxRenderSeconds = 3.0 * 3600.0;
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

// A file name made from a project or track name: letters, digits, '-', '_' and '.' only.
std::string safeName(const std::string& name) {
  std::string out;
  for (const char c : name) {
    const bool keep = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
    out += keep ? c : '_';
  }
  return out.empty() ? "render" : out;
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

void writeImages(const json& options, const juce::AudioBuffer<float>& audio, double sampleRate, json& result) {
  if (const auto file = optionalPath(options, "spectrogram")) {
    analysis::writeSpectrogramPng(audio, sampleRate, *file);
    result["spectrogram"] = files::toUtf8(*file);
  }
  if (const auto file = optionalPath(options, "waveform")) {
    analysis::writeWaveformPng(audio, sampleRate, *file);
    result["waveform"] = files::toUtf8(*file);
  }
}

// --- what the tracks played ----------------------------------------------------------------

constexpr double kNoteSilentDb = -80.0;  // a note whose start never exceeds this made no sound
constexpr double kNoteProbeSec = 0.3;    // how much of a note's start is looked at
constexpr double kAudibleFaderDb = -60.0;

bool soloExcluded(const Project& project, const Track& track) {
  const bool anySolo = std::any_of(project.tracks.begin(), project.tracks.end(), [](const Track& t) { return t.solo; });
  return anySolo && !track.solo;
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

Renderer::Product Renderer::run(const Setup& setup, const RenderProgress& progress) {
  report(progress, 0.0, "preparing plugins");
  const std::lock_guard<std::mutex> lock(renderMutex_);
  Product product;
  std::shared_ptr<const PlaybackGraph> graph;
  std::set<int> stemIndices;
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
    product.project = std::make_shared<const Project>(session_.project());
    const Project& project = *product.project;
    if (session_.hasDirectory()) product.projectDir = session_.directory();

    double endBeat = 0;
    for (const auto& track : project.tracks)
      for (const auto& clip : track.clips) endBeat = std::max(endBeat, clip.end());
    product.startBeat = std::max(0.0, setup.startBeat.value_or(0.0));
    product.endBeat = setup.endBeat.value_or(endBeat);
    if (product.endBeat <= product.startBeat)
      throw CommandError(errc::state,
                         setup.endBeat || setup.startBeat ? "The render range is empty" : "The project has no clips to render",
                         "Add clips first, or pass start and end (in beats) with end > start.");

    for (const auto& id : setup.stemTracks) {
      if (id == "*") {
        for (std::size_t i = 0; i < project.tracks.size(); ++i) stemIndices.insert(static_cast<int>(i));
      } else {
        project.requireTrack(id);
        stemIndices.insert(project.trackIndex(id));
      }
    }
    project.forEachSlot([&](const PluginSlot& slot) {
      thirdParty = thirdParty || slot.plugin.rfind(kBuiltinPrefix, 0) != 0;
    });

    GraphConfig config;
    config.sampleRate = setup.sampleRate.value_or(project.sampleRate);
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
    PlaybackGraph::CompileInput input{project, product.projectDir, config, instances_, &files, nullptr, nullptr};
    graph = PlaybackGraph::compile(input);
  });

  const Timebase& timebase = graph->timebase();
  OfflineRenderInput input;
  input.graph = graph;
  input.start = timebase.beatToSample(product.startBeat);
  input.end = timebase.beatToSample(product.endBeat);
  input.tailSec = setup.tailSec;
  input.stemTracks = stemIndices;
  // Envelopes for the tracks whose notes are checked (reportTracks).
  for (int i = 0; i < graph->trackCount(); ++i)
    if (const Track* track = product.project->findTrack(graph->trackId(i)); track != nullptr && track->instrument)
      input.envelopeTracks.insert(i);
  input.settleWaitSec = settleWait;
  input.settleFor = settleFor;
  input.prerollSec = thirdParty ? kPrerollSec : 0.0;
  if (progress)
    input.progress = [&progress](double fraction, const std::string& message) { progress(0.02 + 0.88 * fraction, message); };
  if (static_cast<double>(input.end - input.start) / timebase.sampleRate() > kMaxRenderSeconds)
    throw CommandError(errc::invalid, "The render range is longer than three hours", "Pass a shorter start..end range.");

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

json Renderer::render(const json& options, const RenderProgress& progress) {
  const auto started = std::chrono::steady_clock::now();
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
  std::optional<std::filesystem::path> file = optionalPath(options, "file");
  std::string format = options.value("format", std::string());
  if (format.empty() && file) {
    const std::string extension = text::toLower(files::toUtf8(file->extension()));
    if (extension == ".flac") format = "flac";
  }
  if (format.empty()) format = "wav";
  const int bitDepth = options.value("bitDepth", 24);
  if (format != "wav" && format != "flac")
    throw CommandError(errc::invalid, "Unknown audio format '" + format + "'", "Use wav or flac.");

  Product product = run(setup, progress);
  const Project& project = *product.project;
  juce::AudioBuffer<float>& mix = product.audio.mix;
  const double sampleRate = product.audio.sampleRate;

  if (!file) {
    // No file given: next to the project when it has a directory, else a temp folder.
    const std::filesystem::path directory =
        !product.projectDir.empty() ? product.projectDir / Session::kRendersDir
                                    : std::filesystem::temp_directory_path() / "maxdaw-renders";
    file = directory / files::fromUtf8(safeName(project.name));
  }
  if (file->extension().empty()) file->replace_extension("." + format);

  json result = {{"file", files::toUtf8(*file)},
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
    report(progress, 0.9, "analysing");
    result.update(analysis::analyze(mix, sampleRate, analyzeOptions(options)));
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

  report(progress, 0.95, "writing " + files::toUtf8(file->filename()));
  writeAudioFile(mix, sampleRate, *file, format, bitDepth);
  if (!product.audio.stems.empty()) {
    json stems = json::object();
    for (const auto& [index, audio] : product.audio.stems) {
      const std::string& id = product.trackIds[static_cast<std::size_t>(index)];
      std::filesystem::path stemFile = *file;
      stemFile.replace_extension();
      stemFile += files::fromUtf8("." + id + "." + format);
      writeAudioFile(audio, sampleRate, stemFile, format, bitDepth);
      stems[id] = files::toUtf8(stemFile);
    }
    result["stems"] = stems;
  }
  writeImages(options, mix, sampleRate, result);

  if (product.latencySamples > 0) result["latencyCompensatedSamples"] = product.latencySamples;
  if (!product.warnings.empty()) result["warnings"] = product.warnings;
  result["waitedSec"] = round1(product.audio.waitedSec);
  result["renderSec"] = round3(std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count());
  report(progress, 1.0, "done");
  return result;
}

json Renderer::analyze(const json& options, const RenderProgress& progress) {
  const auto file = optionalPath(options, "file");
  const std::string track = options.value("track", std::string());
  if (file.has_value() == !track.empty())
    throw CommandError(errc::invalid, "analyze needs exactly one of 'file' and 'track'",
                       "Pass --file <audio file>, or --track <id> with an optional --start/--end range in beats.");

  json result;
  if (file) {
    double sampleRate = 0;
    report(progress, 0.0, "reading " + files::toUtf8(file->filename()));
    const juce::AudioBuffer<float> audio = readAudioFile(*file, sampleRate);
    report(progress, 0.5, "analysing");
    result = analysis::analyze(audio, sampleRate, analyzeOptions(options));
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
  Product product = run(setup, progress);
  const int index = product.project->trackIndex(track);
  const juce::AudioBuffer<float>& audio = product.audio.stems.at(index);
  report(progress, 0.9, "analysing");
  result = analysis::analyze(audio, product.audio.sampleRate, analyzeOptions(options));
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
