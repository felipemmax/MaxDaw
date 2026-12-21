#pragma once

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "core/commands/CommandError.h"
#include "core/commands/Schema.h"
#include "core/model/Project.h"
#include "core/music/ClipOps.h"
#include "core/notation/Notation.h"

// Helpers shared by the clip.*, note.* and midi.* command files: the params they
// have in common and the lookups that turn them into model objects.

namespace maxdaw::cmdsupport {

schema::Param clipParam();     // required "clip"
schema::Param indicesParam();  // optional "indices": [int...]
schema::Param filterParam();   // optional "filter": {pitchMin, pitchMax, from, to, velMin, velMax}

// The clip, which must be a MIDI clip: E_NOT_FOUND / E_INVALID with a hint otherwise.
ClipRef requireMidiClip(Project& project, const std::string& clipId, const char* command);
ConstClipRef requireMidiClip(const Project& project, const std::string& clipId, const char* command);

clipops::NoteFilter filterFromJson(const json& filter);

// Note indices named by "indices" and/or "filter" in `params` (both: the indices
// that also pass the filter). Neither present: every note when `allWhenUnset`,
// otherwise E_INVALID. Indices are validated against the clip and returned sorted
// without duplicates.
std::vector<std::size_t> selectNotes(const Clip& clip, const json& params, const char* command, bool allWhenUnset);

// First project bar line at or after the clip-relative beat, as a clip-relative beat.
double barCeil(const Project& project, const Clip& clip, double clipBeat);
// Lengthens the clip to the next bar line when what a command just wrote reaches past
// its end (`writtenEnd`, clip beats: the end of the new notes or the last new event).
// Content already past the end of a shortened clip is not looked at: it stays hidden
// until the clip is lengthened on purpose. Returns true when the length changed.
bool growToFit(const Project& project, Clip& clip, double writtenEnd);

// True when the track plays a drum kit (so pitches read better as kick/snare/hh).
bool isDrumTrack(const Track& track);

// The notes of `clip` that start in [from, to) (clip beats), within the pitch band
// when one is given: {clip, track, name, start, at, to, noteCount, notes (notation
// from `at`, which clip.write --mode merge --at <at> takes back), indices, held?
// (notes started earlier and still sounding at `from`), outsideBand? (notes the band
// hid), truncated? (more than `budget` notes)}. Uses up `budget`.
json notesWindow(const Project& project, const Track& track, const Clip& clip, double from, double to,
                 std::optional<int> pitchLow, std::optional<int> pitchHigh, std::size_t& budget);

// The clip-beat range [from, to) named by params "from"/"to" (clip beats) or "bars"
// (project bars, "12-13" or "12"), clamped to the clip; the whole clip by default.
// E_INVALID for an empty range or bars outside the clip.
std::pair<double, double> clipRange(const Project& project, const Clip& clip, const json& params, const char* command);

// One line of clip.list.
json clipSummary(const Track& track, const Clip& clip);

// [[a, b, ...], ...] rows of numbers; throws E_INVALID naming the row otherwise.
std::vector<std::vector<double>> numberRows(const json& rows, std::size_t minColumns, std::size_t maxColumns,
                                            const char* command, const char* param, const char* shape);

}  // namespace maxdaw::cmdsupport
