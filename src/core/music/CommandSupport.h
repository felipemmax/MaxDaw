#pragma once

#include <string>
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
// Lengthens the clip to the next bar line when its notes or events reach past its
// end. Returns true when the length changed.
bool growToFit(const Project& project, Clip& clip);

// True when the track plays a drum kit (so pitches read better as kick/snare/hh).
bool isDrumTrack(const Track& track);

// One line of clip.list.
json clipSummary(const Track& track, const Clip& clip);

// [[a, b, ...], ...] rows of numbers; throws E_INVALID naming the row otherwise.
std::vector<std::vector<double>> numberRows(const json& rows, std::size_t minColumns, std::size_t maxColumns,
                                            const char* command, const char* param, const char* shape);

}  // namespace maxdaw::cmdsupport
