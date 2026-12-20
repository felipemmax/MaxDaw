#include "core/model/TempoMap.h"

#include <algorithm>
#include <cmath>

namespace maxdaw {

namespace {

// Tolerance for "is this beat on a bar line" decisions; far below any musical
// resolution and far above accumulated double error for realistic project lengths.
constexpr double kEpsilon = 1e-9;

struct SigSegment {
  double start = 0;
  TimeSig sig;
  int firstBar = 1;
};

// Time-signature segments with the number of the first bar of each.
std::vector<SigSegment> buildSegments(const Project& project) {
  std::vector<SigSegment> segments;
  if (project.timeSig.empty()) {
    segments.push_back({});
    return segments;
  }
  int bar = 1;
  for (std::size_t i = 0; i < project.timeSig.size(); ++i) {
    const auto& point = project.timeSig[i];
    SigSegment segment;
    segment.start = i == 0 ? 0.0 : point.beat;
    segment.sig = TimeSig{std::max(1, point.num), std::max(1, point.den)};
    segment.firstBar = bar;
    segments.push_back(segment);
    if (i + 1 < project.timeSig.size()) {
      const double span = project.timeSig[i + 1].beat - segment.start;
      bar += std::max(0, static_cast<int>(std::ceil(span / segment.sig.barLength() - kEpsilon)));
    }
  }
  return segments;
}

const SigSegment& segmentAtBeat(const std::vector<SigSegment>& segments, double beat) {
  const SigSegment* found = &segments.front();
  for (const auto& segment : segments)
    if (segment.start <= beat + kEpsilon) found = &segment;
  return *found;
}

double secondsPerBeat(double bpm) { return 60.0 / std::max(bpm, 1e-6); }

}  // namespace

double bpmAt(const Project& project, double beat) {
  double bpm = project.tempo.empty() ? 120.0 : project.tempo.front().bpm;
  for (const auto& point : project.tempo)
    if (point.beat <= beat + kEpsilon) bpm = point.bpm;
  return bpm;
}

TimeSig timeSigAt(const Project& project, double beat) {
  return segmentAtBeat(buildSegments(project), beat).sig;
}

double beatsToSeconds(const Project& project, double beat) {
  if (project.tempo.empty()) return beat * secondsPerBeat(120.0);
  double seconds = 0;
  double position = 0;
  double bpm = project.tempo.front().bpm;
  if (beat <= 0) return beat * secondsPerBeat(bpm);
  for (std::size_t i = 1; i < project.tempo.size(); ++i) {
    const auto& point = project.tempo[i];
    if (point.beat >= beat) break;
    seconds += (point.beat - position) * secondsPerBeat(bpm);
    position = point.beat;
    bpm = point.bpm;
  }
  return seconds + (beat - position) * secondsPerBeat(bpm);
}

double secondsToBeats(const Project& project, double seconds) {
  if (project.tempo.empty()) return seconds / secondsPerBeat(120.0);
  double elapsed = 0;
  double position = 0;
  double bpm = project.tempo.front().bpm;
  if (seconds <= 0) return seconds / secondsPerBeat(bpm);
  for (std::size_t i = 1; i < project.tempo.size(); ++i) {
    const auto& point = project.tempo[i];
    const double segmentSeconds = (point.beat - position) * secondsPerBeat(bpm);
    if (elapsed + segmentSeconds >= seconds) break;
    elapsed += segmentSeconds;
    position = point.beat;
    bpm = point.bpm;
  }
  return position + (seconds - elapsed) / secondsPerBeat(bpm);
}

double barToBeat(const Project& project, int bar) {
  const auto segments = buildSegments(project);
  const SigSegment* found = &segments.front();
  for (const auto& segment : segments)
    if (segment.firstBar <= bar) found = &segment;
  return found->start + (bar - found->firstBar) * found->sig.barLength();
}

BarPosition beatToBarPosition(const Project& project, double beat) {
  const auto segments = buildSegments(project);
  const auto& segment = segmentAtBeat(segments, beat);
  const double barLength = segment.sig.barLength();
  const auto barsIn = static_cast<int>(std::floor((beat - segment.start) / barLength + kEpsilon));
  const double barStart = segment.start + barsIn * barLength;
  BarPosition position;
  position.bar = segment.firstBar + barsIn;
  position.beat = std::max(0.0, beat - barStart) / segment.sig.beatUnit() + 1.0;
  return position;
}

double barPositionToBeat(const Project& project, const BarPosition& position) {
  const double barStart = barToBeat(project, position.bar);
  return barStart + (position.beat - 1.0) * timeSigAt(project, barStart).beatUnit();
}

double nextBarLine(const Project& project, double beat) {
  const auto segments = buildSegments(project);
  const auto& segment = segmentAtBeat(segments, beat);
  const double barLength = segment.sig.barLength();
  const double barsIn = std::ceil((beat - segment.start) / barLength - kEpsilon);
  double line = segment.start + barsIn * barLength;
  // A later signature change may cut this bar short.
  for (const auto& other : segments)
    if (other.start >= beat - kEpsilon && other.start < line) line = other.start;
  return line;
}

int barCount(const Project& project, double lengthBeats) {
  if (lengthBeats <= 1e-6) return 0;
  // Step back by a musically meaningless amount (well above kEpsilon) so a length
  // ending exactly on a bar line counts the bars before it, not the next one.
  return beatToBarPosition(project, lengthBeats - 1e-6).bar;
}

}  // namespace maxdaw
