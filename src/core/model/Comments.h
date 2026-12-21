#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/model/Project.h"

// Pure helpers over Project::comments: where a comment points, how that reads to a
// human ("Bateria (t3) · bars 5-6"), and the bar/beat notation commands accept.
// Bars are 1-based and follow the project's time-signature map (TempoMap.h).

namespace maxdaw::comments {

inline constexpr const char* kHuman = "human";
inline constexpr const char* kAgent = "agent";
inline constexpr const char* kAny = "any";
// A comment tagged `question` that the other party resolved goes back to its asker,
// still open, tagged `answered` (comment.resolve).
inline constexpr const char* kQuestionTag = "question";
inline constexpr const char* kAnsweredTag = "answered";

bool isValidKind(std::string_view kind);          // "human" | "agent"
bool isValidAssignee(std::string_view assignee);  // "human" | "agent" | "any"
bool isValidStatus(std::string_view status);      // "open" | "done" | "wontdo"

// True when the anchor names a track, clip or slot that no longer exists. Computed
// on demand; such a comment is kept (and keeps its last label) until someone removes it.
bool isOrphaned(const Project& project, const Comment& comment);

// The anchor's start/end in project beats: clip-relative positions are shifted by
// the clip's current start. Both empty when the anchor has no start, or when it is
// clip-relative and the clip is gone.
struct Span {
  std::optional<double> start;
  std::optional<double> end;
};
Span absoluteSpan(const Project& project, const Comment& comment);

// The stretch of time the comment is about, in project beats: its range, [s, s] for
// a point, the clip for a clip comment without a range. nullopt = no particular
// time (a whole track, slot or the project), which overlaps every range.
std::optional<std::pair<double, double>> extent(const Project& project, const Comment& comment);

// True when the comment concerns some part of [from, to) (a point at `from` counts).
bool overlaps(const Project& project, const Comment& comment, double from, double to);
// True when the comment concerns the moment `beat`: a range containing it (start
// inclusive, end exclusive), a point at it, or no particular time.
bool covers(const Project& project, const Comment& comment, double beat);

// A range: "bar 5" (all of it), "bars 5-6", "bars 5.3-7.1" ("5.2.50" = beat 2.5); it
// shows as whole bars when it starts and ends on bar lines. A point always carries its
// beat: "bar 5.1" (the downbeat), "bar 5.3".
std::string positionText(const Project& project, double start, std::optional<double> end);
// "5.3" / "5.2.50" for one position (bar.beat[.hundredths]).
std::string barBeatText(const Project& project, double beat);

// Human-readable location: "Bateria (t3) · clip Verse (c4) · bars 5-6 · notes C2-D2".
std::string makeLabel(const Project& project, const Comment& comment);

// The label without the track part, for listings grouped by track:
// "clip Verse (c4) · bars 5-6"; "whole track" when nothing else is left.
std::string localLabel(const Project& project, const Comment& comment);

// True when a comment assigned to `assignee` is for `wanted` ("any" matches both).
bool matchesAssignee(std::string_view assignee, std::string_view wanted);

// At most `maxChars` code points of UTF-8 `text` (never cutting a character in
// two), with "…" appended when something was cut; newlines become spaces.
std::string truncate(std::string_view text, std::size_t maxChars);

// Listing order: by time (comments about no particular time first), then track
// order, then age; orphaned comments last.
std::vector<const Comment*> sorted(const Project& project);

// One outline line for project.overview / clip.show:
// "! n12 bars 5-6 → agent: fill mais agressivo (human:Felipe, 1 reply)"; an
// answered question ends with " answer (Felipe): Rhodes".
// `local` drops the track from the location (the line sits under its track).
std::string outlineLine(const Project& project, const Comment& comment, bool local, std::size_t maxTextChars = 100);

// Keeps derived fields in step with the model: a comment on a clip (or slot) follows
// it to its current track, and every comment whose targets exist gets a fresh label.
// Returns true when something changed. Session calls this after every edit.
bool sync(Project& project);

// --- positions as commands accept them ----------------------------------------
// "5-6" = from the start of bar 5 to the end of bar 6; "5" = all of bar 5.
// Throws CommandError E_INVALID with a hint.
std::pair<double, double> parseBars(const Project& project, std::string_view text);
// The whole of bar `bar` (1-based).
std::pair<double, double> barRange(const Project& project, int bar);
// "5.3" = bar 5, beat 3 (counted in the time signature's beat unit); "5.2.50" = beat
// 2.5; "5" = the start of bar 5. Throws CommandError E_INVALID.
double parseAt(const Project& project, std::string_view text);

// Current time as ISO-8601 UTC with seconds: "2026-12-20T18:04:05Z".
std::string nowUtc();

// Numeric part of an id ("n12" -> 12), 0 when malformed; for stable ordering.
long long idNumber(std::string_view id);

}  // namespace maxdaw::comments
