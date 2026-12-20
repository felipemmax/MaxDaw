#pragma once

#include <cstdint>
#include <filesystem>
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
struct OfflineRenderInput {
  std::shared_ptr<const PlaybackGraph> graph;
  std::int64_t start = 0;  // timeline samples
  std::int64_t end = 0;
  // What is rendered after `end` with the sequence stopped (notes released at `end`):
  // a fixed length, or nullopt = until the output has stayed below -90 dBFS for
  // 0.25 s, at most `maxTailSec`.
  std::optional<double> tailSec;
  double maxTailSec = 30.0;
  // Tracks (indices of the graph) whose post-fader output is returned as a stem.
  std::set<int> stemTracks;
  // Silence processed before the range starts, with the transport stopped: time for
  // instruments to settle after being switched to non-realtime mode.
  double settleSec = 0;
};

struct OfflineRenderOutput {
  double sampleRate = 48000;
  juce::AudioBuffer<float> mix;  // stereo: range + tail
  std::map<int, juce::AudioBuffer<float>> stems;        // same length as `mix`, latency removed
  std::vector<analysis::LevelAccumulator> trackLevels;  // per track of the graph, post-fader
  double tailSec = 0;
};

OfflineRenderOutput renderOffline(const OfflineRenderInput& input);

// Writes `audio` as WAV (16/24-bit PCM, 32-bit float) or FLAC (16/24-bit). The file
// is replaced when it exists. Nothing variable (dates, host names) goes into it, so
// equal audio gives byte-identical files. Throws CommandError E_INVALID / E_IO.
void writeAudioFile(const juce::AudioBuffer<float>& audio, double sampleRate, const std::filesystem::path& file,
                    const std::string& format, int bitDepth);

// Reads a whole audio file (first two channels). Throws CommandError E_NOT_FOUND /
// E_INVALID; files longer than `maxSeconds` are refused.
juce::AudioBuffer<float> readAudioFile(const std::filesystem::path& file, double& sampleRate,
                                       double maxSeconds = 3600.0);

}  // namespace maxdaw
