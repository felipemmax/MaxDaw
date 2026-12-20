#include "engine/io/Recorder.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace maxdaw {

namespace {

constexpr double kMinNoteBeats = 1.0 / 64.0;

double tidy(double beat) { return std::round(beat * 1e6) / 1e6; }

struct AbsoluteNote {
  double start = 0;
  double end = 0;
  int pitch = 0;
  int velocity = 0;
};

}  // namespace

std::optional<Clip> buildRecordedClip(const std::vector<RecordedMidi>& events, const Timebase& timebase,
                                      std::int64_t stopSample) {
  std::vector<RecordedMidi> ordered = events;
  std::stable_sort(ordered.begin(), ordered.end(),
                   [](const RecordedMidi& a, const RecordedMidi& b) { return a.sample < b.sample; });

  std::vector<AbsoluteNote> notes;
  std::array<std::vector<std::size_t>, 128> open;  // indices into `notes`, per pitch
  struct Controller {
    double beat;
    int number;
    int value;
  };
  struct Bend {
    double beat;
    int value;
  };
  std::vector<Controller> controllers;
  std::vector<Bend> bends;

  for (const auto& event : ordered) {
    const int status = event.data[0] & 0xF0;
    const double beat = timebase.sampleToBeat(event.sample);
    const int d1 = event.data[1] & 0x7F;
    const int d2 = event.data[2] & 0x7F;
    if (status == 0x90 && d2 > 0) {
      open[static_cast<std::size_t>(d1)].push_back(notes.size());
      notes.push_back({beat, -1.0, d1, d2});
    } else if (status == 0x80 || status == 0x90) {
      auto& held = open[static_cast<std::size_t>(d1)];
      if (held.empty()) continue;  // its note-on came before recording started
      notes[held.back()].end = beat;
      held.pop_back();
    } else if (status == 0xB0) {
      controllers.push_back({beat, d1, d2});
    } else if (status == 0xE0) {
      bends.push_back({beat, ((d2 << 7) | d1) - 8192});
    }
  }
  if (notes.empty()) return std::nullopt;

  const double stopBeat = timebase.sampleToBeat(stopSample);
  double first = notes.front().start;
  double last = 0;
  for (auto& note : notes) {
    if (note.end < 0) note.end = std::max(stopBeat, note.start);
    note.end = std::max(note.end, note.start + kMinNoteBeats);
    first = std::min(first, note.start);
    last = std::max(last, note.end);
  }

  const double clipStart = std::max(0.0, timebase.barLineAtOrBefore(std::max(0.0, first)));
  double clipEnd = timebase.barLineAtOrAfter(last);
  if (clipEnd <= clipStart + 1e-9) clipEnd = clipStart + timebase.signatureAt(clipStart).barLength;

  Clip clip;
  clip.type = ClipType::Midi;
  clip.start = tidy(clipStart);
  clip.length = tidy(clipEnd - clipStart);
  for (const auto& note : notes) {
    Note out;
    out.start = tidy(std::max(0.0, note.start - clipStart));
    out.length = std::max(kMinNoteBeats, tidy(note.end - note.start));
    out.pitch = note.pitch;
    out.velocity = std::clamp(note.velocity, 1, 127);
    clip.notes.push_back(out);
  }
  std::stable_sort(clip.notes.begin(), clip.notes.end(), [](const Note& a, const Note& b) {
    return a.start != b.start ? a.start < b.start : a.pitch < b.pitch;
  });

  std::array<int, 128> before;
  before.fill(-1);
  for (const auto& controller : controllers) {
    if (controller.beat < clipStart) {
      before[static_cast<std::size_t>(controller.number)] = controller.value;
    } else if (controller.beat < clipEnd) {
      clip.cc.push_back({tidy(controller.beat - clipStart), controller.number, controller.value});
    }
  }
  std::vector<CcEvent> carried;
  for (int number = 0; number < 128; ++number)
    if (before[static_cast<std::size_t>(number)] > 0)
      carried.push_back({0.0, number, before[static_cast<std::size_t>(number)]});
  clip.cc.insert(clip.cc.begin(), carried.begin(), carried.end());

  std::optional<int> bendBefore;
  for (const auto& bend : bends) {
    if (bend.beat < clipStart) {
      bendBefore = bend.value;
    } else if (bend.beat < clipEnd) {
      clip.bend.push_back({tidy(bend.beat - clipStart), bend.value});
    }
  }
  if (bendBefore && *bendBefore != 0) clip.bend.insert(clip.bend.begin(), BendEvent{0.0, *bendBefore});
  return clip;
}

}  // namespace maxdaw
