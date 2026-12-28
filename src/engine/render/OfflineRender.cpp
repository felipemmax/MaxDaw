#include "engine/render/OfflineRender.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <thread>

#include <juce_audio_formats/juce_audio_formats.h>

#include "core/commands/CommandError.h"
#include "core/util/Files.h"
#include "core/util/Text.h"

namespace maxdaw {

namespace {

// The automatic tail ends where the silence analysis starts (analysis::kQuietDb), so
// a render's silence.trailingSec is about the 0.05 s kept, not seconds of near-silence.
constexpr double kTailSilenceDb = analysis::kQuietDb;
constexpr double kTailSilenceSeconds = 0.25;
constexpr double kTailKeepSeconds = 0.05;  // of the silence that ended the tail, faded out
constexpr int kWriteFrames = 1 << 16;      // written at a time, so that a long file can report and stop

struct StemCapture {
  std::vector<float> left, right;
};

// Collects the per-track outputs of each block.
class Tap final : public TrackTap {
 public:
  Tap(int trackCount, const std::set<int>& stemTracks, const std::set<int>& envelopeTracks, double sampleRate)
      : levels(static_cast<std::size_t>(trackCount)) {
    for (const int index : stemTracks)
      if (index >= 0 && index < trackCount) stems[index];
    for (auto& level : levels) level.windowSamples = std::max(1, static_cast<int>(std::lround(sampleRate * 0.01)));
    for (const int index : envelopeTracks)
      if (index >= 0 && index < trackCount) levels[static_cast<std::size_t>(index)].keepEnvelope = true;
  }

  void trackOutput(int trackIndex, const float* left, const float* right, int numSamples) override {
    if (!capturing) return;
    levels[static_cast<std::size_t>(trackIndex)].add(left, right, numSamples);
    const auto stem = stems.find(trackIndex);
    if (stem == stems.end()) return;
    stem->second.left.insert(stem->second.left.end(), left, left + numSamples);
    stem->second.right.insert(stem->second.right.end(), right, right + numSamples);
  }

  bool capturing = false;
  std::vector<analysis::LevelAccumulator> levels;
  std::map<int, StemCapture> stems;
};

// Passes renderOffline's progress on, at most every 100 ms (and every new phase).
class ProgressReporter {
 public:
  explicit ProgressReporter(const RenderProgress& sink) : sink_(sink) {}

  void operator()(double fraction, const std::string& message, bool force = false) {
    if (!sink_) return;
    const auto now = std::chrono::steady_clock::now();
    if (!force && now - last_ < std::chrono::milliseconds(100)) return;
    last_ = now;
    sink_(std::clamp(fraction, 0.0, 1.0), message);
  }

 private:
  const RenderProgress& sink_;
  std::chrono::steady_clock::time_point last_;
};

std::string seconds(double value) { return text::formatNumber(std::round(value * 10.0) / 10.0); }

// "3:07"
std::string clock(double value) {
  const auto total = static_cast<long long>(value);
  const std::string rest = std::to_string(total % 60);
  return std::to_string(total / 60) + (rest.size() < 2 ? ":0" : ":") + rest;
}

juce::File toJuceFile(const std::filesystem::path& path) {
  return juce::File(juce::String::fromUTF8(files::toUtf8(std::filesystem::absolute(path)).c_str()));
}

}  // namespace

OfflineRenderOutput renderOffline(const OfflineRenderInput& input) {
  const PlaybackGraph& graph = *input.graph;
  const double sampleRate = graph.config().sampleRate;
  const int blockSize = graph.config().maxBlockSize;
  const int latency = graph.latencySamples();
  const std::int64_t rangeLength = std::max<std::int64_t>(0, input.end - input.start);

  Tap tap(graph.trackCount(), input.stemTracks, input.envelopeTracks, sampleRate);
  std::vector<float> blockLeft(static_cast<std::size_t>(blockSize));
  std::vector<float> blockRight(static_cast<std::size_t>(blockSize));
  std::vector<float> mixLeft, mixRight;
  mixLeft.reserve(static_cast<std::size_t>(rangeLength + latency) + static_cast<std::size_t>(sampleRate));
  mixRight.reserve(mixLeft.capacity());

  ProcessArgs args;
  args.left = blockLeft.data();
  args.right = blockRight.data();
  args.tap = &tap;

  const auto checkpoint = [&input] {
    if (input.checkpoint) input.checkpoint();
  };
  // The graph's output lags the timeline: its first `latency` samples are not heard.
  std::int64_t early = latency;
  const auto collect = [&](int numSamples) {
    mixLeft.insert(mixLeft.end(), blockLeft.begin(), blockLeft.begin() + numSamples);
    mixRight.insert(mixRight.end(), blockRight.begin(), blockRight.begin() + numSamples);
    const int skip = static_cast<int>(std::min<std::int64_t>(early, numSamples));
    early -= skip;
    if (input.heard && skip < numSamples) input.heard(blockLeft.data() + skip, blockRight.data() + skip, numSamples - skip);
  };

  // Shares of the progress bar: waiting dominates a render that has to wait.
  ProgressReporter progress(input.progress);
  const double settleShare = input.settleWaitSec > 0 ? 0.4 : 0.0;
  const double rangeShare = 0.9 - settleShare;

  // --- settle: the transport stopped at the start position, silence processed -----------
  double waited = 0;
  if (input.settleWaitSec > 0) {
    using Clock = std::chrono::steady_clock;
    const auto began = Clock::now();
    const std::string what = input.settleFor.empty() ? "instruments" : input.settleFor;
    progress(0.0, "waiting for " + what + " to load (" + seconds(input.settleWaitSec) + " s)", true);
    std::int64_t processed = 0;
    for (;;) {
      checkpoint();
      waited = std::chrono::duration<double>(Clock::now() - began).count();
      if (waited >= input.settleWaitSec) break;
      // At real-time pace: the plugin's loader threads, not this loop, are what is waited for.
      const double ahead = static_cast<double>(processed) / sampleRate - waited;
      if (ahead > 0.005) {
        std::this_thread::sleep_for(std::chrono::duration<double>(std::min(ahead, 0.05)));
        continue;
      }
      args.numSamples = blockSize;
      args.position = input.start;
      args.playing = false;
      graph.process(args);
      processed += blockSize;
      progress(settleShare * waited / input.settleWaitSec,
               "waiting for " + what + " to load: " + seconds(waited) + " of " + seconds(input.settleWaitSec) + " s");
    }
  }
  for (auto remaining = static_cast<std::int64_t>(input.prerollSec * sampleRate); remaining > 0;) {
    checkpoint();
    args.numSamples = static_cast<int>(std::min<std::int64_t>(blockSize, remaining));
    args.position = input.start;
    args.playing = false;
    graph.process(args);
    remaining -= args.numSamples;
  }
  tap.capturing = true;

  // --- the range -----------------------------------------------------------------------
  const double rangeSeconds = static_cast<double>(rangeLength) / sampleRate;
  progress(settleShare, "rendering 0:00 of " + clock(rangeSeconds), true);
  std::int64_t position = input.start;
  bool first = true;
  while (position < input.end) {
    checkpoint();
    args.numSamples = static_cast<int>(std::min<std::int64_t>(blockSize, input.end - position));
    args.position = position;
    args.playing = true;
    args.jumped = first;
    graph.process(args);
    first = false;
    collect(args.numSamples);
    position += args.numSamples;
    const double done = static_cast<double>(position - input.start) / sampleRate;
    progress(settleShare + rangeShare * done / std::max(rangeSeconds, 1e-9),
             "rendering " + clock(done) + " of " + clock(rangeSeconds));
  }
  progress(0.9, "rendering the tail", true);

  // --- the tail: sequence stopped, notes released, effects ring out ----------------------------
  const double silence = std::pow(10.0, kTailSilenceDb / 20.0);
  const auto silenceRun = static_cast<std::int64_t>(kTailSilenceSeconds * sampleRate);
  const std::int64_t tailLimit =
      static_cast<std::int64_t>(std::max(0.0, input.tailSec.value_or(input.maxTailSec)) * sampleRate);
  std::int64_t tail = 0;  // samples of tail in the output (latency excluded)
  std::int64_t quiet = 0;
  std::int64_t rendered = 0;  // samples processed after `end`
  bool reachedSilence = false;
  args.playing = false;
  args.jumped = false;
  args.releaseNotes = true;
  // `latency` more samples are needed to get the last of the output out of the graph.
  while (rendered < tailLimit + latency) {
    checkpoint();
    args.numSamples = static_cast<int>(std::min<std::int64_t>(blockSize, tailLimit + latency - rendered));
    args.position = input.end;
    graph.process(args);
    args.releaseNotes = false;
    progress(0.9 + 0.1 * static_cast<double>(rendered) / static_cast<double>(tailLimit + latency), "rendering the tail");
    collect(args.numSamples);
    rendered += args.numSamples;
    if (input.tailSec) continue;

    // Automatic tail: stop once the mix has been quiet for long enough.
    for (int i = 0; i < args.numSamples; ++i) {
      const bool loud = std::abs(blockLeft[static_cast<std::size_t>(i)]) > silence ||
                        std::abs(blockRight[static_cast<std::size_t>(i)]) > silence;
      quiet = loud ? 0 : quiet + 1;
    }
    if (rendered >= latency + silenceRun && quiet >= silenceRun) {
      reachedSilence = true;
      break;
    }
  }
  tail = std::max<std::int64_t>(0, rendered - latency);
  std::int64_t fade = 0;
  if (!input.tailSec) {
    // Keep a short stretch of the silence that ended the tail, not all of it, and fade
    // it out so the cut never clicks.
    const std::int64_t keep = static_cast<std::int64_t>(kTailKeepSeconds * sampleRate);
    tail = std::max<std::int64_t>(0, std::min(tail, tail - quiet + keep));
    fade = std::min(keep, tail);
  }
  for (auto& level : tap.levels) level.finish();

  progress(1.0, "rendered", true);

  OfflineRenderOutput output;
  output.sampleRate = sampleRate;
  output.waitedSec = waited;
  output.tailSec = static_cast<double>(tail) / sampleRate;
  output.tailTruncated = !input.tailSec && !reachedSilence && tailLimit > 0;
  output.rangeSamples = rangeLength;
  output.trackLevels = std::move(tap.levels);
  for (int i = 0; i < graph.trackCount(); ++i) output.trackLatencySamples.push_back(graph.trackLatency(i));
  const auto length = static_cast<int>(rangeLength + tail);
  const auto cut = [&](const std::vector<float>& left, const std::vector<float>& right, int skip) {
    juce::AudioBuffer<float> buffer(2, length);
    buffer.clear();
    const int available = std::max(0, std::min(length, static_cast<int>(left.size()) - skip));
    if (available > 0) {
      buffer.copyFrom(0, 0, left.data() + skip, available);
      buffer.copyFrom(1, 0, right.data() + skip, available);
    }
    if (fade > 0) buffer.applyGainRamp(length - static_cast<int>(fade), static_cast<int>(fade), 1.0f, 0.0f);
    return buffer;
  };
  output.mix = cut(mixLeft, mixRight, latency);
  // Each goes as soon as it is cut: of many tracks there is hardly room for two of each.
  for (auto stem = tap.stems.begin(); stem != tap.stems.end(); stem = tap.stems.erase(stem))
    output.stems[stem->first] = cut(stem->second.left, stem->second.right, graph.trackLatency(stem->first));
  return output;
}

void requireBitDepth(const std::string& format, int bitDepth) {
  if (format == "wav") {
    if (bitDepth != 16 && bitDepth != 24 && bitDepth != 32)
      throw CommandError(errc::invalid, "WAV bit depth must be 16, 24 or 32 (float)", "Use --bitDepth 24.");
  } else if (format == "flac") {
    if (bitDepth != 16 && bitDepth != 24)
      throw CommandError(errc::invalid, "FLAC bit depth must be 16 or 24", "Use --bitDepth 24, or --format wav for float.");
  } else {
    throw CommandError(errc::invalid, "Unknown audio format '" + format + "'", "Use wav or flac.");
  }
}

void writeAudioFile(const juce::AudioBuffer<float>& audio, double sampleRate, const std::filesystem::path& file,
                    const std::string& format, int bitDepth, const std::function<void(double)>& progress) {
  std::unique_ptr<juce::AudioFormat> audioFormat;
  auto options = juce::AudioFormatWriterOptions()
                     .withSampleRate(sampleRate)
                     .withNumChannels(audio.getNumChannels())
                     .withBitsPerSample(bitDepth);
  requireBitDepth(format, bitDepth);
  if (format == "wav") {
    audioFormat = std::make_unique<juce::WavAudioFormat>();
    options = options.withSampleFormat(bitDepth == 32 ? juce::AudioFormatWriterOptions::SampleFormat::floatingPoint
                                                      : juce::AudioFormatWriterOptions::SampleFormat::integral);
  } else {
    audioFormat = std::make_unique<juce::FlacAudioFormat>();
  }

  const std::filesystem::path absolute = std::filesystem::absolute(file);
  files::createDirectories(absolute.parent_path());
  const juce::File target = toJuceFile(absolute);
  target.deleteFile();
  std::unique_ptr<juce::OutputStream> stream = std::make_unique<juce::FileOutputStream>(target);
  if (!static_cast<juce::FileOutputStream*>(stream.get())->openedOk())
    throw CommandError(errc::io, "Could not open " + files::toUtf8(file) + " for writing",
                       "Check that the directory is writable and the file is not open elsewhere.");
  auto writer = audioFormat->createWriterFor(stream, options);
  if (writer == nullptr)
    throw CommandError(errc::io, "Could not write " + format + " at " + text::formatNumber(sampleRate) + " Hz, " +
                                     std::to_string(bitDepth) + " bit",
                       "Try --format wav --bitDepth 24 and a standard sample rate.");
  bool written = true;
  const int total = audio.getNumSamples();
  for (int done = 0; done < total && written; done += kWriteFrames) {
    if (progress) progress(static_cast<double>(done) / total);
    written = writer->writeFromAudioSampleBuffer(audio, done, std::min(kWriteFrames, total - done));
  }
  // The writer finishes the file (headers, FLAC frames) when it is destroyed; flush()
  // is not an indication, most formats do not implement it.
  writer.reset();
  // What the stream still held when it closed may not have fitted on the drive: only the
  // size tells. (FLAC compresses, so its size proves nothing.)
  const std::int64_t expected =
      format == "wav" ? static_cast<std::int64_t>(total) * audio.getNumChannels() * (bitDepth / 8) : 1;
  if (!written || target.getSize() < expected)
    throw CommandError(errc::io, "Writing " + files::toUtf8(file) + " failed", "Check the free disk space.");
}

juce::AudioBuffer<float> readAudioFile(const std::filesystem::path& file, double& sampleRate,
                                       const std::function<void()>& checkpoint, double maxSeconds) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(file, ec))
    throw CommandError(errc::notFound, "No such file: " + files::toUtf8(file), "Pass the path of an audio file.");
  juce::AudioFormatManager formats;
  formats.registerBasicFormats();
  std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(toJuceFile(file)));
  if (reader == nullptr || reader->sampleRate <= 0)
    throw CommandError(errc::invalid, files::toUtf8(file) + " is not a readable audio file",
                       "Supported: WAV, AIFF, FLAC, OGG, MP3.");
  if (static_cast<double>(reader->lengthInSamples) / reader->sampleRate > maxSeconds)
    throw CommandError(errc::invalid, files::toUtf8(file) + " is longer than " + text::formatNumber(maxSeconds / 60.0) +
                                          " minutes",
                       "Analyse a shorter file.");
  sampleRate = reader->sampleRate;
  const int channels = std::clamp(static_cast<int>(reader->numChannels), 1, 2);
  juce::AudioBuffer<float> buffer(channels, static_cast<int>(reader->lengthInSamples));
  buffer.clear();
  constexpr int kReadSamples = 1 << 18;
  for (int start = 0; start < buffer.getNumSamples(); start += kReadSamples) {
    if (checkpoint) checkpoint();
    reader->read(&buffer, start, std::min(kReadSamples, buffer.getNumSamples() - start), start, true, channels > 1);
  }
  return buffer;
}

}  // namespace maxdaw
