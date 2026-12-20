#pragma once

#include "core/model/Project.h"

// Tempo and bar arithmetic over Project::tempo / Project::timeSig.
//
// Tempo is piecewise constant: each TempoPoint holds until the next one.
// A time signature holds until the next TimeSigPoint; a new bar always starts at a
// TimeSigPoint, so if a change is placed mid-bar the previous bar is cut short.
// Bars are numbered from 1. Beats before 0 extrapolate with the first tempo/signature.

namespace maxdaw {

struct TimeSig {
  int num = 4;
  int den = 4;
  // Length of one bar in quarter-note beats (6/8 -> 3, 4/4 -> 4, 7/8 -> 3.5).
  double barLength() const { return num * 4.0 / den; }
  // Length of one counted beat (the denominator note) in quarter-note beats.
  double beatUnit() const { return 4.0 / den; }
};

// A musical position as a human counts it: bar 3, beat 2.5. Both are 1-based and
// `beat` counts denominator notes (eighths in 6/8).
struct BarPosition {
  int bar = 1;
  double beat = 1;
};

double bpmAt(const Project&, double beat);
TimeSig timeSigAt(const Project&, double beat);

double beatsToSeconds(const Project&, double beat);
double secondsToBeats(const Project&, double seconds);

// Quarter-note beat at which bar `bar` (1-based) starts.
double barToBeat(const Project&, int bar);
// Bar containing `beat` and the position inside it.
BarPosition beatToBarPosition(const Project&, double beat);
double barPositionToBeat(const Project&, const BarPosition&);
// First bar line at or after `beat`.
double nextBarLine(const Project&, double beat);
// Number of bars needed to hold [0, lengthBeats): 16 beats of 4/4 -> 4, 17 -> 5, 0 -> 0.
int barCount(const Project&, double lengthBeats);

}  // namespace maxdaw
