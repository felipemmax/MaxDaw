#include "engine/graph/Timebase.h"

#include <algorithm>
#include <cmath>

namespace maxdaw {

namespace {
constexpr double kEpsilon = 1e-9;
}

Timebase::Timebase(const Project& project, double sampleRate) : sampleRate_(sampleRate > 0 ? sampleRate : 48000.0) {
  double seconds = 0;
  double beat = 0;
  double secondsPerBeat = 0.5;
  if (!project.tempo.empty()) secondsPerBeat = 60.0 / std::max(project.tempo.front().bpm, 1e-6);
  tempo_.push_back({0.0, 0.0, secondsPerBeat});
  for (std::size_t i = 1; i < project.tempo.size(); ++i) {
    const auto& point = project.tempo[i];
    if (point.beat <= beat) {
      // Same position as the previous point: the later one wins.
      tempo_.back().secondsPerBeat = 60.0 / std::max(point.bpm, 1e-6);
      secondsPerBeat = tempo_.back().secondsPerBeat;
      continue;
    }
    seconds += (point.beat - beat) * secondsPerBeat;
    beat = point.beat;
    secondsPerBeat = 60.0 / std::max(point.bpm, 1e-6);
    tempo_.push_back({beat, seconds, secondsPerBeat});
  }

  for (std::size_t i = 0; i < project.timeSig.size(); ++i) {
    const auto& point = project.timeSig[i];
    const int num = std::max(1, point.num);
    const int den = std::max(1, point.den);
    signatures_.push_back({i == 0 ? 0.0 : point.beat, num * 4.0 / den, 4.0 / den});
  }
  if (signatures_.empty()) signatures_.push_back({});
}

double Timebase::beatToSeconds(double beat) const {
  const TempoSegment* segment = &tempo_.front();
  for (const auto& candidate : tempo_) {
    if (candidate.beat > beat) break;
    segment = &candidate;
  }
  return segment->seconds + (beat - segment->beat) * segment->secondsPerBeat;
}

double Timebase::secondsToBeat(double seconds) const {
  const TempoSegment* segment = &tempo_.front();
  for (const auto& candidate : tempo_) {
    if (candidate.seconds > seconds) break;
    segment = &candidate;
  }
  return segment->beat + (seconds - segment->seconds) / segment->secondsPerBeat;
}

std::int64_t Timebase::beatToSample(double beat) const {
  return static_cast<std::int64_t>(std::llround(beatToSeconds(beat) * sampleRate_));
}

double Timebase::bpmAtBeat(double beat) const {
  const TempoSegment* segment = &tempo_.front();
  for (const auto& candidate : tempo_) {
    if (candidate.beat > beat + kEpsilon) break;
    segment = &candidate;
  }
  return 60.0 / segment->secondsPerBeat;
}

const Timebase::SigSegment& Timebase::signatureAt(double beat) const {
  const SigSegment* segment = &signatures_.front();
  for (const auto& candidate : signatures_) {
    if (candidate.beat > beat + kEpsilon) break;
    segment = &candidate;
  }
  return *segment;
}

double Timebase::barLineAtOrBefore(double beat) const {
  const SigSegment& segment = signatureAt(beat);
  const double bars = std::floor((beat - segment.beat) / segment.barLength + kEpsilon);
  return segment.beat + bars * segment.barLength;
}

double Timebase::barLineAtOrAfter(double beat) const {
  const SigSegment& segment = signatureAt(beat);
  const double bars = std::ceil((beat - segment.beat) / segment.barLength - kEpsilon);
  double line = segment.beat + bars * segment.barLength;
  // A later signature change cuts the bar short.
  for (const auto& other : signatures_)
    if (other.beat >= beat - kEpsilon && other.beat < line) line = other.beat;
  return line;
}

bool Timebase::sameMapping(const Timebase& other) const {
  if (sampleRate_ != other.sampleRate_ || tempo_.size() != other.tempo_.size()) return false;
  for (std::size_t i = 0; i < tempo_.size(); ++i)
    if (tempo_[i].beat != other.tempo_[i].beat || tempo_[i].secondsPerBeat != other.tempo_[i].secondsPerBeat)
      return false;
  return true;
}

}  // namespace maxdaw
