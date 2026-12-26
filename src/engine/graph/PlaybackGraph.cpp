#include "engine/graph/PlaybackGraph.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "core/model/Validation.h"
#include "core/session/MediaFolder.h"
#include "core/util/Files.h"
#include "engine/plugins/PluginBuses.h"
#include "engine/plugins/PluginPlayHead.h"
#include "engine/plugins/StereoAdapter.h"

namespace maxdaw {

namespace {

constexpr float kSilenceDb = -150.0f;
constexpr double kPi = 3.14159265358979323846;
// Room for a dense block; beyond it note-ons are dropped rather than allocating.
constexpr int kMidiBufferBytes = 1 << 16;
constexpr int kMidiSoftLimitBytes = kMidiBufferBytes - 4096;
// Note-offs and controllers kept for the next block when an instrument was busy.
constexpr int kCarryBytes = 1 << 13;
constexpr int kCarrySoftLimitBytes = kCarryBytes - 64;

// What the graph runs is what the plugin module hands out; latency and parameters
// belong to the plugin inside a stereo adapter.
juce::AudioProcessor& pluginOf(juce::AudioProcessor& processor) { return StereoAdapter::unwrap(processor); }

int latencyOf(juce::AudioProcessor& processor) { return std::max(0, pluginOf(processor).getLatencySamples()); }

float dbToGain(double db) { return db <= limits::minVolumeDb ? 0.0f : static_cast<float>(std::pow(10.0, db / 20.0)); }

float gainToDb(float gain) { return gain <= 1e-7f ? kSilenceDb : std::max(kSilenceDb, 20.0f * std::log10(gain)); }

std::size_t bytesFor(int samples) { return sizeof(float) * static_cast<std::size_t>(samples); }

void copyWithRamp(float* dest, const float* source, int n, float from, float to) {
  if (from == to) {
    if (from == 1.0f) {
      std::memcpy(dest, source, bytesFor(n));
    } else {
      for (int i = 0; i < n; ++i) dest[i] = source[i] * from;
    }
    return;
  }
  const float step = (to - from) / static_cast<float>(n);
  float gain = from;
  for (int i = 0; i < n; ++i) {
    dest[i] = source[i] * gain;
    gain += step;
  }
}

void addTo(float* dest, const float* source, int n) {
  for (int i = 0; i < n; ++i) dest[i] += source[i];
}

// Events at the same sample: note-offs first so a repeated note retriggers, then
// controllers so they apply to the notes that start with them.
enum EventOrder : std::uint8_t { orderNoteOff = 0, orderController = 1, orderNoteOn = 2 };

struct SequenceEvent {
  std::int64_t sample = 0;
  std::uint8_t order = 0;
  std::uint8_t status = 0;
  std::uint8_t data1 = 0;
  std::uint8_t data2 = 0;
};

struct NoteSpan {
  std::int64_t on = 0;
  std::int64_t off = 0;
  std::uint8_t pitch = 0;
};

// Windowed-sinc interpolation table for one resampling ratio (file rate / graph rate).
struct SincTable {
  static constexpr int kPhases = 256;
  int halfWidth = 12;       // taps on each side of the read position
  std::vector<float> rows;  // (kPhases + 1) rows of 2 * halfWidth coefficients

  explicit SincTable(double ratio) {
    // Downsampling needs a lower cutoff and a proportionally longer kernel.
    const double cutoff = ratio > 1.0 ? 1.0 / ratio : 1.0;
    halfWidth = std::clamp(static_cast<int>(std::ceil(12.0 * std::max(1.0, ratio))), 12, 96);
    const int taps = 2 * halfWidth;
    rows.resize(static_cast<std::size_t>((kPhases + 1) * taps));
    for (int phase = 0; phase <= kPhases; ++phase) {
      const double fraction = static_cast<double>(phase) / kPhases;
      double sum = 0;
      float* row = rows.data() + static_cast<std::size_t>(phase * taps);
      for (int tap = 0; tap < taps; ++tap) {
        const double x = (tap - halfWidth + 1) - fraction;
        const double t = x / halfWidth;
        double value = 0;
        if (std::abs(t) < 1.0) {
          const double window = 0.42 + 0.5 * std::cos(kPi * t) + 0.08 * std::cos(2.0 * kPi * t);
          const double arg = kPi * x * cutoff;
          value = cutoff * (std::abs(arg) < 1e-9 ? 1.0 : std::sin(arg) / arg) * window;
        }
        row[tap] = static_cast<float>(value);
        sum += value;
      }
      // Exact unity gain at DC for every phase.
      if (std::abs(sum) > 1e-12)
        for (int tap = 0; tap < taps; ++tap) row[tap] = static_cast<float>(row[tap] / sum);
    }
  }
};

struct AudioClipNode {
  std::string clipId;
  std::int64_t start = 0;  // timeline samples
  std::int64_t end = 0;
  std::shared_ptr<AudioFileSource> source;
  double fileStart = 0;  // file frame played at `start`
  double ratio = 1;      // file frames per output sample
  float gain = 1;
  std::int64_t fadeIn = 0;  // samples
  std::int64_t fadeOut = 0;
  std::shared_ptr<const SincTable> sinc;  // nullptr: frames are copied 1:1
};

// Everything a track's clips compile to. Immutable and shared between graphs.
struct TrackSequence {
  std::vector<SequenceEvent> events;       // sorted by (sample, order)
  std::vector<SequenceEvent> controllers;  // the controller/bend subset, for chasing
  std::vector<NoteSpan> spans;             // sorted by `on`
  std::vector<AudioClipNode> audioClips;
  double maxRatio = 1;
  int maxHalfWidth = 0;
  std::int64_t end = 0;
  std::vector<std::string> warnings;
};

struct DelayLine {
  std::vector<float> left, right;
  int position = 0;

  void resize(int delaySamples) {
    left.assign(static_cast<std::size_t>(std::max(delaySamples, 0)), 0.0f);
    right.assign(left.size(), 0.0f);
    position = 0;
  }
  int delay() const { return static_cast<int>(left.size()); }

  void process(float* l, float* r, int n) {
    const int size = delay();
    if (size == 0) return;
    for (int i = 0; i < n; ++i) {
      const auto index = static_cast<std::size_t>(position);
      const float outL = left[index];
      const float outR = right[index];
      left[index] = l[i];
      right[index] = r[i];
      l[i] = outL;
      r[i] = outR;
      if (++position == size) position = 0;
    }
  }
};

// Per-edge DSP state: gain smoothing and the compensation delay.
struct EdgeState {
  DelayLine delay;
  float gainL = 0;
  float gainR = 0;
  bool primed = false;
};

struct Meter {
  std::atomic<float> peak[2] = {0.0f, 0.0f};
  std::atomic<float> meanSquare[2] = {0.0f, 0.0f};
  float smoothed[2] = {0.0f, 0.0f};  // processing thread only

  void measure(const float* l, const float* r, int n, double sampleRate) {
    const float* channels[2] = {l, r};
    const auto keep = static_cast<float>(std::exp(-static_cast<double>(n) / (0.3 * sampleRate)));
    for (int ch = 0; ch < 2; ++ch) {
      float peakNow = 0;
      float sum = 0;
      for (int i = 0; i < n; ++i) {
        const float v = channels[ch][i];
        peakNow = std::max(peakNow, std::abs(v));
        sum += v * v;
      }
      if (peakNow > peak[ch].load(std::memory_order_relaxed)) peak[ch].store(peakNow, std::memory_order_relaxed);
      smoothed[ch] = smoothed[ch] * keep + (sum / static_cast<float>(n)) * (1.0f - keep);
      meanSquare[ch].store(smoothed[ch], std::memory_order_relaxed);
    }
  }

  json read() {
    json peaks = json::array();
    json rms = json::array();
    for (int ch = 0; ch < 2; ++ch) {
      const float peakDb = gainToDb(peak[ch].exchange(0.0f, std::memory_order_relaxed));
      const float rmsDb = gainToDb(std::sqrt(meanSquare[ch].load(std::memory_order_relaxed)));
      peaks.push_back(std::round(static_cast<double>(peakDb) * 10.0) / 10.0);
      rms.push_back(std::round(static_cast<double>(rmsDb) * 10.0) / 10.0);
    }
    return json{{"peakDb", peaks}, {"rmsDb", rms}};
  }
};

// Track state that outlives one graph (see the header).
struct TrackRuntime {
  juce::AudioBuffer<float> input;   // what buses and sends delivered this block
  juce::AudioBuffer<float> buffer;  // the track's signal
  juce::MidiBuffer midi;
  // Releases the instrument missed because it was busy (its callback lock was taken
  // by a state change): delivered at the start of the next block so nothing hangs.
  juce::MidiBuffer carry;
  std::array<std::uint8_t, 128> sequenceNotes{};  // notes the sequence has sounding
  bool sustainSent = false;
  bool bendSent = false;
  // The instrument was bypassed for at least one block: the MIDI of those blocks
  // (note-offs included) never reached it, so whatever it still holds is released when
  // it plays again.
  bool instrumentSkipped = false;
  Meter meter;

  explicit TrackRuntime(int maxBlock) : input(2, maxBlock), buffer(2, maxBlock) {
    input.clear();
    buffer.clear();
    midi.ensureSize(kMidiBufferBytes);
    carry.ensureSize(kCarryBytes);
  }

  // Keeps what must not be lost from a block the instrument did not process.
  void carryReleases() {
    for (const auto metadata : midi) {
      if (carry.data.size() > kCarrySoftLimitBytes) break;
      const std::uint8_t* raw = metadata.data;
      if (metadata.numBytes < 1) continue;
      const int type = raw[0] & 0xF0;
      const bool release = type == 0x80 || (type == 0x90 && metadata.numBytes >= 3 && raw[2] == 0);
      if (release || type == 0xB0 || type == 0xE0) carry.addEvent(raw, metadata.numBytes, 0);
    }
  }
};

struct MasterRuntime {
  float gain = 1;
  bool primed = false;
  Meter meter;
};

enum class LaneKind { Volume, Pan, Mute, Parameter };

struct Lane {
  LaneKind kind = LaneKind::Volume;
  std::vector<AutomationPoint> points;          // sorted by beat, never empty
  std::shared_ptr<juce::AudioProcessor> owner;  // keeps `parameter` alive
  juce::AudioProcessorParameter* parameter = nullptr;
  mutable float lastApplied = std::numeric_limits<float>::quiet_NaN();
};

double evaluate(const std::vector<AutomationPoint>& points, double beat) {
  if (beat <= points.front().beat) return points.front().value;
  if (beat >= points.back().beat) return points.back().value;
  const auto next = std::upper_bound(points.begin(), points.end(), beat,
                                     [](double b, const AutomationPoint& point) { return b < point.beat; });
  const auto previous = next - 1;
  const double span = next->beat - previous->beat;
  if (span <= 0) return next->value;
  return previous->value + (next->value - previous->value) * (beat - previous->beat) / span;
}

struct Edge {
  int destination = -1;  // node index, -1 = master
  bool pre = false;
  float gain = 1;       // send level
  bool open = true;     // solo logic lets this edge through
  bool enabled = true;  // false: dropped at compile (no such destination, or it would close a cycle)
  std::shared_ptr<EdgeState> state;
};

// An instrument output beyond the main one, playing into another track.
struct ExtraOutput {
  int number = 2;
  BusSpan span;
  Edge edge;
};

struct SlotNode {
  std::string id;
  std::shared_ptr<juce::AudioProcessor> processor;
  bool bypass = false;
  int channels = 2;
  int latency = 0;
  // Effects: the sidechain input and the track that feeds it (-1 = nothing: silence).
  BusSpan sidechain;
  int sidechainSource = -1;
  std::shared_ptr<EdgeState> sidechainState;
  std::vector<ExtraOutput> outputs;  // instruments
  bool active() const { return processor != nullptr && !bypass; }

  // False while the processor's buses are not the ones this graph was compiled for (it
  // is being laid out for the next graph). Audio thread, under the callback lock.
  bool laidOutAsCompiled() const {
    return processChannels(*processor) == channels &&
           (sidechain.count == 0 || sidechainSpan(*processor) == sidechain) &&
           std::all_of(outputs.begin(), outputs.end(), [this](const ExtraOutput& extra) {
             return extra.span.count == 0 || outputSpan(*processor, extra.number) == extra.span;
           });
  }
};

bool equalsIgnoreCase(const juce::String& a, const std::string& b) {
  return a.equalsIgnoreCase(juce::String::fromUTF8(b.c_str()));
}

juce::AudioProcessorParameter* findParameter(juce::AudioProcessor& processor, const std::string& name) {
  const auto& parameters = pluginOf(processor).getParameters();
  if (!name.empty() && std::all_of(name.begin(), name.end(), [](char c) { return c >= '0' && c <= '9'; })) {
    const int index = std::atoi(name.c_str());
    return index < parameters.size() ? parameters[index] : nullptr;
  }
  for (auto* parameter : parameters) {
    if (const auto* hosted = dynamic_cast<juce::HostedAudioProcessorParameter*>(parameter))
      if (equalsIgnoreCase(hosted->getParameterID(), name)) return parameter;
  }
  for (auto* parameter : parameters)
    if (equalsIgnoreCase(parameter->getName(256), name)) return parameter;
  return nullptr;
}

using SincCache = std::map<long long, std::shared_ptr<const SincTable>>;

std::shared_ptr<const TrackSequence> compileSequence(const Track& track, const Timebase& timebase,
                                                     const std::filesystem::path& projectDir,
                                                     const std::filesystem::path& mediaDir, AudioFilePool* files,
                                                     SincCache& sincCache) {
  auto sequence = std::make_shared<TrackSequence>();
  const double sampleRate = timebase.sampleRate();

  for (const auto& clip : track.clips) {
    const std::int64_t clipStart = timebase.beatToSample(clip.start);
    const std::int64_t clipEnd = std::max(clipStart + 1, timebase.beatToSample(clip.end()));
    sequence->end = std::max(sequence->end, clipEnd);

    if (clip.type == ClipType::Audio) {
      if (files == nullptr) continue;
      std::filesystem::path file = files::fromUtf8(clip.file);
      if (file.is_relative()) {
        if (projectDir.empty()) {
          sequence->warnings.push_back("clip " + clip.id + ": '" + clip.file +
                                       "' is relative and the project has no directory yet");
          continue;
        }
        file = media::resolve(projectDir, mediaDir, clip.file);
      }
      std::string error;
      auto source = files->open(file, error);
      if (source == nullptr) {
        sequence->warnings.push_back("clip " + clip.id + ": " + error);
        continue;
      }
      AudioClipNode node;
      node.clipId = clip.id;
      node.start = clipStart;
      node.end = clipEnd;
      node.fileStart = clip.offsetSec * source->sampleRate();
      node.ratio = source->sampleRate() / sampleRate;
      node.gain = dbToGain(clip.gainDb);
      node.fadeIn = std::clamp<std::int64_t>(timebase.beatToSample(clip.start + clip.fadeIn) - clipStart, 0,
                                             clipEnd - clipStart);
      node.fadeOut = std::clamp<std::int64_t>(clipEnd - timebase.beatToSample(clip.end() - clip.fadeOut), 0,
                                              clipEnd - clipStart);
      const bool direct = std::abs(node.ratio - 1.0) < 1e-12 && node.fileStart == std::floor(node.fileStart);
      if (!direct) {
        auto& table = sincCache[std::llround(node.ratio * 1e9)];
        if (table == nullptr) table = std::make_shared<const SincTable>(node.ratio);
        node.sinc = table;
        sequence->maxHalfWidth = std::max(sequence->maxHalfWidth, table->halfWidth);
      }
      sequence->maxRatio = std::max(sequence->maxRatio, node.ratio);
      node.source = std::move(source);
      sequence->audioClips.push_back(std::move(node));
      continue;
    }

    for (const auto& note : clip.notes) {
      // A note belongs to the clip when it starts inside it; it is cut at the clip end.
      if (note.start < 0 || note.start >= clip.length || note.length <= 0) continue;
      const double endBeat = std::min(note.start + note.length, clip.length);
      NoteSpan span;
      span.on = timebase.beatToSample(clip.start + note.start);
      span.off = std::max(span.on + 1, timebase.beatToSample(clip.start + endBeat));
      span.pitch = static_cast<std::uint8_t>(std::clamp(note.pitch, 0, 127));
      const auto velocity = static_cast<std::uint8_t>(std::clamp(note.velocity, 1, 127));
      sequence->spans.push_back(span);
      sequence->events.push_back({span.on, orderNoteOn, 0x90, span.pitch, velocity});
      sequence->events.push_back({span.off, orderNoteOff, 0x80, span.pitch, 0});
    }
    for (const auto& event : clip.cc) {
      if (event.beat < 0 || event.beat >= clip.length) continue;
      sequence->events.push_back({timebase.beatToSample(clip.start + event.beat), orderController, 0xB0,
                                  static_cast<std::uint8_t>(std::clamp(event.controller, 0, 127)),
                                  static_cast<std::uint8_t>(std::clamp(event.value, 0, 127))});
    }
    for (const auto& event : clip.bend) {
      if (event.beat < 0 || event.beat >= clip.length) continue;
      const int value = std::clamp(event.value, -8192, 8191) + 8192;
      sequence->events.push_back({timebase.beatToSample(clip.start + event.beat), orderController, 0xE0,
                                  static_cast<std::uint8_t>(value & 0x7F),
                                  static_cast<std::uint8_t>((value >> 7) & 0x7F)});
    }
  }

  std::stable_sort(sequence->events.begin(), sequence->events.end(),
                   [](const SequenceEvent& a, const SequenceEvent& b) {
                     return a.sample != b.sample ? a.sample < b.sample : a.order < b.order;
                   });
  std::stable_sort(sequence->spans.begin(), sequence->spans.end(),
                   [](const NoteSpan& a, const NoteSpan& b) { return a.on < b.on; });
  for (const auto& event : sequence->events)
    if (event.order == orderController) sequence->controllers.push_back(event);
  return sequence;
}

}  // namespace

std::uint64_t trackKey(std::string_view trackId) {
  std::uint64_t hash = 1469598103934665603ull;
  for (const char c : trackId) {
    hash ^= static_cast<unsigned char>(c);
    hash *= 1099511628211ull;
  }
  return hash == 0 ? 1 : hash;
}

struct PlaybackGraph::TrackNode {
  std::string id;
  std::string name;
  std::uint64_t key = 0;
  // MIDI channel (0-based) of everything the instrument is sent; Track::extra
  // "midiChannel" (1..16, 10 = drums, set by midi.import), else channel 1.
  std::uint8_t channel = 0;
  // An explicit channel also re-channels live input and auditions to it.
  bool rechannelLive = false;
  bool armed = false;
  bool mute = false;
  double volumeDb = 0;
  double pan = 0;
  std::shared_ptr<const TrackSequence> sequence;
  std::optional<SlotNode> instrument;
  std::vector<SlotNode> fx;
  std::vector<Lane> lanes;
  Edge output;
  std::vector<Edge> sends;
  // Delays the track's own sources so they line up with late bus input.
  std::shared_ptr<EdgeState> ownDelay;
  std::shared_ptr<TrackRuntime> runtime;
  int inputLatency = 0;
  int outputLatency = 0;
};

// Buffers one process() call works in. Owned by the graph, used by its one
// processing thread.
struct PlaybackGraph::Scratch {
  juce::AudioBuffer<float> master;
  juce::AudioBuffer<float> edge;
  juce::AudioBuffer<float> source;  // instrument output and clips, before the own-delay
  juce::AudioBuffer<float> wide;    // for processors with more than two channels
  juce::AudioBuffer<float> silence;
  std::vector<float> fileLeft, fileRight;
  juce::MidiBuffer emptyMidi;
};

struct PlaybackGraph::Detail {
  Scratch scratch;
  std::vector<SlotNode> masterFx;
  double masterVolumeDb = 0;
  std::shared_ptr<MasterRuntime> master;
  // Edge states by key, so the next graph can take them over.
  std::map<std::string, std::shared_ptr<EdgeState>> edgeStates;
  SincCache sincTables;

  // False when the slot was skipped (left/right may be anything then). An extra output
  // is in scratch.wide, at its span, until the next runSlot.
  bool runSlot(const GraphConfig& config, const SlotNode& slot, float* left, float* right, int n,
               juce::MidiBuffer& midi, const float* keyLeft = nullptr, const float* keyRight = nullptr);
  void renderClip(const GraphConfig& config, const AudioClipNode& clip, std::int64_t position, float* left,
                  float* right, int n);
};

PlaybackGraph::PlaybackGraph() : detail_(std::make_unique<Detail>()) {}
PlaybackGraph::~PlaybackGraph() = default;

int PlaybackGraph::trackCount() const { return static_cast<int>(nodes_.size()); }
const std::string& PlaybackGraph::trackId(int index) const { return nodes_[static_cast<std::size_t>(index)].id; }
const std::string& PlaybackGraph::trackName(int index) const { return nodes_[static_cast<std::size_t>(index)].name; }

int PlaybackGraph::trackIndex(std::string_view id) const {
  for (std::size_t i = 0; i < nodes_.size(); ++i)
    if (nodes_[i].id == id) return static_cast<int>(i);
  return -1;
}

int PlaybackGraph::trackLatency(int index) const { return nodes_[static_cast<std::size_t>(index)].outputLatency; }

bool PlaybackGraph::latencyChanged() const {
  const auto changed = [](const SlotNode& slot) {
    return slot.processor != nullptr && !slot.bypass && latencyOf(*slot.processor) != slot.latency;
  };
  for (const auto& node : nodes_) {
    if (node.instrument && changed(*node.instrument)) return true;
    if (std::any_of(node.fx.begin(), node.fx.end(), changed)) return true;
  }
  return std::any_of(detail_->masterFx.begin(), detail_->masterFx.end(), changed);
}

// ---------------------------------------------------------------------------------
// compile
// ---------------------------------------------------------------------------------

std::shared_ptr<const PlaybackGraph> PlaybackGraph::compile(const CompileInput& input) {
  std::shared_ptr<PlaybackGraph> graph(new PlaybackGraph());
  const Project& project = input.project;
  const PlaybackGraph* previous = input.previous;
  graph->config_ = input.config;
  graph->config_.maxBlockSize = std::max(16, input.config.maxBlockSize);
  graph->timebase_ = Timebase(project, input.config.sampleRate);
  graph->loop_ = project.loop;
  Detail& detail = *graph->detail_;
  const int maxBlock = graph->config_.maxBlockSize;

  // State and compiled events can only be taken over from a graph with the same timing.
  const bool compatible = previous != nullptr && previous->config_ == graph->config_;
  const bool sameTiming = compatible && previous->timebase_.sameMapping(graph->timebase_);
  if (compatible) detail.sincTables = previous->detail_->sincTables;

  const auto makeSlot = [&](const PluginSlot& slot) {
    SlotNode node;
    node.id = slot.id;
    node.bypass = slot.bypass;
    if (input.instances != nullptr) node.processor = input.instances->processorFor(slot.id);
    if (node.processor != nullptr) {
      node.channels = processChannels(*node.processor);
      node.latency = node.bypass ? 0 : latencyOf(*node.processor);
      if (!slot.sidechain.empty()) {
        node.sidechain = sidechainSpan(*node.processor);
        if (node.sidechain.count == 0)
          graph->warnings_.push_back("slot " + slot.id + " (" + slot.plugin + ") did not open a sidechain input; " +
                                     slot.sidechain + " does not reach it");
      }
      for (const auto& route : slot.outputs) {
        node.outputs.push_back({route.output, outputSpan(*node.processor, route.output), {}});
        if (node.outputs.back().span.count == 0)
          graph->warnings_.push_back("slot " + slot.id + " (" + slot.plugin + ") did not open output " +
                                     std::to_string(route.output) + "; track " + route.to + " gets nothing from it");
      }
    } else if (input.instances != nullptr) {
      graph->warnings_.push_back("slot " + slot.id + " (" + slot.plugin + ") has no live plugin instance");
    }
    return node;
  };

  // --- nodes ---------------------------------------------------------------------
  const std::size_t trackCount = project.tracks.size();
  graph->nodes_.resize(trackCount);
  int maxChannels = 2;
  double maxRatio = 1;
  int maxHalfWidth = 0;
  for (std::size_t i = 0; i < trackCount; ++i) {
    const Track& track = project.tracks[i];
    TrackNode& node = graph->nodes_[i];
    node.id = track.id;
    node.name = track.name;
    node.key = trackKey(track.id);
    if (const auto channel = track.extra.find("midiChannel");
        channel != track.extra.end() && channel->is_number_integer()) {
      node.channel = static_cast<std::uint8_t>(std::clamp(channel->get<int>(), 1, 16) - 1);
      node.rechannelLive = true;
    }
    node.armed = track.arm;
    node.mute = track.mute;
    node.volumeDb = track.volumeDb;
    node.pan = track.pan;
    graph->anyArmed_ = graph->anyArmed_ || track.arm;

    const TrackNode* old = nullptr;
    if (compatible) {
      const int oldIndex = previous->trackIndex(track.id);
      if (oldIndex >= 0) old = &previous->nodes_[static_cast<std::size_t>(oldIndex)];
    }
    const bool clean =
        old != nullptr && sameTiming && input.dirtyTracks != nullptr && input.dirtyTracks->count(track.id) == 0;
    node.sequence = clean ? old->sequence
                          : compileSequence(track, graph->timebase_, input.projectDir, input.mediaDir, input.files,
                                            detail.sincTables);
    node.runtime = old != nullptr ? old->runtime : std::make_shared<TrackRuntime>(maxBlock);
    for (const auto& warning : node.sequence->warnings) graph->warnings_.push_back(warning);
    graph->contentEnd_ = std::max(graph->contentEnd_, node.sequence->end);
    maxRatio = std::max(maxRatio, node.sequence->maxRatio);
    maxHalfWidth = std::max(maxHalfWidth, node.sequence->maxHalfWidth);

    if (track.instrument) node.instrument = makeSlot(*track.instrument);
    for (const auto& slot : track.fx) node.fx.push_back(makeSlot(slot));
    if (node.instrument) maxChannels = std::max(maxChannels, node.instrument->channels);
    for (const auto& slot : node.fx) maxChannels = std::max(maxChannels, slot.channels);

    for (const auto& lane : track.automation) {
      if (lane.points.empty()) continue;
      Lane compiled;
      compiled.points = lane.points;
      std::stable_sort(compiled.points.begin(), compiled.points.end(),
                       [](const AutomationPoint& a, const AutomationPoint& b) { return a.beat < b.beat; });
      if (lane.target == "volume") {
        compiled.kind = LaneKind::Volume;
      } else if (lane.target == "pan") {
        compiled.kind = LaneKind::Pan;
      } else if (lane.target == "mute") {
        compiled.kind = LaneKind::Mute;
      } else {
        compiled.kind = LaneKind::Parameter;
        const auto colon = lane.target.find(':');
        if (colon != std::string::npos && input.instances != nullptr)
          compiled.owner = input.instances->processorFor(lane.target.substr(0, colon));
        if (compiled.owner != nullptr)
          compiled.parameter = findParameter(*compiled.owner, lane.target.substr(colon + 1));
        if (compiled.parameter == nullptr) {
          if (input.instances != nullptr)
            graph->warnings_.push_back("track " + track.id + ": automation target '" + lane.target +
                                       "' does not name a parameter of a live plugin");
          continue;
        }
      }
      node.lanes.push_back(std::move(compiled));
    }
  }

  for (const auto& slot : project.master.fx) {
    detail.masterFx.push_back(makeSlot(slot));
    maxChannels = std::max(maxChannels, detail.masterFx.back().channels);
  }
  detail.masterVolumeDb = project.master.volumeDb;
  detail.master = compatible ? previous->detail_->master : std::make_shared<MasterRuntime>();

  // --- edges and processing order ----------------------------------------------------
  const auto indexOf = [&](const std::string& id) { return id == kMasterId ? -1 : graph->trackIndex(id); };
  for (std::size_t i = 0; i < trackCount; ++i) {
    const Track& track = project.tracks[i];
    TrackNode& node = graph->nodes_[i];
    node.output.destination = indexOf(track.output);
    if (node.output.destination == static_cast<int>(i)) node.output.destination = -1;
    for (const auto& send : track.sends) {
      Edge edge;
      edge.pre = send.pre;
      edge.gain = dbToGain(send.gainDb);
      edge.destination = indexOf(send.to);
      edge.enabled = edge.destination >= 0 && edge.destination != static_cast<int>(i);
      node.sends.push_back(edge);
    }
    if (node.instrument) {
      // makeSlot listed the outputs in the order of the slot's routes.
      for (std::size_t o = 0; o < node.instrument->outputs.size(); ++o) {
        ExtraOutput& extra = node.instrument->outputs[o];
        extra.edge.destination = indexOf(track.instrument->outputs[o].to);
        extra.edge.enabled =
            extra.span.count > 0 && extra.edge.destination >= 0 && extra.edge.destination != static_cast<int>(i);
      }
    }
  }
  // Tracks with an effect keyed by track i.
  std::vector<std::vector<std::size_t>> keyedBy(trackCount);
  const auto findSource = [&](SlotNode& node, const PluginSlot& slot) {
    if (node.sidechain.count > 0) node.sidechainSource = graph->trackIndex(slot.sidechain);
    return node.sidechainSource;
  };
  for (std::size_t i = 0; i < trackCount; ++i) {
    for (std::size_t s = 0; s < graph->nodes_[i].fx.size(); ++s) {
      SlotNode& slot = graph->nodes_[i].fx[s];
      const int source = findSource(slot, project.tracks[i].fx[s]);
      if (source == static_cast<int>(i))
        slot.sidechainSource = -1;
      else if (source >= 0)
        keyedBy[static_cast<std::size_t>(source)].push_back(i);
    }
  }
  for (std::size_t s = 0; s < detail.masterFx.size(); ++s) findSource(detail.masterFx[s], project.master.fx[s]);

  // Edges into another track: the output when it goes to a bus, the live sends, and the
  // extra outputs of the instrument.
  const auto forEachExtraOutput = [&](std::size_t i, const auto& fn) {
    if (!graph->nodes_[i].instrument) return;
    for (auto& extra : graph->nodes_[i].instrument->outputs)
      if (extra.edge.enabled) fn(extra);
  };
  const auto forEachTrackEdge = [&](std::size_t i, const auto& fn) {
    TrackNode& node = graph->nodes_[i];
    if (node.output.destination >= 0) fn(node.output);
    for (auto& edge : node.sends)
      if (edge.enabled) fn(edge);
    forEachExtraOutput(i, [&](ExtraOutput& extra) { fn(extra.edge); });
  };

  // Kahn's algorithm, picking the lowest track index first so the order is stable.
  std::vector<int> pending(trackCount, 0);
  for (std::size_t i = 0; i < trackCount; ++i) {
    forEachTrackEdge(i, [&](Edge& edge) { ++pending[static_cast<std::size_t>(edge.destination)]; });
    for (const std::size_t keyed : keyedBy[i]) ++pending[keyed];
  }
  std::vector<bool> placed(trackCount, false);
  std::vector<int> rank(trackCount, 0);
  while (graph->order_.size() < trackCount) {
    int next = -1;
    for (std::size_t i = 0; i < trackCount && next < 0; ++i)
      if (!placed[i] && pending[i] == 0) next = static_cast<int>(i);
    if (next < 0) {
      // A routing cycle (validation forbids it): break it at the first track left.
      for (std::size_t i = 0; i < trackCount && next < 0; ++i)
        if (!placed[i]) next = static_cast<int>(i);
      graph->warnings_.push_back("routing cycle broken at track " + graph->nodes_[static_cast<std::size_t>(next)].id);
    }
    const auto index = static_cast<std::size_t>(next);
    placed[index] = true;
    rank[index] = static_cast<int>(graph->order_.size());
    graph->order_.push_back(next);
    forEachTrackEdge(index, [&](Edge& edge) { --pending[static_cast<std::size_t>(edge.destination)]; });
    for (const std::size_t keyed : keyedBy[index]) --pending[keyed];
  }
  // An edge that points backwards in the order can only come from a broken cycle.
  for (std::size_t i = 0; i < trackCount; ++i) {
    TrackNode& node = graph->nodes_[i];
    if (node.output.destination >= 0 && rank[static_cast<std::size_t>(node.output.destination)] < rank[i])
      node.output.destination = -1;
    for (auto& edge : node.sends)
      if (edge.enabled && rank[static_cast<std::size_t>(edge.destination)] < rank[i]) edge.enabled = false;
    forEachExtraOutput(i, [&](ExtraOutput& extra) {
      if (rank[static_cast<std::size_t>(extra.edge.destination)] < rank[i]) extra.edge.enabled = false;
    });
    for (auto& slot : node.fx)
      if (slot.sidechainSource >= 0 && rank[static_cast<std::size_t>(slot.sidechainSource)] > rank[i]) slot.sidechainSource = -1;
  }

  // --- solo ----------------------------------------------------------------------
  bool anySolo = false;
  for (const auto& track : project.tracks) anySolo = anySolo || track.solo;
  if (anySolo) {
    std::vector<bool> soloed(trackCount, false), downstream(trackCount, false), upstream(trackCount, false);
    for (std::size_t i = 0; i < trackCount; ++i) soloed[i] = project.tracks[i].solo;
    // In processing order every source comes before its destinations.
    for (const int index : graph->order_) {
      const auto i = static_cast<std::size_t>(index);
      if (!soloed[i] && !downstream[i]) continue;
      forEachTrackEdge(i, [&](Edge& edge) { downstream[static_cast<std::size_t>(edge.destination)] = true; });
    }
    for (auto it = graph->order_.rbegin(); it != graph->order_.rend(); ++it) {
      const auto i = static_cast<std::size_t>(*it);
      const int destination = graph->nodes_[i].output.destination;
      if (destination < 0) continue;
      const auto d = static_cast<std::size_t>(destination);
      upstream[i] = soloed[d] || upstream[d];
    }
    for (std::size_t i = 0; i < trackCount; ++i) {
      TrackNode& node = graph->nodes_[i];
      const bool audible = soloed[i] || downstream[i] || upstream[i];
      node.output.open = audible;
      for (auto& edge : node.sends) {
        if (!edge.enabled) continue;
        const auto d = static_cast<std::size_t>(edge.destination);
        edge.open = audible || soloed[d] || upstream[d];
      }
    }
  }

  // --- latency compensation -----------------------------------------------------------
  // The latency of a chain; `input` grows until no sidechain signal arrives after the
  // signal it keys, when the chain starts `before` samples late already.
  const auto chainLatency = [&](const std::vector<SlotNode>& chain, int before, int& input) {
    int latency = before;
    for (const auto& slot : chain) {
      if (slot.sidechainSource >= 0)
        input = std::max(input, graph->nodes_[static_cast<std::size_t>(slot.sidechainSource)].outputLatency - latency);
      latency += slot.latency;
    }
    return latency;
  };
  int masterInput = 0;
  for (const int index : graph->order_) {
    const auto i = static_cast<std::size_t>(index);
    TrackNode& node = graph->nodes_[i];
    const int own = node.instrument ? node.instrument->latency : 0;
    const int chain = chainLatency(node.fx, own, node.inputLatency);
    node.outputLatency = node.inputLatency + chain;
    if (node.output.destination < 0) masterInput = std::max(masterInput, node.outputLatency);
    const auto arrivesAt = [&](const Edge& edge, int latency) {
      TrackNode& destination = graph->nodes_[static_cast<std::size_t>(edge.destination)];
      destination.inputLatency = std::max(destination.inputLatency, latency);
    };
    if (node.output.destination >= 0) arrivesAt(node.output, node.outputLatency);
    for (const auto& edge : node.sends)
      if (edge.enabled) arrivesAt(edge, node.outputLatency);
    forEachExtraOutput(i, [&](ExtraOutput& extra) { arrivesAt(extra.edge, own); });
  }
  const int masterChain = chainLatency(detail.masterFx, 0, masterInput);
  graph->totalLatency_ = masterInput + masterChain;

  const auto edgeState = [&](const std::string& key, int delay) {
    std::shared_ptr<EdgeState> state;
    if (compatible) {
      const auto it = previous->detail_->edgeStates.find(key);
      if (it != previous->detail_->edgeStates.end() && it->second->delay.delay() == delay) state = it->second;
    }
    if (state == nullptr) {
      state = std::make_shared<EdgeState>();
      state->delay.resize(delay);
    }
    detail.edgeStates[key] = state;
    return state;
  };
  const auto keyStates = [&](std::vector<SlotNode>& chain, int latency) {
    for (auto& slot : chain) {
      if (slot.sidechainSource >= 0) {
        const int source = graph->nodes_[static_cast<std::size_t>(slot.sidechainSource)].outputLatency;
        slot.sidechainState = edgeState(slot.id + "<", std::max(0, latency - source));
      }
      latency += slot.latency;
    }
  };
  for (std::size_t i = 0; i < trackCount; ++i) {
    TrackNode& node = graph->nodes_[i];
    const auto arrival = [&](int destination) {
      return destination < 0 ? masterInput : graph->nodes_[static_cast<std::size_t>(destination)].inputLatency;
    };
    node.output.state =
        edgeState(node.id + ">out", std::max(0, arrival(node.output.destination) - node.outputLatency));
    for (std::size_t s = 0; s < node.sends.size(); ++s) {
      Edge& edge = node.sends[s];
      if (!edge.enabled) continue;
      edge.state = edgeState(node.id + ">" + project.tracks[i].sends[s].id,
                             std::max(0, arrival(edge.destination) - node.outputLatency));
    }
    if (node.inputLatency > 0) node.ownDelay = edgeState(node.id + ">own", node.inputLatency);
    const int own = node.instrument ? node.instrument->latency : 0;
    forEachExtraOutput(i, [&](ExtraOutput& extra) {
      extra.edge.state = edgeState(node.instrument->id + ">" + std::to_string(extra.number),
                                   std::max(0, arrival(extra.edge.destination) - own));
    });
    keyStates(node.fx, node.inputLatency + own);
  }
  keyStates(detail.masterFx, masterInput);

  // --- scratch --------------------------------------------------------------------
  Scratch& scratch = detail.scratch;
  scratch.master.setSize(2, maxBlock);
  scratch.edge.setSize(2, maxBlock);
  scratch.source.setSize(2, maxBlock);
  scratch.wide.setSize(maxChannels, maxBlock);
  scratch.silence.setSize(1, maxBlock);
  scratch.master.clear();
  scratch.edge.clear();
  scratch.source.clear();
  scratch.wide.clear();
  scratch.silence.clear();
  const auto fileFrames =
      static_cast<std::size_t>(std::ceil(maxBlock * maxRatio)) + static_cast<std::size_t>(2 * maxHalfWidth + 8);
  scratch.fileLeft.assign(fileFrames, 0.0f);
  scratch.fileRight.assign(fileFrames, 0.0f);
  scratch.emptyMidi.ensureSize(256);
  return graph;
}

// ---------------------------------------------------------------------------------
// process
// ---------------------------------------------------------------------------------

bool PlaybackGraph::Detail::runSlot(const GraphConfig& config, const SlotNode& slot, float* left, float* right, int n,
                                    juce::MidiBuffer& midi, const float* keyLeft, const float* keyRight) {
  juce::AudioProcessor& processor = *slot.processor;
  // The callback lock is how JUCE keeps a processor's state changes away from its
  // processBlock. Realtime never waits for it: a busy processor is skipped this block.
  const juce::CriticalSection& lock = processor.getCallbackLock();
  if (config.offline)
    lock.enter();
  else if (!lock.tryEnter())
    return false;
  struct Unlock {
    const juce::CriticalSection& section;
    ~Unlock() { section.exit(); }
  } unlock{lock};

  if (processor.isSuspended() || slot.channels <= 0 || !slot.laidOutAsCompiled()) return false;
  if (slot.channels == 2) {
    float* channels[2] = {left, right};
    juce::AudioBuffer<float> view(channels, 2, n);
    processor.processBlock(view, midi);
  } else if (slot.channels == 1) {
    for (int i = 0; i < n; ++i) left[i] = 0.5f * (left[i] + right[i]);
    float* channels[1] = {left};
    juce::AudioBuffer<float> view(channels, 1, n);
    processor.processBlock(view, midi);
    std::memcpy(right, left, bytesFor(n));
  } else {
    const int channels = std::min(slot.channels, scratch.wide.getNumChannels());
    juce::AudioBuffer<float> view(scratch.wide.getArrayOfWritePointers(), channels, n);
    view.clear();
    view.copyFrom(0, 0, left, n);
    view.copyFrom(1, 0, right, n);
    if (keyLeft != nullptr && slot.sidechain.count > 0) {
      view.copyFrom(slot.sidechain.first, 0, keyLeft, n);
      if (slot.sidechain.count > 1) {
        view.copyFrom(slot.sidechain.first + 1, 0, keyRight, n);
      } else {
        view.addFrom(slot.sidechain.first, 0, keyRight, n);
        view.applyGain(slot.sidechain.first, 0, n, 0.5f);
      }
    }
    processor.processBlock(view, midi);
    std::memcpy(left, view.getReadPointer(0), bytesFor(n));
    std::memcpy(right, view.getReadPointer(1), bytesFor(n));
  }
  return true;
}

void PlaybackGraph::Detail::renderClip(const GraphConfig& config, const AudioClipNode& clip, std::int64_t position,
                                       float* left, float* right, int n) {
  const std::int64_t from = std::max(position, clip.start);
  const std::int64_t to = std::min(position + n, clip.end);
  // A clip that starts soon: get its first chunks read before the playhead arrives.
  if (!config.offline && position < clip.start &&
      clip.start - position < static_cast<std::int64_t>(2 * config.sampleRate))
    clip.source->hint(static_cast<std::int64_t>(clip.fileStart));
  if (from >= to) return;

  const int count = static_cast<int>(to - from);
  const int outOffset = static_cast<int>(from - position);
  const double firstPosition = clip.fileStart + static_cast<double>(from - clip.start) * clip.ratio;
  float* fileL = scratch.fileLeft.data();
  float* fileR = scratch.fileRight.data();

  const auto gainAt = [&](std::int64_t sample) {
    float gain = clip.gain;
    if (clip.fadeIn > 0 && sample - clip.start < clip.fadeIn)
      gain *= static_cast<float>(sample - clip.start) / static_cast<float>(clip.fadeIn);
    if (clip.fadeOut > 0 && clip.end - sample <= clip.fadeOut)
      gain *= static_cast<float>(clip.end - sample) / static_cast<float>(clip.fadeOut);
    return gain;
  };
  const bool faded =
      (clip.fadeIn > 0 && from - clip.start < clip.fadeIn) || (clip.fadeOut > 0 && clip.end - to < clip.fadeOut);

  if (clip.sinc == nullptr) {
    const auto first = static_cast<std::int64_t>(firstPosition);
    if (config.offline)
      clip.source->load(first, count);
    else
      clip.source->hint(first);
    clip.source->read(first, count, fileL, fileR);
    for (int i = 0; i < count; ++i) {
      const float gain = faded ? gainAt(from + i) : clip.gain;
      left[outOffset + i] += fileL[i] * gain;
      right[outOffset + i] += fileR[i] * gain;
    }
    return;
  }

  const SincTable& sinc = *clip.sinc;
  const int half = sinc.halfWidth;
  const int taps = 2 * half;
  const auto firstFrame = static_cast<std::int64_t>(std::floor(firstPosition)) - half + 1;
  const double lastPosition = firstPosition + static_cast<double>(count - 1) * clip.ratio;
  const auto lastFrame = static_cast<std::int64_t>(std::floor(lastPosition)) + half;
  const int frames = static_cast<int>(
      std::min<std::int64_t>(lastFrame - firstFrame + 1, static_cast<std::int64_t>(scratch.fileLeft.size())));
  if (config.offline)
    clip.source->load(firstFrame, frames);
  else
    clip.source->hint(firstFrame);
  clip.source->read(firstFrame, frames, fileL, fileR);

  for (int i = 0; i < count; ++i) {
    const double filePosition = firstPosition + static_cast<double>(i) * clip.ratio;
    const double whole = std::floor(filePosition);
    const double phase = (filePosition - whole) * SincTable::kPhases;
    const int row = std::min(static_cast<int>(phase), SincTable::kPhases - 1);
    const auto blend = static_cast<float>(phase - row);
    const float* a = sinc.rows.data() + static_cast<std::size_t>(row * taps);
    const float* b = a + taps;
    const int base = static_cast<int>(static_cast<std::int64_t>(whole) - half + 1 - firstFrame);
    if (base < 0 || base + taps > frames) continue;
    float sumL = 0;
    float sumR = 0;
    for (int tap = 0; tap < taps; ++tap) {
      const float coefficient = a[tap] + (b[tap] - a[tap]) * blend;
      sumL += fileL[base + tap] * coefficient;
      sumR += fileR[base + tap] * coefficient;
    }
    const float gain = faded ? gainAt(from + i) : clip.gain;
    left[outOffset + i] += sumL * gain;
    right[outOffset + i] += sumR * gain;
  }
}

void PlaybackGraph::prime(std::int64_t position) const {
  const auto window = static_cast<std::int64_t>(config_.sampleRate * 2.0);
  for (const auto& node : nodes_) {
    for (const auto& clip : node.sequence->audioClips) {
      if (clip.end <= position || clip.start >= position + window) continue;
      const std::int64_t from = std::max(position, clip.start);
      const double first = clip.fileStart + static_cast<double>(from - clip.start) * clip.ratio;
      const auto margin = static_cast<std::int64_t>(clip.sinc != nullptr ? clip.sinc->halfWidth : 0);
      clip.source->load(static_cast<std::int64_t>(first) - margin,
                        static_cast<std::int64_t>(static_cast<double>(window) * clip.ratio) + 2 * margin + 2);
    }
  }
}

json PlaybackGraph::meterLevels() const {
  json tracks = json::object();
  for (const auto& node : nodes_) tracks[node.id] = node.runtime->meter.read();
  return json{{"master", detail_->master->meter.read()}, {"tracks", tracks}};
}

void PlaybackGraph::process(const ProcessArgs& args) const {
  Detail& detail = *detail_;
  Scratch& scratch = detail.scratch;
  const int n = args.numSamples;
  if (n <= 0) return;
  jassert(n <= config_.maxBlockSize);
  const std::int64_t position = args.position;
  const double beatStart = timebase_.sampleToBeat(position);
  const double beatEnd = args.playing ? timebase_.sampleToBeat(position + n) : beatStart;
  {
    // The transport as third-party plugins see it through their play head (tempo
    // sync; a VST2 plugin's time info) for the processBlock calls below.
    const auto& signature = timebase_.signatureAt(beatStart);
    juce::AudioPlayHead::PositionInfo info;
    info.setTimeInSamples(position);
    info.setTimeInSeconds(static_cast<double>(position) / config_.sampleRate);
    info.setPpqPosition(beatStart);
    info.setPpqPositionOfLastBarStart(timebase_.barLineAtOrBefore(beatStart));
    info.setBpm(timebase_.bpmAtBeat(beatStart));
    info.setTimeSignature(juce::AudioPlayHead::TimeSignature{static_cast<int>(std::lround(signature.barLength / signature.beatUnit)),
                                                             static_cast<int>(std::lround(4.0 / signature.beatUnit))});
    info.setIsPlaying(args.playing);
    info.setIsLooping(args.playing && loop_.enabled);
    if (loop_.enabled) info.setLoopPoints(juce::AudioPlayHead::LoopPoints{loop_.start, loop_.end});
    PluginPlayHead::setPosition(info);
  }

  float* masterL = scratch.master.getWritePointer(0);
  float* masterR = scratch.master.getWritePointer(1);
  std::memset(masterL, 0, bytesFor(n));
  std::memset(masterR, 0, bytesFor(n));
  for (const auto& node : nodes_) node.runtime->input.clear(0, n);
  float* edgeL = scratch.edge.getWritePointer(0);
  float* edgeR = scratch.edge.getWritePointer(1);

  // Sends `source` along `edge` with its gains ramped to the targets.
  const auto sendEdge = [&](const Edge& edge, const float* srcL, const float* srcR, float targetL, float targetR,
                            Meter* meter, int tapIndex) {
    EdgeState& state = *edge.state;
    if (!state.primed) {
      state.gainL = targetL;
      state.gainR = targetR;
      state.primed = true;
    }
    const bool silent = state.gainL == 0 && state.gainR == 0 && targetL == 0 && targetR == 0;
    if (silent && state.delay.delay() == 0 && meter == nullptr) return;
    copyWithRamp(edgeL, srcL, n, state.gainL, targetL);
    copyWithRamp(edgeR, srcR, n, state.gainR, targetR);
    state.gainL = targetL;
    state.gainR = targetR;
    if (meter != nullptr) meter->measure(edgeL, edgeR, n, config_.sampleRate);
    if (tapIndex >= 0 && args.tap != nullptr) args.tap->trackOutput(tapIndex, edgeL, edgeR, n);
    state.delay.process(edgeL, edgeR, n);
    float* destL = masterL;
    float* destR = masterR;
    if (edge.destination >= 0) {
      TrackRuntime& destination = *nodes_[static_cast<std::size_t>(edge.destination)].runtime;
      destL = destination.input.getWritePointer(0);
      destR = destination.input.getWritePointer(1);
    }
    addTo(destL, edgeL, n);
    addTo(destR, edgeR, n);
  };

  // Runs an effect over left/right. The source of its sidechain has been processed
  // already (order_), and its buffer keeps the post-FX signal until the block ends.
  const auto runEffect = [&](const SlotNode& slot, float* left, float* right, juce::MidiBuffer& midi) {
    const bool keyed = slot.sidechainState != nullptr;
    if (keyed) {
      const auto& source = nodes_[static_cast<std::size_t>(slot.sidechainSource)].runtime->buffer;
      std::memcpy(edgeL, source.getReadPointer(0), bytesFor(n));
      std::memcpy(edgeR, source.getReadPointer(1), bytesFor(n));
      slot.sidechainState->delay.process(edgeL, edgeR, n);
    }
    if (slot.active()) detail.runSlot(config_, slot, left, right, n, midi, keyed ? edgeL : nullptr, keyed ? edgeR : nullptr);
  };

  for (const int index : order_) {
    const TrackNode& node = nodes_[static_cast<std::size_t>(index)];
    TrackRuntime& runtime = *node.runtime;
    const TrackSequence& sequence = *node.sequence;
    juce::MidiBuffer& midi = runtime.midi;
    midi.clear();
    const int channel = node.channel;
    const auto addMidi = [&](int status, int d1, int d2, int offset) {
      const std::uint8_t bytes[3] = {static_cast<std::uint8_t>(status), static_cast<std::uint8_t>(d1),
                                     static_cast<std::uint8_t>(d2)};
      midi.addEvent(bytes, 3, offset);
    };

    // --- MIDI: what the instrument missed, housekeeping, the sequence, live input --------
    const bool hasInstrument = node.instrument && node.instrument->active();
    if (node.instrument && node.instrument->processor != nullptr && node.instrument->bypass) {
      runtime.instrumentSkipped = true;
    } else if (hasInstrument && runtime.instrumentSkipped) {
      // Back from bypass: the note-offs (and pedal releases) sent meanwhile were lost.
      for (int each = 0; each < 16; ++each) {
        addMidi(0xB0 | each, 64, 0, 0);
        addMidi(0xB0 | each, 123, 0, 0);
      }
      runtime.sustainSent = false;
      runtime.instrumentSkipped = false;
    }
    if (!runtime.carry.isEmpty()) {
      for (const auto metadata : runtime.carry) midi.addEvent(metadata.data, metadata.numBytes, 0);
      runtime.carry.clear();
    }
    if (args.panic) {
      for (int each = 0; each < 16; ++each) {
        addMidi(0xB0 | each, 64, 0, 0);
        addMidi(0xB0 | each, 123, 0, 0);
        addMidi(0xB0 | each, 120, 0, 0);
        addMidi(0xE0 | each, 0, 64, 0);
      }
      runtime.sequenceNotes.fill(0);
      runtime.sustainSent = false;
      runtime.bendSent = false;
    }
    if (args.releaseNotes || args.jumped) {
      for (int pitch = 0; pitch < 128; ++pitch) {
        if (runtime.sequenceNotes[static_cast<std::size_t>(pitch)] == 0) continue;
        addMidi(0x80 | channel, pitch, 0, 0);
        runtime.sequenceNotes[static_cast<std::size_t>(pitch)] = 0;
      }
      // A pedal or bend the sequence left behind would colour whatever plays next.
      if (runtime.sustainSent) addMidi(0xB0 | channel, 64, 0, 0);
      if (runtime.bendSent) addMidi(0xE0 | channel, 0, 64, 0);
      runtime.sustainSent = false;
      runtime.bendSent = false;
    } else if (args.graphChanged && args.playing) {
      // The edit may have removed or moved a note that is sounding: end every note
      // the new sequence does not hold across this position.
      for (int pitch = 0; pitch < 128; ++pitch) {
        if (runtime.sequenceNotes[static_cast<std::size_t>(pitch)] == 0) continue;
        bool held = false;
        for (const auto& span : sequence.spans) {
          if (span.on >= position) break;
          if (span.pitch == pitch && span.off >= position) {
            held = true;
            break;
          }
        }
        if (held) continue;
        addMidi(0x80 | channel, pitch, 0, 0);
        runtime.sequenceNotes[static_cast<std::size_t>(pitch)] = 0;
      }
    }

    if (args.playing) {
      if (args.jumped && !sequence.controllers.empty()) {
        // Chase: bring controllers and pitch bend to the state they have at `position`.
        // Notes that started earlier are deliberately not retriggered.
        std::array<std::int16_t, 128> controller;
        controller.fill(-1);
        int bendLsb = -1;
        int bendMsb = 0;
        for (const auto& event : sequence.controllers) {
          if (event.sample >= position) break;
          if (event.status == 0xB0) {
            controller[event.data1] = event.data2;
          } else {
            bendLsb = event.data1;
            bendMsb = event.data2;
          }
        }
        for (int number = 0; number < 128; ++number) {
          const int value = controller[static_cast<std::size_t>(number)];
          if (value < 0) continue;
          addMidi(0xB0 | channel, number, value, 0);
          if (number == 64) runtime.sustainSent = true;
        }
        if (bendLsb >= 0) {
          addMidi(0xE0 | channel, bendLsb, bendMsb, 0);
          runtime.bendSent = true;
        }
      }

      const std::int64_t blockEnd = position + n;
      auto event = std::lower_bound(sequence.events.begin(), sequence.events.end(), position,
                                    [](const SequenceEvent& e, std::int64_t sample) { return e.sample < sample; });
      for (; event != sequence.events.end() && event->sample < blockEnd; ++event) {
        const int offset = static_cast<int>(event->sample - position);
        if (event->order == orderNoteOn) {
          if (midi.data.size() > kMidiSoftLimitBytes) continue;
          auto& count = runtime.sequenceNotes[event->data1];
          if (count < 255) ++count;
        } else if (event->order == orderNoteOff) {
          // The matching note-on was before the start position, or already released.
          auto& count = runtime.sequenceNotes[event->data1];
          if (count == 0) continue;
          --count;
        } else if (event->status == 0xB0) {
          if (event->data1 == 64) runtime.sustainSent = true;
        } else {
          runtime.bendSent = true;
        }
        addMidi(event->status | channel, event->data1, event->data2, offset);
      }
    }

    for (int i = 0; i < args.numLive; ++i) {
      const LiveMidiEvent& live = args.live[i];
      if (live.track == 0 ? !node.armed : live.track != node.key) continue;
      if (midi.data.size() > kMidiSoftLimitBytes) break;
      std::array<std::uint8_t, 3> data = live.data;
      if (node.rechannelLive && data[0] >= 0x80 && data[0] < 0xF0)
        data[0] = static_cast<std::uint8_t>((data[0] & 0xF0) | channel);
      midi.addEvent(data.data(), live.size, std::clamp(live.offset, 0, n - 1));
    }

    // --- sources: instrument and audio clips, delayed to meet late bus input ---------------
    float* trackL = runtime.buffer.getWritePointer(0);
    float* trackR = runtime.buffer.getWritePointer(1);
    std::memcpy(trackL, runtime.input.getReadPointer(0), bytesFor(n));
    std::memcpy(trackR, runtime.input.getReadPointer(1), bytesFor(n));

    const bool hasClips = !sequence.audioClips.empty();
    const bool hasExtraOutputs = node.instrument && !node.instrument->outputs.empty();
    if (hasInstrument || hasClips || hasExtraOutputs || node.ownDelay != nullptr) {
      float* sourceL = scratch.source.getWritePointer(0);
      float* sourceR = scratch.source.getWritePointer(1);
      std::memset(sourceL, 0, bytesFor(n));
      std::memset(sourceR, 0, bytesFor(n));
      const bool played = hasInstrument && detail.runSlot(config_, *node.instrument, sourceL, sourceR, n, midi);
      if (hasInstrument && !played) {
        std::memset(sourceL, 0, bytesFor(n));
        std::memset(sourceR, 0, bytesFor(n));
        runtime.carryReleases();
      }
      if (hasExtraOutputs) {
        for (const auto& extra : node.instrument->outputs) {
          if (!extra.edge.enabled) continue;
          const float* silence = scratch.silence.getReadPointer(0);
          const float* extraL = played ? scratch.wide.getReadPointer(extra.span.first) : silence;
          const float* extraR = played ? scratch.wide.getReadPointer(extra.span.first + (extra.span.count > 1 ? 1 : 0)) : silence;
          sendEdge(extra.edge, extraL, extraR, 1.0f, 1.0f, nullptr, -1);
        }
      }
      if (args.playing)
        for (const auto& clip : sequence.audioClips) detail.renderClip(config_, clip, position, sourceL, sourceR, n);
      if (node.ownDelay != nullptr) node.ownDelay->delay.process(sourceL, sourceR, n);
      addTo(trackL, sourceL, n);
      addTo(trackR, sourceR, n);
    }

    for (const auto& slot : node.fx) runEffect(slot, trackL, trackR, midi);

    // --- automation, fader, pan, sends, output ---------------------------------------------
    double volumeDb = node.volumeDb;
    double volumeDbStart = node.volumeDb;
    double pan = node.pan;
    double panStart = node.pan;
    bool mute = node.mute;
    for (const auto& lane : node.lanes) {
      switch (lane.kind) {
        case LaneKind::Volume:
          volumeDbStart = evaluate(lane.points, beatStart);
          volumeDb = evaluate(lane.points, beatEnd);
          break;
        case LaneKind::Pan:
          panStart = evaluate(lane.points, beatStart);
          pan = evaluate(lane.points, beatEnd);
          break;
        case LaneKind::Mute:
          mute = evaluate(lane.points, beatStart) >= 0.5;
          break;
        case LaneKind::Parameter: {
          if (!args.playing) break;
          const auto value = static_cast<float>(std::clamp(evaluate(lane.points, beatStart), 0.0, 1.0));
          if (value != lane.lastApplied) {
            lane.parameter->setValue(value);
            lane.lastApplied = value;
          }
          break;
        }
      }
    }

    const auto stereoGains = [&](double db, double panPosition, float& gainL, float& gainR) {
      const float fader = mute ? 0.0f : dbToGain(db);
      const double angle = (std::clamp(panPosition, -1.0, 1.0) + 1.0) * kPi / 4.0;
      gainL = fader * static_cast<float>(std::sqrt(2.0) * std::cos(angle));
      gainR = fader * static_cast<float>(std::sqrt(2.0) * std::sin(angle));
    };
    float postL = 0;
    float postR = 0;
    stereoGains(volumeDb, pan, postL, postR);
    const float gate = node.output.open ? 1.0f : 0.0f;
    if (!node.output.state->primed) {
      // First block of this track: start the ramp where the automation is now.
      float startL = 0;
      float startR = 0;
      stereoGains(volumeDbStart, panStart, startL, startR);
      node.output.state->gainL = startL * gate;
      node.output.state->gainR = startR * gate;
      node.output.state->primed = true;
    }

    for (const auto& edge : node.sends) {
      if (!edge.enabled) continue;
      const float level = edge.open ? edge.gain : 0.0f;
      if (edge.pre) {
        const float preGain = mute ? 0.0f : level;
        sendEdge(edge, trackL, trackR, preGain, preGain, nullptr, -1);
      } else {
        sendEdge(edge, trackL, trackR, postL * level, postR * level, nullptr, -1);
      }
    }
    sendEdge(node.output, trackL, trackR, postL * gate, postR * gate, &runtime.meter, index);
  }

  // --- master ----------------------------------------------------------------------
  for (const auto& slot : detail.masterFx) {
    scratch.emptyMidi.clear();
    runEffect(slot, masterL, masterR, scratch.emptyMidi);
  }
  MasterRuntime& master = *detail.master;
  const float masterGain = dbToGain(detail.masterVolumeDb);
  if (!master.primed) {
    master.gain = masterGain;
    master.primed = true;
  }
  copyWithRamp(args.left, masterL, n, master.gain, masterGain);
  copyWithRamp(args.right, masterR, n, master.gain, masterGain);
  master.gain = masterGain;
  master.meter.measure(args.left, args.right, n, config_.sampleRate);
}

}  // namespace maxdaw
