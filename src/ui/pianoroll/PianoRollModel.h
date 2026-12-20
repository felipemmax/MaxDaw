#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "core/model/Project.h"
#include "core/model/TempoMap.h"

// The parts of the piano roll that need no window: note identity (how a selection
// survives edits made by somebody else), the start-sorted index used to cull notes
// while painting, and the bar/grid arithmetic shared by the ruler, the grid and
// snapping. Private to src/ui/pianoroll.

namespace maxdaw::pianoroll {

// A note has no id: commands address it by its index in the clip, and that index
// changes whenever anybody edits the clip. The editor therefore remembers notes by
// value and turns them back into indices right before it sends a command. Times
// are compared at 1e-5 beat so a value that went through a command's arithmetic
// (start + dBeats) still matches.
struct NoteKey {
  std::int64_t start = 0;
  std::int64_t length = 0;
  int pitch = 0;
  int velocity = 0;
  auto operator<=>(const NoteKey&) const = default;
};
NoteKey keyOf(const Note& note);

// Indices of `wanted` in `notes`, in the order of `wanted`; equal notes map to
// distinct indices. nullopt when at least one of them no longer exists.
std::optional<std::vector<int>> resolveIndices(const std::vector<Note>& notes, const std::vector<Note>& wanted);

// One flag per note of `notes`: 1 when it is in `wanted`. `wanted` is reduced to the
// notes that still exist (duplicates are counted, not merged).
std::vector<std::uint8_t> markSelected(const std::vector<Note>& notes, std::vector<Note>& wanted);

// Notes ordered by start, plus the longest note, which bounds how far left of a
// time range a note that still reaches into it can start.
class NoteIndex {
 public:
  void rebuild(const std::vector<Note>& notes);

  // Calls fn(index) for every note that may overlap [from, to) (clip-relative
  // beats), in start order. Cost: O(log n + notes starting in the widened range).
  template <typename Fn>
  void forEachInRange(double from, double to, Fn&& fn) const {
    for (std::size_t i = lowerBound(from - maxLength_); i < order_.size(); ++i) {
      if (starts_[i] >= to) break;
      fn(order_[i]);
    }
  }

  bool empty() const { return order_.empty(); }
  std::size_t size() const { return order_.size(); }
  double endBeat() const { return endBeat_; }  // latest note end, 0 when empty
  int minPitch() const { return minPitch_; }
  int maxPitch() const { return maxPitch_; }

 private:
  std::size_t lowerBound(double start) const;

  std::vector<int> order_;
  std::vector<double> starts_;  // starts_[i] = start of note order_[i]
  double maxLength_ = 0;
  double endBeat_ = 0;
  int minPitch_ = 60;
  int maxPitch_ = 60;
};

struct GridSetting {
  bool snap = true;
  int division = 16;  // 1 = whole note ... 64
  bool triplet = false;
  bool dotted = false;

  // Distance between grid lines in quarter-note beats.
  double stepBeats() const;
  std::string label() const;  // "1/16", "1/8T", "1/4."
};

struct BarInfo {
  int bar = 1;       // 1-based project bar number
  double start = 0;  // project beats
  double end = 0;
  TimeSig sig;
};

// The bars that overlap [from, to) in project beats, following the time-signature map.
std::vector<BarInfo> barsInRange(const Project& project, double from, double to);

// Grid lines restart at every bar line, so snapping is done inside the bar that
// holds `beat` (project beats) and never crosses into the next one.
double snapToGrid(const Project& project, double beat, double step);
double floorToGrid(const Project& project, double beat, double step);

bool isBlackKey(int pitch);
std::string pitchName(int pitch);    // 60 -> "C4"
const char* gmDrumName(int pitch);   // "" outside the General MIDI percussion map
std::string barBeatText(const Project& project, double beat);  // "3.2.50"

// The two bulk edits the toolbar offers on a selection. Commands apply them to a
// whole clip; for a selection the editor computes the result and replaces the notes.
Note quantized(const Project& project, double clipStart, const Note& note, double step, double strength);

}  // namespace maxdaw::pianoroll
