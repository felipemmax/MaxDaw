#pragma once

#include <optional>
#include <vector>

#include "core/model/Project.h"
#include "engine/graph/Player.h"
#include "engine/graph/Timebase.h"

namespace maxdaw {

// Turns the MIDI captured during one recording pass into a clip.
//
//   * The clip covers the recorded notes, snapped outwards to bar lines.
//   * Events carry their own beats (see RecordedMidi); `timebase` only places the bar
//     lines, so it is the project's current one.
//   * A note still held when recording stops ends at `stopBeat`.
//   * Controllers and pitch bend inside the clip are kept; the last value each had
//     before the clip starts is placed at the clip start when it is not the default,
//     so a pedal or wheel that was already down still applies.
//   * Aftertouch and program changes are played live but not stored (the model has
//     no place for them).
//
// Returns nullopt when no note was played. The clip has no id yet.
std::optional<Clip> buildRecordedClip(const std::vector<RecordedMidi>& events, const Timebase& timebase,
                                      double stopBeat);

}  // namespace maxdaw
