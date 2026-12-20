#include "core/music/CommandSupport.h"

#include <algorithm>
#include <cmath>

#include "core/model/ProjectJson.h"
#include "core/model/TempoMap.h"
#include "core/util/Text.h"

namespace maxdaw::cmdsupport {

schema::Param clipParam() { return schema::str("clip", "Clip id, e.g. c3").required(); }

schema::Param indicesParam() {
  return schema::array("indices", "Note indices: positions in the clip's notes array (clip.get --format json)")
      .items(json{{"type", "integer"}, {"minimum", 0}});
}

schema::Param filterParam() {
  return schema::object("filter", "Select notes by {pitchMin, pitchMax, from, to (clip beats, start in [from,to)), "
                                  "velMin, velMax}; {} selects all")
      .properties(schema::object({
          schema::integer("pitchMin", "Lowest pitch (MIDI number)").min(0).max(127),
          schema::integer("pitchMax", "Highest pitch (MIDI number)").min(0).max(127),
          schema::num("from", "Notes starting at or after this clip beat").min(0),
          schema::num("to", "Notes starting before this clip beat").min(0),
          schema::integer("velMin", "Lowest velocity").min(1).max(127),
          schema::integer("velMax", "Highest velocity").min(1).max(127),
      }));
}

namespace {
[[noreturn]] void notMidi(const std::string& clipId, const char* command) {
  throw CommandError(errc::invalid, std::string(command) + ": clip " + clipId + " is an audio clip and has no notes",
                     "Pick a MIDI clip (clip.list shows the type of each clip).");
}
}  // namespace

ClipRef requireMidiClip(Project& project, const std::string& clipId, const char* command) {
  const ClipRef ref = project.requireClip(clipId);
  if (ref.clip->type != ClipType::Midi) notMidi(clipId, command);
  return ref;
}

ConstClipRef requireMidiClip(const Project& project, const std::string& clipId, const char* command) {
  const ConstClipRef ref = project.requireClip(clipId);
  if (ref.clip->type != ClipType::Midi) notMidi(clipId, command);
  return ref;
}

clipops::NoteFilter filterFromJson(const json& filter) {
  clipops::NoteFilter result;
  if (const auto it = filter.find("pitchMin"); it != filter.end()) result.pitchMin = it->get<int>();
  if (const auto it = filter.find("pitchMax"); it != filter.end()) result.pitchMax = it->get<int>();
  if (const auto it = filter.find("velMin"); it != filter.end()) result.velMin = it->get<int>();
  if (const auto it = filter.find("velMax"); it != filter.end()) result.velMax = it->get<int>();
  if (const auto it = filter.find("from"); it != filter.end()) result.from = it->get<double>();
  if (const auto it = filter.find("to"); it != filter.end()) result.to = it->get<double>();
  return result;
}

std::vector<std::size_t> selectNotes(const Clip& clip, const json& params, const char* command, bool allWhenUnset) {
  const auto indicesIt = params.find("indices");
  const auto filterIt = params.find("filter");
  const bool hasIndices = indicesIt != params.end();
  const bool hasFilter = filterIt != params.end();
  if (!hasIndices && !hasFilter && !allWhenUnset)
    throw CommandError(errc::invalid, std::string(command) + ": say which notes with 'indices' or 'filter'",
                       "indices are positions in the notes array of clip.get --format json; "
                       "filter is e.g. {\"pitchMin\":60,\"from\":4,\"to\":8}, and {} selects every note.");

  std::vector<std::size_t> selection;
  if (hasIndices) {
    for (const auto& entry : *indicesIt) {
      const long long index = entry.get<long long>();
      if (index < 0 || static_cast<std::size_t>(index) >= clip.notes.size())
        throw CommandError(errc::invalid,
                           std::string(command) + ": note index " + std::to_string(index) + " does not exist; clip " +
                               clip.id + " has " + std::to_string(clip.notes.size()) + " note(s)",
                           "Indices are 0-based positions in the notes array of clip.get --format json; they "
                           "shift when notes are removed.");
      selection.push_back(static_cast<std::size_t>(index));
    }
    std::sort(selection.begin(), selection.end());
    selection.erase(std::unique(selection.begin(), selection.end()), selection.end());
  } else {
    for (std::size_t i = 0; i < clip.notes.size(); ++i) selection.push_back(i);
  }
  if (hasFilter) {
    const clipops::NoteFilter filter = filterFromJson(*filterIt);
    selection.erase(std::remove_if(selection.begin(), selection.end(),
                                   [&](std::size_t index) { return !filter.matches(clip.notes[index]); }),
                    selection.end());
  }
  return selection;
}

double barCeil(const Project& project, const Clip& clip, double clipBeat) {
  return nextBarLine(project, clip.start + clipBeat) - clip.start;
}

bool growToFit(const Project& project, Clip& clip) {
  const double end = clipops::contentEnd(clip);
  if (end <= clip.length + 1e-9) return false;
  clip.length = barCeil(project, clip, end);
  return true;
}

bool isDrumTrack(const Track& track) {
  if (track.extra.is_object())
    if (const auto it = track.extra.find("midiChannel"); it != track.extra.end() && it->is_number_integer() && *it == 10)
      return true;
  if (!track.instrument) return false;
  const std::string plugin = text::toLower(track.instrument->plugin);
  const std::string preset = text::toLower(track.instrument->preset);
  return plugin.find("drum") != std::string::npos || preset.find("drum") != std::string::npos;
}

json clipSummary(const Track& track, const Clip& clip) {
  json j = {{"id", clip.id},       {"track", track.id},    {"type", clipTypeName(clip.type)},
            {"name", clip.name},   {"start", clip.start},  {"length", clip.length}};
  if (clip.type == ClipType::Midi) j["notes"] = clip.notes.size();
  else j["file"] = clip.file;
  return j;
}

std::vector<std::vector<double>> numberRows(const json& rows, std::size_t minColumns, std::size_t maxColumns,
                                            const char* command, const char* param, const char* shape) {
  std::vector<std::vector<double>> result;
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const json& row = rows[i];
    bool ok = row.is_array() && row.size() >= minColumns && row.size() <= maxColumns;
    if (ok)
      for (const auto& value : row) ok = ok && value.is_number() && std::isfinite(value.get<double>());
    if (!ok)
      throw CommandError(errc::invalid,
                         std::string(command) + ": " + param + "[" + std::to_string(i) + "] must be " + shape +
                             ", got " + row.dump().substr(0, 60),
                         std::string("Pass ") + param + " as a JSON array of arrays, e.g. --" + param + " '[" + shape + "]'.");
    result.push_back(row.get<std::vector<double>>());
  }
  return result;
}

}  // namespace maxdaw::cmdsupport
