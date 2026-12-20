#pragma once

#include <cstdint>
#include <vector>

#include "core/model/Project.h"

namespace maxdaw {

// The project's tempo and time-signature maps compiled for one sample rate: an
// immutable lookup the audio thread can use (no allocation, no model access).
// Follows core/model/TempoMap.h: tempo is piecewise constant, beats before 0
// extrapolate with the first tempo, a new bar starts at every signature change.
class Timebase {
 public:
  struct SigSegment {
    double beat = 0;       // where the signature starts
    double barLength = 4;  // quarter-note beats per bar
    double beatUnit = 1;   // quarter-note beats per counted beat
  };

  Timebase() : Timebase(Project{}, 48000.0) {}
  Timebase(const Project& project, double sampleRate);

  double sampleRate() const { return sampleRate_; }

  double beatToSeconds(double beat) const;
  double secondsToBeat(double seconds) const;
  // Nearest sample; the same beat always maps to the same sample.
  std::int64_t beatToSample(double beat) const;
  double sampleToBeat(std::int64_t sample) const { return secondsToBeat(static_cast<double>(sample) / sampleRate_); }
  double bpmAtBeat(double beat) const;

  const std::vector<SigSegment>& signatures() const { return signatures_; }
  // The signature segment that holds `beat`.
  const SigSegment& signatureAt(double beat) const;
  // Last bar line at or before `beat` / first bar line at or after it.
  double barLineAtOrBefore(double beat) const;
  double barLineAtOrAfter(double beat) const;

  // True when both map every beat to the same sample.
  bool sameMapping(const Timebase& other) const;

 private:
  struct TempoSegment {
    double beat = 0;
    double seconds = 0;
    double secondsPerBeat = 0.5;
  };

  double sampleRate_ = 48000;
  std::vector<TempoSegment> tempo_;
  std::vector<SigSegment> signatures_;
};

}  // namespace maxdaw
