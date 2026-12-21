#include <algorithm>
#include <cmath>

#include "core/commands/CoreCommands.h"
#include "core/commands/Schema.h"
#include "core/music/ClipOps.h"
#include "core/music/CommandSupport.h"
#include "core/music/Theory.h"
#include "core/util/Text.h"

// note.*: edits of individual notes by index. This is what the piano roll calls
// while the user drags, so these commands never reorder the notes array: an index
// stays valid until a note before it is removed.

namespace maxdaw {

namespace {

using cmdsupport::clipParam;
using cmdsupport::requireMidiClip;
using cmdsupport::selectNotes;
using text::formatNumber;

std::string clipIdOf(const json& params) { return params.at("clip").get<std::string>(); }

json noteAdd(CommandContext& context, const json& params) {
  Project& project = context.edit();
  Clip& clip = *requireMidiClip(project, clipIdOf(params), "note.add").clip;
  const auto rows = cmdsupport::numberRows(params.at("notes"), 3, 4, "note.add", "notes", "[start, dur, pitch, vel]");

  json indices = json::array();
  double writtenEnd = 0;
  for (const auto& row : rows) {
    const double velocity = row.size() > 3 ? row[3] : 100.0;
    const bool ok = row[0] >= 0 && row[1] > 0 && row[2] == std::floor(row[2]) && row[2] >= 0 && row[2] <= 127 &&
                    velocity == std::floor(velocity) && velocity >= 1 && velocity <= 127;
    if (!ok)
      throw CommandError(errc::invalid,
                         "note.add: note [" + formatNumber(row[0]) + ", " + formatNumber(row[1]) + ", " + formatNumber(row[2]) + ", " +
                             formatNumber(velocity) + "] is out of range",
                         "Each note is [start >= 0 (clip beat), dur > 0 (beats), pitch 0..127, vel 1..127 (default 100)].");
    indices.push_back(clip.notes.size());
    clip.notes.push_back(Note{row[0], row[1], static_cast<int>(row[2]), static_cast<int>(velocity)});
    writtenEnd = std::max(writtenEnd, row[0] + row[1]);
  }
  const bool grew = cmdsupport::growToFit(project, clip, writtenEnd);
  json result = {{"clip", clip.id}, {"indices", indices}, {"noteCount", clip.notes.size()}};
  if (grew) result["length"] = clip.length;
  return result;
}

json noteRemove(CommandContext& context, const json& params) {
  Project& project = context.edit();
  Clip& clip = *requireMidiClip(project, clipIdOf(params), "note.remove").clip;
  const auto selection = selectNotes(clip, params, "note.remove", false);
  // `selection` is sorted: erase from the back so the earlier indices stay valid.
  for (auto it = selection.rbegin(); it != selection.rend(); ++it)
    clip.notes.erase(clip.notes.begin() + static_cast<std::ptrdiff_t>(*it));
  return json{{"clip", clip.id}, {"removed", selection.size()}, {"noteCount", clip.notes.size()}};
}

json noteSet(CommandContext& context, const json& params) {
  Project& project = context.edit();
  Clip& clip = *requireMidiClip(project, clipIdOf(params), "note.set").clip;
  const json wanted = {{"indices", json::array({params.at("index")})}};
  Note& note = clip.notes[selectNotes(clip, wanted, "note.set", false).front()];

  bool any = false;
  if (const auto it = params.find("start"); it != params.end()) note.start = it->get<double>(), any = true;
  if (const auto it = params.find("dur"); it != params.end()) note.length = it->get<double>(), any = true;
  if (const auto it = params.find("pitch"); it != params.end()) note.pitch = it->get<int>(), any = true;
  if (const auto it = params.find("vel"); it != params.end()) note.velocity = it->get<int>(), any = true;
  if (!any)
    throw CommandError(errc::invalid, "note.set: nothing to change", "Pass at least one of: start, dur, pitch, vel.");
  return json{{"clip", clip.id},
              {"index", params.at("index")},
              {"note", json::array({note.start, note.length, note.pitch, note.velocity})}};
}

json noteMove(CommandContext& context, const json& params) {
  Project& project = context.edit();
  Clip& clip = *requireMidiClip(project, clipIdOf(params), "note.move").clip;
  const auto selection = selectNotes(clip, params, "note.move", false);
  double dBeats = params.value("dBeats", 0.0);
  int dPitch = params.value("dPitch", 0);

  // The selection moves as one block: the offsets are reduced until every note
  // stays inside the clip's beat 0 and the MIDI range, so a drag past an edge
  // stops there instead of failing or squashing the selection.
  if (!selection.empty()) {
    double earliest = clip.notes[selection.front()].start;
    int lowest = 127, highest = 0;
    for (const std::size_t index : selection) {
      earliest = std::min(earliest, clip.notes[index].start);
      lowest = std::min(lowest, clip.notes[index].pitch);
      highest = std::max(highest, clip.notes[index].pitch);
    }
    dBeats = std::max(dBeats, -earliest);
    dPitch = std::clamp(dPitch, -lowest, 127 - highest);
  }
  for (const std::size_t index : selection) {
    clip.notes[index].start = std::max(0.0, clip.notes[index].start + dBeats);
    clip.notes[index].pitch += dPitch;
  }
  return json{{"clip", clip.id}, {"moved", selection.size()}, {"dBeats", dBeats}, {"dPitch", dPitch}};
}

json noteResize(CommandContext& context, const json& params) {
  Project& project = context.edit();
  Clip& clip = *requireMidiClip(project, clipIdOf(params), "note.resize").clip;
  const auto selection = selectNotes(clip, params, "note.resize", false);
  const double dDur = params.at("dDur").get<double>();
  for (const std::size_t index : selection)
    clip.notes[index].length = std::max(clipops::kMinNoteLength, clip.notes[index].length + dDur);
  return json{{"clip", clip.id}, {"resized", selection.size()}, {"dDur", dDur}};
}

}  // namespace

void registerNoteCommands(CommandRegistry& registry) {
  using cmdsupport::filterParam;
  using cmdsupport::indicesParam;
  const char* const indexNote =
      " A note's index is its position in the notes array of clip.get --format json. note.* commands never "
      "reorder that array, so an index stays valid until a note before it is removed.";

  {
    CommandSpec spec;
    spec.name = "note.add";
    spec.summary = "Add notes to a MIDI clip as [start, dur, pitch, vel] rows";
    spec.details = std::string("Beats are clip-relative; vel defaults to 100. The new notes go to the end of the notes "
                               "array and their indices are returned. The clip grows to the next bar line when a "
                               "note ends past it. For writing music, clip.write with notation is shorter.") +
                   indexNote;
    spec.params = schema::object({clipParam(), schema::array("notes", "[[start, dur, pitch, vel], ...]").required().nonEmpty()});
    spec.mutates = true;
    spec.examples = {"maxdaw note.add --clip c3 --notes '[[0,1,60,96],[1,0.5,64]]'"};
    registry.add(std::move(spec), noteAdd);
  }
  {
    CommandSpec spec;
    spec.name = "note.remove";
    spec.summary = "Remove notes by index or by a pitch / beat / velocity filter";
    spec.details = std::string("Pass 'indices', 'filter', or both (the indices that also match). filter {} removes every "
                               "note. Remaining notes keep their order, so later indices shift down.") +
                   indexNote;
    spec.params = schema::object({clipParam(), indicesParam(), filterParam()});
    spec.mutates = true;
    spec.examples = {"maxdaw note.remove --clip c3 --indices '[0,4]'",
                     "maxdaw note.remove --clip c3 --filter '{\"pitchMin\":72,\"from\":4,\"to\":8}'"};
    registry.add(std::move(spec), noteRemove);
  }
  {
    CommandSpec spec;
    spec.name = "note.set";
    spec.summary = "Change one note's start, length, pitch or velocity";
    spec.details = std::string("Only the params you pass are changed; the result echoes the note.") + indexNote;
    spec.params = schema::object({
        clipParam(),
        schema::integer("index", "Index of the note").required().min(0),
        schema::num("start", "Clip-relative start beat").min(0),
        schema::num("dur", "Length in beats").moreThan(0),
        schema::integer("pitch", "MIDI note number").min(0).max(127),
        schema::integer("vel", "Velocity").min(1).max(127),
    });
    spec.mutates = true;
    spec.examples = {"maxdaw note.set --clip c3 --index 2 --pitch 67 --vel 110"};
    registry.add(std::move(spec), noteSet);
  }
  {
    CommandSpec spec;
    spec.name = "note.move";
    spec.summary = "Move notes in time and/or pitch by an offset";
    spec.details = std::string("The selected notes move together. The offsets are reduced so that no note goes before "
                               "the clip start or outside pitches 0..127; the result reports the dBeats and dPitch "
                               "actually applied. Pass one 'gesture' key per drag to fold it into one undo step.") +
                   indexNote;
    spec.params = schema::object({
        clipParam(),
        indicesParam(),
        filterParam(),
        schema::num("dBeats", "Beats to move by (negative = earlier)"),
        schema::integer("dPitch", "Semitones to move by (negative = down)"),
    });
    spec.mutates = true;
    spec.examples = {"maxdaw note.move --clip c3 --indices '[0,1,2]' --dBeats 0.5", "maxdaw note.move --clip c3 --indices '[3]' --dPitch 12"};
    registry.add(std::move(spec), noteMove);
  }
  {
    CommandSpec spec;
    spec.name = "note.resize";
    spec.summary = "Lengthen or shorten notes by an offset in beats";
    spec.details = std::string("Notes never get shorter than 1/128 beat.") + indexNote;
    spec.params = schema::object({clipParam(), indicesParam(), filterParam(),
                                  schema::num("dDur", "Beats to add to the length (negative = shorter)").required()});
    spec.mutates = true;
    spec.examples = {"maxdaw note.resize --clip c3 --indices '[0,1]' --dDur -0.25"};
    registry.add(std::move(spec), noteResize);
  }
}

}  // namespace maxdaw
