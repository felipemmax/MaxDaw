#include "engine/render/Renderer.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <thread>

#include "core/commands/CommandError.h"
#include "core/util/Files.h"
#include "core/util/Text.h"
#include "engine/Engine.h"
#include "engine/io/Transport.h"

namespace maxdaw {

namespace {

constexpr double kDefaultSettleSec = 0.5;
constexpr double kMaxRenderSeconds = 3.0 * 3600.0;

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

}  // namespace

Renderer::Renderer(Session& session, PluginInstances* instances, Transport* transport)
    : session_(session), instances_(instances), transport_(transport) {}

Renderer::Product Renderer::run(const Setup& setup) {
  const std::lock_guard<std::mutex> lock(renderMutex_);
  Product product;
  std::shared_ptr<const PlaybackGraph> graph;
  std::set<int> stemIndices;
  bool thirdParty = false;
  bool offlineBegun = false;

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
      thirdParty = thirdParty || slot.plugin.rfind("builtin:", 0) != 0;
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
  input.settleSec = setup.settleSec.value_or(thirdParty ? kDefaultSettleSec : 0.0);
  if (static_cast<double>(input.end - input.start) / timebase.sampleRate() > kMaxRenderSeconds)
    throw CommandError(errc::invalid, "The render range is longer than three hours", "Pass a shorter start..end range.");
  if (thirdParty && input.settleSec > 0)
    std::this_thread::sleep_for(std::chrono::duration<double>(input.settleSec));

  product.audio = renderOffline(input);
  product.latencySamples = graph->latencySamples();
  product.warnings = graph->warnings();
  for (int i = 0; i < graph->trackCount(); ++i) product.trackIds.push_back(graph->trackId(i));
  return product;
}

json Renderer::render(const json& options) {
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

  Product product = run(setup);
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
    result.update(analysis::analyze(mix, sampleRate));
    result["sampleRate"] = sampleRate;
  } else {
    result["durationSec"] = round3(mix.getNumSamples() / sampleRate);
    result["peakDb"] = round1(analysis::gainToDb(mix.getMagnitude(0, mix.getNumSamples())));
  }

  json perTrack = json::object();
  for (std::size_t i = 0; i < product.trackIds.size(); ++i)
    perTrack[product.trackIds[i]] = product.audio.trackLevels[i].toJson();
  result["perTrack"] = perTrack;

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
  result["renderSec"] = round3(std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count());
  return result;
}

json Renderer::analyze(const json& options) {
  const auto file = optionalPath(options, "file");
  const std::string track = options.value("track", std::string());
  if (file.has_value() == !track.empty())
    throw CommandError(errc::invalid, "analyze needs exactly one of 'file' and 'track'",
                       "Pass --file <audio file>, or --track <id> with an optional --start/--end range in beats.");

  json result;
  if (file) {
    double sampleRate = 0;
    const juce::AudioBuffer<float> audio = readAudioFile(*file, sampleRate);
    result = analysis::analyze(audio, sampleRate);
    result["file"] = files::toUtf8(*file);
    writeImages(options, audio, sampleRate, result);
    return result;
  }

  Setup setup;
  setup.startBeat = optionalNumber(options, "start");
  setup.endBeat = optionalNumber(options, "end");
  setup.tailSec = optionalNumber(options, "tailSec");
  setup.stemTracks = {track};
  Product product = run(setup);
  const int index = product.project->trackIndex(track);
  const juce::AudioBuffer<float>& audio = product.audio.stems.at(index);
  result = analysis::analyze(audio, product.audio.sampleRate);
  result["track"] = track;
  result["startBeat"] = product.startBeat;
  result["endBeat"] = product.endBeat;
  writeImages(options, audio, product.audio.sampleRate, result);
  if (!product.warnings.empty()) result["warnings"] = product.warnings;
  return result;
}

Renderer& rendererOf(Engine& engine) {
  auto* renderer = static_cast<Renderer*>(engine.renderer());
  if (renderer == nullptr) throw CommandError(errc::unsupported, "This engine has no render module");
  return *renderer;
}

}  // namespace maxdaw
