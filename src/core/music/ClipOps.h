#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include "core/model/Project.h"

// Edits of a clip's events as plain functions over the model, so the commands that
// expose them stay thin and the maths can be tested on its own.

namespace maxdaw::clipops {

// Shortest note an edit may leave behind (a 512th note).
inline constexpr double kMinNoteLength = 1.0 / 128.0;

// Furthest beat any note or event of the clip reaches (0 for an empty clip).
double contentEnd(const Clip& clip);

// Storage order written by clip.write and midi.import: start, then pitch.
void sortNotes(std::vector<Note>& notes);

// Selects notes by pitch, start beat and velocity. Unset bounds do not constrain.
struct NoteFilter {
  std::optional<int> pitchMin, pitchMax;  // inclusive
  std::optional<int> velMin, velMax;      // inclusive
  std::optional<double> from, to;         // clip-relative start beat in [from, to)
  bool matches(const Note& note) const;
};
std::vector<std::size_t> select(const std::vector<Note>& notes, const NoteFilter& filter);

struct QuantizeOptions {
  double grid = 0.25;    // beats between grid lines
  double strength = 1;   // 0 = leave, 1 = move all the way to the grid
  double swing = 0;      // 0..1: every second grid line is played late by swing * grid / 2
  bool lengths = false;  // also round note lengths to whole grid steps (at least one)
};
// The grid position (swing applied) nearest to `beat`.
double quantizedBeat(double beat, const QuantizeOptions& options);
struct QuantizeResult {
  int changed = 0;
  double maxShift = 0;  // largest distance a note start moved, in beats
};
QuantizeResult quantize(std::vector<Note>& notes, const std::vector<std::size_t>& selection,
                        const QuantizeOptions& options);

struct HumanizeOptions {
  double timing = 0.02;  // largest start offset in beats, either way
  int velocity = 8;      // largest velocity offset, either way
  std::uint64_t seed = 0;
};
// Deterministic for a given seed and note order. Returns the number of notes changed.
int humanize(std::vector<Note>& notes, const std::vector<std::size_t>& selection, const HumanizeOptions& options);

// Cuts `clip` at the clip-relative beat `at` (0 < at < length): `clip` keeps the
// left part and the right part is returned with an empty id and `start` already
// set. A note sounding across the cut is cut in two. The right part begins with
// the controller and pitch-bend values in force at the cut. `secondsIntoClip` is
// how far into an audio clip's file the cut is.
Clip split(Clip& clip, double at, double secondsIntoClip);

}  // namespace maxdaw::clipops
