#include "ui/pianoroll/PianoRollModel.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numeric>

namespace maxdaw::pianoroll {

namespace {

constexpr double kKeyScale = 1e5;

struct KeyedIndex {
  NoteKey key;
  int index = 0;
  bool operator<(const KeyedIndex& other) const {
    if (const auto c = key <=> other.key; c != 0) return c < 0;
    return index < other.index;
  }
};

std::vector<KeyedIndex> sortedKeys(const std::vector<Note>& notes) {
  std::vector<KeyedIndex> keys;
  keys.reserve(notes.size());
  for (std::size_t i = 0; i < notes.size(); ++i) keys.push_back({keyOf(notes[i]), static_cast<int>(i)});
  std::sort(keys.begin(), keys.end());
  return keys;
}

// The bar holding `beat`: its start and its time signature.
BarInfo barAt(const Project& project, double beat) {
  beat = std::max(0.0, beat);
  BarInfo info;
  const BarPosition position = beatToBarPosition(project, beat);
  info.bar = position.bar;
  info.start = barToBeat(project, position.bar);
  info.end = barToBeat(project, position.bar + 1);
  info.sig = timeSigAt(project, info.start);
  return info;
}

}  // namespace

NoteKey keyOf(const Note& note) {
  return NoteKey{std::llround(note.start * kKeyScale), std::llround(note.length * kKeyScale), note.pitch,
                 note.velocity};
}

std::optional<std::vector<int>> resolveIndices(const std::vector<Note>& notes, const std::vector<Note>& wanted) {
  const std::vector<KeyedIndex> keys = sortedKeys(notes);
  std::vector<std::uint8_t> used(notes.size(), 0);
  std::vector<int> indices;
  indices.reserve(wanted.size());
  for (const Note& note : wanted) {
    const NoteKey key = keyOf(note);
    auto it = std::lower_bound(keys.begin(), keys.end(), KeyedIndex{key, -1});
    while (it != keys.end() && it->key == key && used[static_cast<std::size_t>(it->index)] != 0) ++it;
    if (it == keys.end() || it->key != key) return std::nullopt;
    used[static_cast<std::size_t>(it->index)] = 1;
    indices.push_back(it->index);
  }
  return indices;
}

std::vector<std::uint8_t> markSelected(const std::vector<Note>& notes, std::vector<Note>& wanted) {
  std::vector<std::uint8_t> flags(notes.size(), 0);
  if (wanted.empty()) return flags;
  const std::vector<KeyedIndex> keys = sortedKeys(notes);
  std::vector<Note> kept;
  kept.reserve(wanted.size());
  for (const Note& note : wanted) {
    const NoteKey key = keyOf(note);
    auto it = std::lower_bound(keys.begin(), keys.end(), KeyedIndex{key, -1});
    while (it != keys.end() && it->key == key && flags[static_cast<std::size_t>(it->index)] != 0) ++it;
    if (it == keys.end() || it->key != key) continue;
    flags[static_cast<std::size_t>(it->index)] = 1;
    kept.push_back(notes[static_cast<std::size_t>(it->index)]);
  }
  wanted = std::move(kept);
  return flags;
}

void NoteIndex::rebuild(const std::vector<Note>& notes) {
  order_.resize(notes.size());
  std::iota(order_.begin(), order_.end(), 0);
  std::stable_sort(order_.begin(), order_.end(), [&](int a, int b) {
    return notes[static_cast<std::size_t>(a)].start < notes[static_cast<std::size_t>(b)].start;
  });
  starts_.resize(notes.size());
  maxLength_ = 0;
  endBeat_ = 0;
  minPitch_ = 127;
  maxPitch_ = 0;
  for (std::size_t i = 0; i < order_.size(); ++i) {
    const Note& note = notes[static_cast<std::size_t>(order_[i])];
    starts_[i] = note.start;
    maxLength_ = std::max(maxLength_, note.length);
    endBeat_ = std::max(endBeat_, note.start + note.length);
    minPitch_ = std::min(minPitch_, note.pitch);
    maxPitch_ = std::max(maxPitch_, note.pitch);
  }
  if (notes.empty()) minPitch_ = maxPitch_ = 60;
}

std::size_t NoteIndex::lowerBound(double start) const {
  return static_cast<std::size_t>(std::lower_bound(starts_.begin(), starts_.end(), start) - starts_.begin());
}

double GridSetting::stepBeats() const {
  double step = 4.0 / std::max(1, division);
  if (triplet) step *= 2.0 / 3.0;
  if (dotted) step *= 1.5;
  return step;
}

std::string GridSetting::label() const {
  std::string text = "1/" + std::to_string(division);
  if (triplet) text += "T";
  if (dotted) text += ".";
  return text;
}

std::vector<BarInfo> barsInRange(const Project& project, double from, double to) {
  std::vector<BarInfo> bars;
  BarInfo bar = barAt(project, from);
  // The guard only matters for a degenerate map; a bar is never shorter than 1/16 beat.
  for (int guard = 0; bar.start < to && guard < 100000; ++guard) {
    bars.push_back(bar);
    const double next = bar.end;
    if (!(next > bar.start)) break;
    bar.bar += 1;
    bar.start = next;
    bar.end = barToBeat(project, bar.bar + 1);
    bar.sig = timeSigAt(project, bar.start);
  }
  return bars;
}

double snapToGrid(const Project& project, double beat, double step) {
  if (!(step > 0)) return std::max(0.0, beat);
  const BarInfo bar = barAt(project, beat);
  const double snapped = bar.start + std::round((std::max(0.0, beat) - bar.start) / step) * step;
  return std::min(snapped, bar.end);
}

double floorToGrid(const Project& project, double beat, double step) {
  if (!(step > 0)) return std::max(0.0, beat);
  const BarInfo bar = barAt(project, beat);
  return bar.start + std::floor((std::max(0.0, beat) - bar.start) / step + 1e-9) * step;
}

bool isBlackKey(int pitch) {
  switch (((pitch % 12) + 12) % 12) {
    case 1:
    case 3:
    case 6:
    case 8:
    case 10:
      return true;
    default:
      return false;
  }
}

std::string pitchName(int pitch) {
  static const char* const names[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
  return std::string(names[((pitch % 12) + 12) % 12]) + std::to_string(pitch / 12 - 1);
}

const char* gmDrumName(int pitch) {
  static const char* const names[] = {
      "Kick 2",     "Kick",       "Side Stick", "Snare",     "Clap",      "Snare 2",   "Tom Low 2", "Hat Closed",
      "Tom Low",    "Hat Pedal",  "Tom Mid 2",  "Hat Open",  "Tom Mid",   "Tom High 2", "Crash",    "Tom High",
      "Ride",       "China",      "Ride Bell",  "Tambourine", "Splash",   "Cowbell",   "Crash 2",   "Vibraslap",
      "Ride 2",     "Bongo Hi",   "Bongo Lo",   "Conga Mute", "Conga Hi", "Conga Lo",  "Timbale Hi", "Timbale Lo",
      "Agogo Hi",   "Agogo Lo",   "Cabasa",     "Maracas",   "Whistle S", "Whistle L", "Guiro S",   "Guiro L",
      "Claves",     "Block Hi",   "Block Lo",   "Cuica Mute", "Cuica Open", "Triangle M", "Triangle"};
  constexpr int first = 35;
  constexpr int count = static_cast<int>(sizeof(names) / sizeof(names[0]));
  return pitch >= first && pitch < first + count ? names[pitch - first] : "";
}

std::string barBeatText(const Project& project, double beat) {
  const BarPosition position = beatToBarPosition(project, std::max(0.0, beat));
  const int whole = static_cast<int>(std::floor(position.beat + 1e-6));
  const int hundredths = std::clamp(static_cast<int>(std::lround((position.beat - whole) * 100.0)), 0, 99);
  char buffer[48];
  std::snprintf(buffer, sizeof(buffer), "%d.%d.%02d", position.bar, whole, hundredths);
  return buffer;
}

Note quantized(const Project& project, double clipStart, const Note& note, double step, double strength) {
  Note result = note;
  const double absolute = clipStart + note.start;
  const double target = snapToGrid(project, absolute, step);
  result.start = std::max(0.0, note.start + (target - absolute) * std::clamp(strength, 0.0, 1.0));
  return result;
}

}  // namespace maxdaw::pianoroll
