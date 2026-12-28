#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "engine/graph/PlaybackGraph.h"
#include "engine/render/Analysis.h"

namespace maxdaw {

// Runs a graph faster than realtime over a range of the timeline and returns the
// audio. The graph must have been compiled with GraphConfig::offline and its
// processors prepared for it (non-realtime, same rate and block size); nothing else
// may be processing them meanwhile.
//
// The same PlaybackGraph::process as realtime playback is used, in blocks of the
// graph's maxBlockSize, so a render is what playback would have produced — minus the
// graph's latency, which is removed: sample 0 of the result is `start`.

// Fraction 0..1 of the work, and what is being done ("rendering 12 of 90 s").
using RenderProgress = std::function<void(double fraction, const std::string& message)>;

struct OfflineRenderInput {
  std::shared_ptr<const PlaybackGraph> graph;
  std::int64_t start = 0;  // timeline samples
  std::int64_t end = 0;
  // What is rendered after `end` with the sequence stopped (notes released at `end`):
  // a fixed length, or nullopt = until the output has stayed below -60 dBFS
  // (analysis::kQuietDb, where the silence analysis starts) for 0.25 s, at most
  // `maxTailSec`; 0.05 s of that silence is kept, faded out.
  std::optional<double> tailSec;
  double maxTailSec = 30.0;
  // Tracks (indices of the graph) whose post-fader output is returned as a stem.
  std::set<int> stemTracks;
  // Tracks whose level envelope (peak per 10 ms window) is kept in trackLevels.
  std::set<int> envelopeTracks;
  // Settle: before the range, silence is processed with the transport stopped at
  // `start`, at real-time pace, until this much wall-clock time has passed. Freshly
  // loaded sample players finish streaming their samples meanwhile, while being
  // processed as during playback (Renderer.h, settle policy). `settleFor` names what
  // is waited for, in progress messages.
  double settleWaitSec = 0;
  std::string settleFor;
  // Then this much more silence (audio seconds, as fast as it goes): time for
  // instruments to settle after being switched to non-realtime mode.
  double prerollSec = 0;
  // Optional; called on the rendering thread at most every 100 ms or so.
  RenderProgress progress;
  // Optional; called for every block and while waiting. What it throws ends the render.
  std::function<void()> checkpoint;
  // Optional; gets the mix block by block as it is made, from sample 0 of the result on (range,
  // then tail). A little more silence than the result keeps, and not its fade, comes at the end.
  std::function<void(const float* left, const float* right, int numSamples)> heard;
};

struct OfflineRenderOutput {
  double sampleRate = 48000;
  juce::AudioBuffer<float> mix;  // stereo: range + tail
  std::map<int, juce::AudioBuffer<float>> stems;        // same length as `mix`, latency removed
  // Per track of the graph, post-fader, from the range start until the tail ends (and
  // the track's latency more); windows of 10 ms.
  std::vector<analysis::LevelAccumulator> trackLevels;
  std::vector<int> trackLatencySamples;  // per track: its output lags the timeline by this much
  std::int64_t rangeSamples = 0;
  double tailSec = 0;
  bool tailTruncated = false;  // the automatic tail hit maxTailSec before the mix went quiet
  double waitedSec = 0;        // wall-clock seconds spent settling
};

OfflineRenderOutput renderOffline(const OfflineRenderInput& input);

// Writes `audio` as WAV (16/24-bit PCM, 32-bit float) or FLAC (16/24-bit). The file
// is replaced when it exists. Nothing variable (dates, host names) goes into it, so
// equal audio gives byte-identical files. `progress` gets the fraction written (0..1) a few
// times per second of work; what it throws leaves half a file behind. Throws CommandError
// E_INVALID / E_IO.
void writeAudioFile(const juce::AudioBuffer<float>& audio, double sampleRate, const std::filesystem::path& file,
                    const std::string& format, int bitDepth, const std::function<void(double)>& progress = {});
// Throws E_INVALID when `format` ("wav", "flac") cannot hold `bitDepth`.
void requireBitDepth(const std::string& format, int bitDepth);

// Reads a whole audio file (first two channels). Throws CommandError E_NOT_FOUND /
// E_INVALID; files longer than `maxSeconds` are refused. `checkpoint` is called every few
// seconds of audio; what it throws ends the reading.
juce::AudioBuffer<float> readAudioFile(const std::filesystem::path& file, double& sampleRate,
                                       const std::function<void()>& checkpoint = {}, double maxSeconds = 3600.0);

}  // namespace maxdaw
