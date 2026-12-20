#include "core/music/ClipOps.h"

#include <algorithm>
#include <cmath>
#include <map>

#include "core/notation/Notation.h"

namespace maxdaw::clipops {

namespace {

constexpr double kEps = 1e-9;

// splitmix64: tiny, and identical on every platform (std distributions are not).
class Random {
 public:
  explicit Random(std::uint64_t seed) : state_(seed) {}
  std::uint64_t next() {
    std::uint64_t z = (state_ += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
  }
  // Uniform in [-1, 1].
  double symmetric() { return static_cast<double>(next() >> 11) / 9007199254740992.0 * 2.0 - 1.0; }

 private:
  std::uint64_t state_;
};

}  // namespace

double contentEnd(const Clip& clip) {
  double end = 0;
  for (const auto& note : clip.notes) end = std::max(end, note.start + note.length);
  for (const auto& event : clip.cc) end = std::max(end, event.beat);
  for (const auto& event : clip.bend) end = std::max(end, event.beat);
  return end;
}

void sortNotes(std::vector<Note>& notes) {
  std::stable_sort(notes.begin(), notes.end(), [](const Note& a, const Note& b) {
    if (a.start != b.start) return a.start < b.start;
    return a.pitch < b.pitch;
  });
}

bool NoteFilter::matches(const Note& note) const {
  if (pitchMin && note.pitch < *pitchMin) return false;
  if (pitchMax && note.pitch > *pitchMax) return false;
  if (velMin && note.velocity < *velMin) return false;
  if (velMax && note.velocity > *velMax) return false;
  if (from && note.start < *from - kEps) return false;
  if (to && note.start >= *to - kEps) return false;
  return true;
}

std::vector<std::size_t> select(const std::vector<Note>& notes, const NoteFilter& filter) {
  std::vector<std::size_t> indices;
  for (std::size_t i = 0; i < notes.size(); ++i)
    if (filter.matches(notes[i])) indices.push_back(i);
  return indices;
}

double quantizedBeat(double beat, const QuantizeOptions& options) {
  const double grid = options.grid;
  if (!(grid > 0)) return beat;
  const double delay = std::clamp(options.swing, 0.0, 1.0) * grid / 2.0;
  const auto line = [&](double index) {
    const bool offBeat = std::fmod(std::fabs(index), 2.0) == 1.0;
    return index * grid + (offBeat ? delay : 0.0);
  };
  // With swing the nearest line is not always the nearest straight line.
  const double nearest = std::round(beat / grid);
  double best = line(nearest);
  for (const double candidate : {nearest - 1.0, nearest + 1.0})
    if (std::fabs(line(candidate) - beat) < std::fabs(best - beat) - kEps) best = line(candidate);
  return notation::snapBeat(std::max(0.0, best));
}

QuantizeResult quantize(std::vector<Note>& notes, const std::vector<std::size_t>& selection,
                        const QuantizeOptions& options) {
  QuantizeResult result;
  const double strength = std::clamp(options.strength, 0.0, 1.0);
  for (const std::size_t index : selection) {
    Note& note = notes[index];
    const Note before = note;
    const double target = quantizedBeat(note.start, options);
    note.start = notation::snapBeat(std::max(0.0, note.start + (target - note.start) * strength));
    if (options.lengths && options.grid > 0) {
      const double steps = std::max(1.0, std::round(note.length / options.grid));
      note.length = notation::snapBeat(note.length + (steps * options.grid - note.length) * strength);
    }
    if (!(note == before)) {
      ++result.changed;
      result.maxShift = std::max(result.maxShift, std::fabs(note.start - before.start));
    }
  }
  return result;
}

int humanize(std::vector<Note>& notes, const std::vector<std::size_t>& selection, const HumanizeOptions& options) {
  Random random(options.seed);
  int changed = 0;
  for (const std::size_t index : selection) {
    Note& note = notes[index];
    const Note before = note;
    // Both draws always happen, so changing one amount does not reshuffle the other.
    const double timeOffset = random.symmetric() * options.timing;
    const double velocityOffset = random.symmetric() * options.velocity;
    note.start = std::max(0.0, note.start + timeOffset);
    note.velocity = std::clamp(note.velocity + static_cast<int>(std::lround(velocityOffset)), 1, 127);
    if (!(note == before)) ++changed;
  }
  return changed;
}

Clip split(Clip& clip, double at, double secondsIntoClip) {
  Clip right = clip;
  right.id.clear();
  right.start = clip.start + at;
  right.length = clip.length - at;
  clip.length = at;

  if (clip.type == ClipType::Audio) {
    right.offsetSec = clip.offsetSec + secondsIntoClip;
    right.fadeIn = 0;
    clip.fadeOut = 0;
    return right;
  }

  right.notes.clear();
  right.cc.clear();
  right.bend.clear();
  std::vector<Note> left;
  for (const auto& note : clip.notes) {
    if (note.start >= at - kEps) {
      right.notes.push_back(Note{std::max(0.0, note.start - at), note.length, note.pitch, note.velocity});
      continue;
    }
    const double end = note.start + note.length;
    Note kept = note;
    if (end > at + kEps) {
      kept.length = at - note.start;
      right.notes.push_back(Note{0.0, end - at, note.pitch, note.velocity});
    }
    left.push_back(kept);
  }
  clip.notes = std::move(left);
  sortNotes(right.notes);

  // Controllers: events move with their side; the right side starts from the value
  // that was in force, or the instrument would jump at the cut.
  std::map<int, int> ccAtCut;
  std::vector<CcEvent> leftCc;
  for (const auto& event : clip.cc) {
    if (event.beat < at - kEps) {
      leftCc.push_back(event);
      ccAtCut[event.controller] = event.value;
    } else {
      right.cc.push_back(CcEvent{std::max(0.0, event.beat - at), event.controller, event.value});
    }
  }
  for (const auto& [controller, value] : ccAtCut) {
    const bool restated = std::any_of(right.cc.begin(), right.cc.end(), [&, c = controller](const CcEvent& e) {
      return e.controller == c && e.beat < kEps;
    });
    if (!restated) right.cc.insert(right.cc.begin(), CcEvent{0.0, controller, value});
  }
  clip.cc = std::move(leftCc);

  std::optional<int> bendAtCut;
  std::vector<BendEvent> leftBend;
  for (const auto& event : clip.bend) {
    if (event.beat < at - kEps) {
      leftBend.push_back(event);
      bendAtCut = event.value;
    } else {
      right.bend.push_back(BendEvent{std::max(0.0, event.beat - at), event.value});
    }
  }
  if (bendAtCut && *bendAtCut != 0 &&
      std::none_of(right.bend.begin(), right.bend.end(), [](const BendEvent& e) { return e.beat < kEps; }))
    right.bend.insert(right.bend.begin(), BendEvent{0.0, *bendAtCut});
  clip.bend = std::move(leftBend);
  return right;
}

}  // namespace maxdaw::clipops
