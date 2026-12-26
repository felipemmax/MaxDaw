#include <algorithm>
#include <cmath>
#include <filesystem>
#include <tuple>

#include "core/commands/CoreCommands.h"
#include "core/commands/Schema.h"
#include "core/model/Comments.h"
#include "core/model/ProjectJson.h"
#include "core/model/TempoMap.h"
#include "core/model/Validation.h"
#include "core/music/ClipOps.h"
#include "core/music/CommandSupport.h"
#include "core/music/Theory.h"
#include "core/notation/Notation.h"
#include "core/notation/PianoRollText.h"
#include "core/util/Files.h"
#include "core/util/Text.h"

namespace maxdaw {

namespace {

using cmdsupport::clipParam;
using cmdsupport::filterParam;
using cmdsupport::indicesParam;
using cmdsupport::requireMidiClip;
using cmdsupport::selectNotes;
using text::formatNumber;

constexpr double kEps = 1e-9;

std::string clipIdOf(const json& params) { return params.at("clip").get<std::string>(); }

// "bars 1-4" of the project for a region.
std::string barRange(const Project& project, double start, double length) {
  const int first = beatToBarPosition(project, start).bar;
  const int last = length > 0 ? beatToBarPosition(project, start + length - 1e-6).bar : first;
  return first == last ? "bar " + std::to_string(first) : "bars " + std::to_string(first) + "-" + std::to_string(last);
}

// A path inside the project directory or its media folder is stored relative to it, so
// both can be moved; anything else stays absolute, and so does a file whose relative name
// is first found at another place.
std::string storedAudioPath(Session& session, const std::string& file) {
  std::error_code ec;
  const std::filesystem::path given = std::filesystem::absolute(files::fromUtf8(file), ec).lexically_normal();
  if (session.hasDirectory()) {
    for (const auto& base : session.mediaHome().places) {
      const auto relative = std::filesystem::relative(given, base, ec);
      if (ec || !files::staysInside(files::toUtf8(relative))) continue;
      // The next export of that name replaces it (or moves it to history/): the clip gets a
      // copy that nothing touches.
      const std::string folder = text::toLower(files::toUtf8(*relative.begin()));
      if (folder == Session::kRendersDir || folder == Session::kHistoryDir) return session.storeAudio(given);
      if (std::filesystem::equivalent(session.resolvePath(files::toUtf8(relative)), given, ec)) return files::toUtf8(relative);
    }
  }
  return files::toUtf8(given);
}

notation::PrintOptions printOptions(const Project& project, const Track& track, const Clip& clip, const json& params) {
  notation::PrintOptions options;
  options.grid = notation::BarGrid::forClip(project, clip.start);
  options.drums = params.contains("drums") ? params.at("drums").get<bool>() : cmdsupport::isDrumTrack(track);
  return options;
}

std::string pianoRollText(const Project& project, const Track& track, const Clip& clip, const json& params,
                          const char* command) {
  notation::PianoRollOptions options;
  options.grid = notation::BarGrid::forClip(project, clip.start);
  options.drums = params.contains("drums") ? params.at("drums").get<bool>() : cmdsupport::isDrumTrack(track);
  // An explicit range may reach past the clip (to look at notes kept beyond its end).
  if (params.contains("bars")) {
    std::tie(options.start, options.end) = cmdsupport::clipRange(project, clip, params, command);
  } else {
    options.start = params.value("from", 0.0);
    options.end = params.contains("to") ? params.at("to").get<double>() : clip.length;
  }
  if (params.contains("step")) options.step = params.at("step").get<double>();
  options.firstBar = beatToBarPosition(project, clip.start).bar;
  if (options.end <= options.start)
    throw CommandError(errc::invalid, "The range to show is empty: from " + formatNumber(options.start) + " to " +
                                          formatNumber(options.end),
                       "from and to are clip-relative beats with from < to.");
  return notation::renderPianoRoll(clip.notes, options);
}

bool hasRange(const json& params) { return params.contains("from") || params.contains("to") || params.contains("bars"); }

// clip.get --format json for part of a clip: the events in [from, to), at their clip
// beats, with "indices" giving each note's position in the whole clip.
json clipJsonRange(const Clip& clip, double from, double to) {
  json result = json(clipToJson(clip, true));
  const auto inside = [&](double beat) { return beat >= from - kEps && beat < to - kEps; };
  json notes = json::array();
  json indices = json::array();
  for (std::size_t i = 0; i < clip.notes.size(); ++i) {
    if (!inside(clip.notes[i].start)) continue;
    notes.push_back(result["notes"][i]);
    indices.push_back(i);
  }
  result["notes"] = notes;
  result["indices"] = indices;
  for (const char* key : {"cc", "bend"}) {
    if (!result.contains(key) || !result[key].is_array()) continue;
    json kept = json::array();
    for (const auto& event : result[key])
      if (event.is_array() && !event.empty() && event[0].is_number() && inside(event[0].get<double>())) kept.push_back(event);
    result[key] = kept;
  }
  result["from"] = from;
  result["to"] = to;
  return result;
}

std::string clipHeadline(const Project& project, const Track& track, const Clip& clip) {
  std::string out = clip.id + " \"" + clip.name + "\" on " + track.id + " @" + formatNumber(clip.start, 4) + " len " +
                    formatNumber(clip.length, 4) + " (" + barRange(project, clip.start, clip.length) + ")";
  if (clip.type == ClipType::Midi) {
    out += ", " + std::to_string(clip.notes.size()) + " notes";
    if (!clip.cc.empty()) out += ", " + std::to_string(clip.cc.size()) + " cc";
    if (!clip.bend.empty()) out += ", " + std::to_string(clip.bend.size()) + " bend";
  } else {
    out += ", audio " + clip.file;
  }
  return out;
}

// Open comments about this clip: anchored to it, or to its track / the project with
// a time that overlaps it. The agent reading a clip sees what is asked of it.
std::vector<const Comment*> commentsOnClip(const Project& project, const Track& track, const Clip& clip) {
  std::vector<const Comment*> out;
  for (const Comment* comment : comments::sorted(project)) {
    if (!comment->isOpen() || comments::isOrphaned(project, *comment)) continue;
    const CommentAnchor& anchor = comment->anchor;
    bool concerns = anchor.clip == clip.id;
    if (anchor.clip.empty() && (anchor.track.empty() || anchor.track == track.id))
      concerns = comments::extent(project, *comment) && comments::overlaps(project, *comment, clip.start, clip.end());
    if (concerns) out.push_back(comment);
  }
  return out;
}

json clipCommentsJson(const Project& project, const Track& track, const Clip& clip) {
  json rows = json::array();
  for (const Comment* comment : commentsOnClip(project, track, clip)) {
    json row = {{"id", comment->id}, {"where", comments::localLabel(project, *comment)}};
    if (const auto range = comments::extent(project, *comment)) {
      row["beats"] = range->second > range->first ? json::array({range->first, range->second}) : json::array({range->first});
    }
    row["assignee"] = comment->assignee;
    row["text"] = comments::truncate(comment->text, 100);
    rows.push_back(std::move(row));
  }
  return rows;
}

// --- clip.add / remove / list / get / show ---------------------------------------

json clipAdd(CommandContext& context, const json& params) {
  Project& project = context.edit();
  Track& track = project.requireTrack(params.at("track").get<std::string>());
  const bool audio = params.at("type").get<std::string>() == "audio";

  std::vector<std::string> warnings;
  Clip clip;
  clip.type = audio ? ClipType::Audio : ClipType::Midi;
  clip.start = params.at("start").get<double>();
  clip.name = params.value("name", track.name);
  const double oneBar = timeSigAt(project, clip.start).barLength();

  if (audio) {
    if (params.contains("notes"))
      throw CommandError(errc::invalid, "clip.add: an audio clip cannot have notes", "Use --type midi for notes.");
    if (!params.contains("file"))
      throw CommandError(errc::invalid, "clip.add: an audio clip needs 'file'",
                         "Pass --file <wav/flac>. audio.import also copies the file into the project and "
                         "measures its length.");
    if (!params.contains("length"))
      throw CommandError(errc::invalid, "clip.add: an audio clip needs 'length' in beats",
                         "audio.import works the length out from the file; clip.add does not read audio.");
    const std::string file = params.at("file").get<std::string>();
    std::error_code ec;
    if (!std::filesystem::is_regular_file(files::fromUtf8(file), ec))
      throw CommandError(errc::notFound, "clip.add: audio file not found: " + file, "Check the path.");
    clip.file = storedAudioPath(context.session(), file);
    clip.length = params.at("length").get<double>();
  } else {
    if (params.contains("file"))
      throw CommandError(errc::invalid, "clip.add: 'file' is for audio clips", "Add --type audio, or use midi.import for a .mid file.");
    double contentEnd = 0;
    if (params.contains("notes")) {
      notation::ParseOptions options;
      options.grid = notation::BarGrid::forClip(project, clip.start);
      notation::ParseResult parsed = notation::parse(params.at("notes").get<std::string>(), options);
      clip.notes = std::move(parsed.notes);
      contentEnd = parsed.end;
      warnings = std::move(parsed.warnings);
    }
    clip.length = params.contains("length") ? params.at("length").get<double>() : oneBar;
    if (contentEnd > clip.length + kEps) clip.length = cmdsupport::barCeil(project, clip, contentEnd);
  }

  clip.id = project.allocId(idPrefix::clip);
  json result = {{"id", clip.id}, {"track", track.id}, {"start", clip.start}, {"length", clip.length}};
  if (!audio) result["noteCount"] = clip.notes.size();
  if (!warnings.empty()) result["warnings"] = warnings;
  track.clips.push_back(std::move(clip));
  return result;
}

json clipRemove(CommandContext& context, const json& params) {
  Project& project = context.edit();
  const ClipRef ref = project.requireClip(clipIdOf(params));
  const json result = {{"removed", ref.clip->id}, {"track", ref.track->id}};
  auto& clips = ref.track->clips;
  clips.erase(clips.begin() + (ref.clip - clips.data()));
  return result;
}

json clipList(CommandContext& context, const json& params) {
  const Project& project = context.project();
  json clips = json::array();
  const auto addTrack = [&](const Track& track) {
    std::vector<const Clip*> sorted;
    for (const auto& clip : track.clips) sorted.push_back(&clip);
    std::stable_sort(sorted.begin(), sorted.end(), [](const Clip* a, const Clip* b) { return a->start < b->start; });
    for (const Clip* clip : sorted) clips.push_back(cmdsupport::clipSummary(track, *clip));
  };
  if (params.contains("track")) {
    addTrack(project.requireTrack(params.at("track").get<std::string>()));
  } else {
    for (const auto& track : project.tracks) addTrack(track);
  }
  return json{{"clips", clips}};
}

json clipGet(CommandContext& context, const json& params) {
  const Project& project = context.project();
  const ConstClipRef ref = project.requireClip(clipIdOf(params));
  const Clip& clip = *ref.clip;
  const std::string format = params.at("format").get<std::string>();

  const json remarks = clipCommentsJson(project, *ref.track, clip);
  json result;
  if (clip.type == ClipType::Audio) {
    result = json(clipToJson(clip, true));
    result["track"] = ref.track->id;
  } else if (format == "json") {
    if (hasRange(params)) {
      const auto [from, to] = cmdsupport::clipRange(project, clip, params, "clip.get");
      result = clipJsonRange(clip, from, to);
    } else {
      result = json(clipToJson(clip, true));
    }
    result["track"] = ref.track->id;
  } else if (format == "pianoroll") {
    result = json{{"id", clip.id}, {"text", pianoRollText(project, *ref.track, clip, params, "clip.get")}};
  } else if (hasRange(params)) {
    const auto [from, to] = cmdsupport::clipRange(project, clip, params, "clip.get");
    std::size_t budget = clip.notes.size() + 1;
    result = cmdsupport::notesWindow(project, *ref.track, clip, from, to, std::nullopt, std::nullopt, budget);
    result["id"] = clip.id;
    result.erase("clip");
    result["length"] = clip.length;
  } else {
    result = {{"id", clip.id},       {"track", ref.track->id}, {"name", clip.name},
              {"start", clip.start}, {"length", clip.length},  {"noteCount", clip.notes.size()},
              {"notes", notation::print(clip.notes, printOptions(project, *ref.track, clip, params))}};
    if (!clip.cc.empty()) result["cc"] = clip.cc.size();
    if (!clip.bend.empty()) result["bend"] = clip.bend.size();
  }
  if (!remarks.empty()) result["comments"] = remarks;
  return result;
}

json clipShow(CommandContext& context, const json& params) {
  const Project& project = context.project();
  const ConstClipRef ref = project.requireClip(clipIdOf(params));
  const Clip& clip = *ref.clip;
  std::string text = clipHeadline(project, *ref.track, clip) + "\n";
  if (clip.type == ClipType::Midi) {
    if (params.at("format").get<std::string>() == "notation") {
      std::string notes;
      if (hasRange(params)) {
        const auto [from, to] = cmdsupport::clipRange(project, clip, params, "clip.show");
        std::size_t budget = clip.notes.size() + 1;
        const json window = cmdsupport::notesWindow(project, *ref.track, clip, from, to, std::nullopt, std::nullopt, budget);
        text += "from clip beat " + formatNumber(from) + " (" + comments::positionText(project, clip.start + from, std::nullopt) +
                ", write back with --at " + formatNumber(from) + "), note indices " + window["indices"].dump() + ":\n";
        notes = window["notes"].get<std::string>();
        if (window.contains("held")) notes += (notes.empty() ? "" : "\n") + std::string("held from before: ") + window["held"].dump();
      } else {
        notes = notation::print(clip.notes, printOptions(project, *ref.track, clip, params));
      }
      text += notes.empty() ? "(no notes)\n" : notes + "\n";
    } else {
      text += pianoRollText(project, *ref.track, clip, params, "clip.show");
    }
  }
  for (const Comment* comment : commentsOnClip(project, *ref.track, clip)) {
    if (!text.empty() && text.back() != '\n') text += '\n';
    text += comments::outlineLine(project, *comment, true) + "\n";
  }
  return json{{"text", text}};
}

// --- clip.set / duplicate / split ---------------------------------------------------

json clipSet(CommandContext& context, const json& params) {
  Project& project = context.edit();
  const ClipRef ref = project.requireClip(clipIdOf(params));
  Clip& clip = *ref.clip;
  json applied = json::object();

  if (const auto it = params.find("name"); it != params.end()) applied["name"] = clip.name = it->get<std::string>();
  if (const auto it = params.find("start"); it != params.end()) applied["start"] = clip.start = it->get<double>();
  if (const auto it = params.find("length"); it != params.end()) applied["length"] = clip.length = it->get<double>();

  for (const char* key : {"gainDb", "fadeIn", "fadeOut", "offsetSec"}) {
    const auto it = params.find(key);
    if (it == params.end()) continue;
    if (clip.type != ClipType::Audio)
      throw CommandError(errc::invalid, std::string("clip.set: '") + key + "' applies to audio clips; " + clip.id + " is a MIDI clip",
                         "For MIDI loudness use clip.velocity or the track volume (track.set --volumeDb).");
    const double value = it->get<double>();
    if (std::string_view(key) == "gainDb") clip.gainDb = value;
    else if (std::string_view(key) == "fadeIn") clip.fadeIn = value;
    else if (std::string_view(key) == "fadeOut") clip.fadeOut = value;
    else clip.offsetSec = value;
    applied[key] = value;
  }

  std::string trackId = ref.track->id;
  if (const auto it = params.find("track"); it != params.end()) {
    const std::string target = it->get<std::string>();
    Track& destination = project.requireTrack(target);
    if (target != trackId) {
      Clip moving = std::move(clip);
      auto& clips = ref.track->clips;
      clips.erase(clips.begin() + (ref.clip - clips.data()));
      destination.clips.push_back(std::move(moving));
      trackId = target;
    }
    applied["track"] = target;
  }

  if (applied.empty())
    throw CommandError(errc::invalid, "clip.set: nothing to change",
                       "Pass at least one of: name, start, length, track, gainDb, fadeIn, fadeOut, offsetSec.");
  applied["id"] = clipIdOf(params);
  return applied;
}

json clipDuplicate(CommandContext& context, const json& params) {
  Project& project = context.edit();
  const ClipRef ref = project.requireClip(clipIdOf(params));
  const Clip source = *ref.clip;  // copy: the vectors below may reallocate
  const std::string trackId = params.value("track", ref.track->id);
  project.requireTrack(trackId);

  const int count = params.at("count").get<int>();
  const double first = params.contains("start") ? params.at("start").get<double>() : source.end();
  json ids = json::array();
  for (int i = 0; i < count; ++i) {
    Clip copy = source;
    copy.id = project.allocId(idPrefix::clip);
    copy.start = first + i * source.length;
    ids.push_back(copy.id);
    project.requireTrack(trackId).clips.push_back(std::move(copy));
  }
  return json{{"ids", ids}, {"track", trackId}, {"start", first}, {"end", first + count * source.length}};
}

json clipSplit(CommandContext& context, const json& params) {
  Project& project = context.edit();
  const ClipRef ref = project.requireClip(clipIdOf(params));
  Clip& clip = *ref.clip;
  const double at = params.at("at").get<double>();
  if (!(at > clip.start + kEps && at < clip.end() - kEps))
    throw CommandError(errc::invalid,
                       "clip.split: beat " + formatNumber(at) + " is not inside clip " + clip.id + " (" +
                           formatNumber(clip.start) + ".." + formatNumber(clip.end()) + ")",
                       "'at' is a project beat strictly between the clip's start and end.");

  const double seconds = beatsToSeconds(project, at) - beatsToSeconds(project, clip.start);
  Clip right = clipops::split(clip, at - clip.start, seconds);
  right.id = project.allocId(idPrefix::clip);
  json result = {{"ids", json::array({clip.id, right.id})}, {"at", at}, {"track", ref.track->id}};

  // Comments from the cut on go with the right part (rebased to its start); a range
  // that starts before the cut stays on the left one.
  const double cut = at - clip.start;
  json moved = json::array();
  for (auto& comment : project.comments) {
    CommentAnchor& anchor = comment.anchor;
    if (anchor.clip != clip.id || !anchor.start || *anchor.start < cut - kEps) continue;
    anchor.clip = right.id;
    *anchor.start -= cut;
    if (anchor.end) *anchor.end -= cut;
    moved.push_back(comment.id);
  }
  if (!moved.empty()) result["movedComments"] = moved;
  // Insert right after the left part; `clip` is not used past this point.
  auto& clips = ref.track->clips;
  clips.insert(clips.begin() + (ref.clip - clips.data()) + 1, std::move(right));
  return result;
}

// --- clip.write ------------------------------------------------------------------------

json clipWrite(CommandContext& context, const json& params) {
  Project& project = context.edit();
  const std::string mode = params.at("mode").get<std::string>();
  const bool hasClip = params.contains("clip");
  bool created = false;
  Track* track = nullptr;
  Clip* clip = nullptr;

  if (hasClip) {
    for (const char* key : {"track", "start", "name"})
      if (params.contains(key))
        throw CommandError(errc::invalid, std::string("clip.write: '") + key + "' is only for creating a clip, but 'clip' names an existing one",
                           "Drop it, or use clip.set to rename or move the clip.");
    const ClipRef ref = requireMidiClip(project, clipIdOf(params), "clip.write");
    track = ref.track;
    clip = ref.clip;
  } else {
    if (!params.contains("track"))
      throw CommandError(errc::invalid, "clip.write: pass 'clip' (write into an existing clip) or 'track' (create one)",
                         "Example: clip.write --track t1 --start 0 --notes \"C4:q E4 G4\". track.list shows the track ids.");
    track = &project.requireTrack(params.at("track").get<std::string>());
    Clip fresh;
    fresh.start = params.value("start", 0.0);
    fresh.name = params.value("name", track->name);
    fresh.length = timeSigAt(project, fresh.start).barLength();
    fresh.id = project.allocId(idPrefix::clip);
    track->clips.push_back(std::move(fresh));
    clip = &track->clips.back();
    created = true;
  }

  double offset = 0;
  if (mode == "append") {
    if (params.contains("at"))
      throw CommandError(errc::invalid, "clip.write: 'at' cannot be combined with mode append",
                         "append continues at the bar line after the last note; use mode merge with 'at' to choose the beat.");
    // After the last note that plays: notes a shortened clip hides do not count.
    double lastEnd = 0;
    for (const auto& note : clip->notes)
      if (note.start < clip->length - kEps) lastEnd = std::max(lastEnd, note.start + note.length);
    offset = cmdsupport::barCeil(project, *clip, lastEnd);
  } else {
    offset = params.value("at", 0.0);
  }

  notation::ParseOptions options;
  options.grid = notation::BarGrid::forClip(project, clip->start + offset);
  notation::ParseResult parsed = notation::parse(params.at("notes").get<std::string>(), options);

  if (mode == "replace") clip->notes.clear();
  for (Note note : parsed.notes) {
    note.start = notation::snapBeat(note.start + offset);
    clip->notes.push_back(note);
  }
  clipops::sortNotes(clip->notes);

  if (const auto it = params.find("length"); it != params.end()) clip->length = it->get<double>();
  // Only what this call wrote can make the clip longer (see cmdsupport::growToFit).
  cmdsupport::growToFit(project, *clip, offset + parsed.end);

  json result = {{"clip", clip->id}, {"noteCount", clip->notes.size()}, {"length", clip->length}, {"written", parsed.notes.size()}};
  if (created) {
    result["created"] = true;
    result["track"] = track->id;
    result["start"] = clip->start;
  }
  if (offset != 0) result["at"] = offset;
  if (!parsed.warnings.empty()) result["warnings"] = parsed.warnings;
  return result;
}

// --- note transforms ---------------------------------------------------------------------

double gridFromParam(const json& value) {
  if (value.is_number()) {
    const double grid = value.get<double>();
    if (!(grid > 0) || !std::isfinite(grid))
      throw CommandError(errc::invalid, "clip.quantize: grid must be greater than 0",
                         "grid is in beats: 0.25 (or \"s\") is a sixteenth note, 0.5 (\"e\") an eighth.");
    return grid;
  }
  if (value.is_string()) {
    const std::string text = value.get<std::string>();
    // "1/16" reads as a sixteenth note to a musician but would be 1/16 of a BEAT here.
    if (text.find('/') != std::string::npos)
      throw CommandError(errc::invalid, "clip.quantize: grid '" + text + "' is ambiguous",
                         "grid is in beats (quarter notes), not a fraction of a bar: a sixteenth note is 0.25 or \"s\", "
                         "an eighth 0.5 or \"e\", a triplet eighth \"e3\".");
    return notation::parseDuration(text);
  }
  throw CommandError(errc::invalid, "clip.quantize: grid must be a number of beats or a duration name",
                     "Examples: --grid 0.25, --grid s, --grid e3.");
}

json clipQuantize(CommandContext& context, const json& params) {
  Project& project = context.edit();
  Clip& clip = *requireMidiClip(project, clipIdOf(params), "clip.quantize").clip;
  clipops::QuantizeOptions options;
  options.grid = gridFromParam(params.at("grid"));
  options.strength = params.at("strength").get<double>();
  options.swing = params.at("swing").get<double>();
  options.lengths = params.at("lengths").get<bool>();
  const auto selection = selectNotes(clip, params, "clip.quantize", true);
  const clipops::QuantizeResult result = clipops::quantize(clip.notes, selection, options);
  return json{{"clip", clip.id}, {"grid", options.grid}, {"selected", selection.size()}, {"changed", result.changed},
              {"maxShift", result.maxShift}};
}

json clipTranspose(CommandContext& context, const json& params) {
  Project& project = context.edit();
  Clip& clip = *requireMidiClip(project, clipIdOf(params), "clip.transpose").clip;
  const int semitones = params.at("semitones").get<int>();
  const auto selection = selectNotes(clip, params, "clip.transpose", true);
  int lowest = 127, highest = 0;
  for (const std::size_t index : selection) {
    const int pitch = clip.notes[index].pitch + semitones;
    lowest = std::min(lowest, pitch);
    highest = std::max(highest, pitch);
  }
  if (!selection.empty() && (lowest < 0 || highest > 127))
    throw CommandError(errc::invalid,
                       "clip.transpose: moving by " + std::to_string(semitones) + " semitones would take notes out of the MIDI range (result " +
                           std::to_string(lowest) + ".." + std::to_string(highest) + ", allowed 0..127)",
                       "Use a smaller interval, or limit the notes with 'filter'.");
  for (const std::size_t index : selection) clip.notes[index].pitch += semitones;
  json result = {{"clip", clip.id}, {"changed", semitones == 0 ? std::size_t{0} : selection.size()}};
  if (!selection.empty()) {
    result["lowest"] = music::noteName(lowest);
    result["highest"] = music::noteName(highest);
  }
  return result;
}

json clipHumanize(CommandContext& context, const json& params) {
  Project& project = context.edit();
  Clip& clip = *requireMidiClip(project, clipIdOf(params), "clip.humanize").clip;
  clipops::HumanizeOptions options;
  options.timing = params.at("timing").get<double>();
  options.velocity = params.at("velocity").get<int>();
  options.seed = static_cast<std::uint64_t>(params.at("seed").get<long long>());
  const auto selection = selectNotes(clip, params, "clip.humanize", true);
  const int changed = clipops::humanize(clip.notes, selection, options);
  return json{{"clip", clip.id}, {"selected", selection.size()}, {"changed", changed}, {"seed", params.at("seed")}};
}

json clipVelocity(CommandContext& context, const json& params) {
  Project& project = context.edit();
  Clip& clip = *requireMidiClip(project, clipIdOf(params), "clip.velocity").clip;
  if (!params.contains("scale") && !params.contains("offset") && !params.contains("set"))
    throw CommandError(errc::invalid, "clip.velocity: nothing to change",
                       "Pass 'set' (a fixed velocity), or 'scale' and/or 'offset' (new = old * scale + offset).");
  if (params.contains("set") && (params.contains("scale") || params.contains("offset")))
    throw CommandError(errc::invalid, "clip.velocity: 'set' cannot be combined with 'scale' or 'offset'",
                       "Use either a fixed velocity or a scale/offset.");
  const auto selection = selectNotes(clip, params, "clip.velocity", true);
  const double scale = params.value("scale", 1.0);
  const double offset = params.value("offset", 0.0);
  int changed = 0, lowest = 127, highest = 1;
  for (const std::size_t index : selection) {
    Note& note = clip.notes[index];
    const int before = note.velocity;
    const double wanted = params.contains("set") ? params.at("set").get<double>() : before * scale + offset;
    note.velocity = std::clamp(static_cast<int>(std::lround(wanted)), 1, 127);
    if (note.velocity != before) ++changed;
    lowest = std::min(lowest, note.velocity);
    highest = std::max(highest, note.velocity);
  }
  json result = {{"clip", clip.id}, {"selected", selection.size()}, {"changed", changed}};
  if (!selection.empty()) {
    result["min"] = lowest;
    result["max"] = highest;
  }
  return result;
}

// --- controllers and pitch bend -------------------------------------------------------------

json clipCc(CommandContext& context, const json& params) {
  Project& project = context.edit();
  Clip& clip = *requireMidiClip(project, clipIdOf(params), "clip.cc").clip;
  const bool replace = params.at("mode").get<std::string>() == "replace";
  const auto rows = cmdsupport::numberRows(params.at("events"), 3, 3, "clip.cc", "events", "[beat, controller, value]");

  std::vector<CcEvent> incoming;
  for (const auto& row : rows) {
    const bool ok = row[0] >= 0 && row[1] == std::floor(row[1]) && row[1] >= 0 && row[1] <= 127 &&
                    row[2] == std::floor(row[2]) && row[2] >= 0 && row[2] <= 127;
    if (!ok)
      throw CommandError(errc::invalid,
                         "clip.cc: event [" + formatNumber(row[0]) + ", " + formatNumber(row[1]) + ", " + formatNumber(row[2]) + "] is out of range",
                         "Each event is [beat >= 0 (clip-relative), controller 0..127, value 0..127], e.g. [0, 64, 127] presses the sustain pedal.");
    incoming.push_back(CcEvent{row[0], static_cast<int>(row[1]), static_cast<int>(row[2])});
  }

  const auto controllerIt = params.find("controller");
  const auto affected = [&](int controller) {
    if (controllerIt != params.end()) return controller == controllerIt->get<int>();
    if (incoming.empty()) return true;
    return std::any_of(incoming.begin(), incoming.end(), [&](const CcEvent& e) { return e.controller == controller; });
  };
  if (controllerIt != params.end())
    for (const auto& event : incoming)
      if (event.controller != controllerIt->get<int>())
        throw CommandError(errc::invalid, "clip.cc: an event is for controller " + std::to_string(event.controller) +
                                              " but 'controller' is " + std::to_string(controllerIt->get<int>()),
                           "Drop 'controller' to write several controllers at once.");

  const std::size_t before = clip.cc.size();
  if (replace) {
    clip.cc.erase(std::remove_if(clip.cc.begin(), clip.cc.end(), [&](const CcEvent& e) { return affected(e.controller); }),
                  clip.cc.end());
  } else {
    // A new event takes the place of one at the same beat for the same controller.
    clip.cc.erase(std::remove_if(clip.cc.begin(), clip.cc.end(),
                                 [&](const CcEvent& old) {
                                   return std::any_of(incoming.begin(), incoming.end(), [&](const CcEvent& e) {
                                     return e.controller == old.controller && std::fabs(e.beat - old.beat) < kEps;
                                   });
                                 }),
                  clip.cc.end());
  }
  const std::size_t removed = before - clip.cc.size();
  clip.cc.insert(clip.cc.end(), incoming.begin(), incoming.end());
  std::stable_sort(clip.cc.begin(), clip.cc.end(), [](const CcEvent& a, const CcEvent& b) { return a.beat < b.beat; });
  double writtenEnd = 0;
  for (const auto& event : incoming) writtenEnd = std::max(writtenEnd, event.beat);
  cmdsupport::growToFit(project, clip, writtenEnd);
  return json{{"clip", clip.id}, {"added", incoming.size()}, {"removed", removed}, {"cc", clip.cc.size()}};
}

json clipBend(CommandContext& context, const json& params) {
  Project& project = context.edit();
  Clip& clip = *requireMidiClip(project, clipIdOf(params), "clip.bend").clip;
  const bool replace = params.at("mode").get<std::string>() == "replace";
  const auto rows = cmdsupport::numberRows(params.at("events"), 2, 2, "clip.bend", "events", "[beat, value]");

  std::vector<BendEvent> incoming;
  for (const auto& row : rows) {
    if (!(row[0] >= 0 && row[1] == std::floor(row[1]) && row[1] >= -8192 && row[1] <= 8191))
      throw CommandError(errc::invalid, "clip.bend: event [" + formatNumber(row[0]) + ", " + formatNumber(row[1]) + "] is out of range",
                         "Each event is [beat >= 0 (clip-relative), value -8192..8191]; 0 is no bend and the "
                         "range in semitones is set on the instrument (usually +/-2).");
    incoming.push_back(BendEvent{row[0], static_cast<int>(row[1])});
  }
  const std::size_t before = clip.bend.size();
  if (replace) {
    clip.bend.clear();
  } else {
    clip.bend.erase(std::remove_if(clip.bend.begin(), clip.bend.end(),
                                   [&](const BendEvent& old) {
                                     return std::any_of(incoming.begin(), incoming.end(), [&](const BendEvent& e) {
                                       return std::fabs(e.beat - old.beat) < kEps;
                                     });
                                   }),
                    clip.bend.end());
  }
  const std::size_t removed = before - clip.bend.size();
  clip.bend.insert(clip.bend.end(), incoming.begin(), incoming.end());
  std::stable_sort(clip.bend.begin(), clip.bend.end(), [](const BendEvent& a, const BendEvent& b) { return a.beat < b.beat; });
  double writtenEnd = 0;
  for (const auto& event : incoming) writtenEnd = std::max(writtenEnd, event.beat);
  cmdsupport::growToFit(project, clip, writtenEnd);
  return json{{"clip", clip.id}, {"added", incoming.size()}, {"removed", removed}, {"bend", clip.bend.size()}};
}

}  // namespace

void registerClipCommands(CommandRegistry& registry) {
  const auto drumsParam = [] {
    return schema::boolean("drums", "Show pitches as GM drum names (default: on when the track plays a drum kit)");
  };
  const auto rollParams = [] {
    return std::vector<schema::Param>{
        schema::num("from", "First clip beat shown (default 0)").min(0),
        schema::num("to", "Clip beat where the range ends, exclusive (default: the clip length)").moreThan(0),
        schema::any("bars", "Project bars instead of from/to: \"12-13\" or \"12\""),
        schema::num("step", "Piano roll: beats per column (default 0.25, coarser for long ranges)").moreThan(0)};
  };

  {
    CommandSpec spec;
    spec.name = "clip.add";
    spec.summary = "Add a MIDI clip (optionally with notes) or an audio clip to a track";
    spec.details =
        "Clips may overlap on a track. A MIDI clip without 'length' is one bar long, or as long as its notes "
        "rounded up to a bar line. 'notes' uses the notation described under clip.write. An audio clip needs "
        "'file' and 'length'; audio.import is the easier way to bring audio in.";
    spec.params = schema::object({
        schema::str("track", "Track id, e.g. t1").required(),
        schema::str("type", "Kind of clip").oneOf({"midi", "audio"}).def("midi"),
        schema::num("start", "Project beat where the clip starts").min(0).def(0),
        schema::num("length", "Length in beats").moreThan(0),
        schema::str("name", "Display name (default: the track name)"),
        schema::str("notes", "MIDI only: notes in notation, e.g. 'C4:q E4 G4 [C4 E4 G4]:h'"),
        schema::path("file", "Audio only: the audio file; an export of this project is copied to its audio/"),
    });
    spec.mutates = true;
    spec.examples = {"maxdaw clip.add --track t1 --start 0 --length 16 --name Verse",
                     "maxdaw clip.add --track t1 --start 16 --notes \"C4:q E4 G4 [C4 E4 G4]:h\""};
    registry.add(std::move(spec), clipAdd);
  }
  {
    CommandSpec spec;
    spec.name = "clip.remove";
    spec.summary = "Remove a clip";
    spec.params = schema::object({clipParam()});
    spec.mutates = true;
    spec.examples = {"maxdaw clip.remove --clip c3"};
    registry.add(std::move(spec), clipRemove);
  }
  {
    CommandSpec spec;
    spec.name = "clip.list";
    spec.summary = "List clips (all, or of one track): id, track, type, name, start, length";
    spec.params = schema::object({schema::str("track", "Only the clips of this track")});
    spec.examples = {"maxdaw clip.list", "maxdaw clip.list --track t1"};
    registry.add(std::move(spec), clipList);
  }
  {
    CommandSpec spec;
    spec.name = "clip.get";
    spec.summary = "Read a clip as notation (default), JSON events or an ASCII piano roll";
    spec.details =
        "notation: {id, track, name, start, length, noteCount, notes} where 'notes' is text that clip.write "
        "accepts back unchanged (voices on separate lines, each starting with @beat). json: the stored clip, "
        "notes as [start, dur, pitch, vel] with clip-relative beats; the position of a note in that array is "
        "its index for note.* commands. pianoroll: {text}.\n"
        "A range (from/to in clip beats, or bars in project bars) limits every format to the notes that start "
        "in it. notation then gives {id, track, name, start, length, at, to, noteCount, notes, indices, held?}: "
        "'notes' is written from 'at' (clip.write --clip <id> --mode merge --at <at> takes it back) and "
        "'indices' are the notes' positions in the whole clip (note.remove --indices); held lists notes started "
        "earlier that still sound at 'at'. json keeps clip-relative beats and adds 'indices', from, to (cc and "
        "bend events are cut to the range too).\n"
        "Open comments about the clip (anchored to it, or to its track or the project at a time inside it) "
        "come as 'comments': [{id, where, beats, assignee, text}]; comment.get <id> has the full request.";
    std::vector<schema::Param> params = {
        clipParam(), schema::str("format", "Output format").oneOf({"notation", "json", "pianoroll"}).def("notation"),
        drumsParam()};
    for (auto& param : rollParams()) params.push_back(param);
    spec.params = schema::object({params[0], params[1], params[2], params[3], params[4], params[5], params[6]});
    spec.examples = {"maxdaw clip.get --clip c3", "maxdaw clip.get --clip c3 --format json",
                     "maxdaw clip.get --clip c3 --bars 12-13", "maxdaw clip.get --clip c3 --format json --from 8 --to 12"};
    registry.add(std::move(spec), clipGet);
  }
  {
    CommandSpec spec;
    spec.name = "clip.show";
    spec.summary = "Human/agent-readable picture of a clip: ASCII piano roll or notation text";
    spec.details =
        "Returns {text}: one headline (id, name, track, position, bars, counts) followed by the piano roll "
        "(one row per pitch used, highest first; one column per grid step; '|' at bar lines; O = note start, "
        "- = sustain) or by the notation, then one '! <id> ...' line per open comment about the clip. from/to "
        "(clip beats) or bars (project bars, \"12-13\") limit it to a stretch; the notation of a stretch says "
        "the --at that writes it back. Use --text on the CLI to print it plainly.";
    std::vector<schema::Param> params = {
        clipParam(), schema::str("format", "What to draw").oneOf({"pianoroll", "notation"}).def("pianoroll"), drumsParam()};
    for (auto& param : rollParams()) params.push_back(param);
    spec.params = schema::object({params[0], params[1], params[2], params[3], params[4], params[5], params[6]});
    spec.examples = {"maxdaw clip.show --clip c3 --text", "maxdaw clip.show --clip c3 --format notation --text",
                     "maxdaw clip.show --clip c3 --bars 12-13 --text",
                     "maxdaw clip.show --clip c3 --from 0 --to 8 --step 0.5 --text"};
    registry.add(std::move(spec), clipShow);
  }
  {
    CommandSpec spec;
    spec.name = "clip.set";
    spec.summary = "Rename, move, resize a clip, move it to another track, or set audio gain/fades";
    spec.details =
        "Only the params you pass are changed. Shortening a MIDI clip keeps the notes past the new end (they "
        "are not played) so lengthening it again brings them back. gainDb, fadeIn, fadeOut (beats) and "
        "offsetSec (where in the file the clip starts) apply to audio clips.";
    spec.params = schema::object({
        clipParam(),
        schema::str("name", "Display name"),
        schema::num("start", "Project beat where the clip starts").min(0),
        schema::num("length", "Length in beats").moreThan(0),
        schema::str("track", "Move the clip to this track"),
        schema::num("gainDb", "Audio: clip gain in dB").min(limits::minVolumeDb).max(limits::maxVolumeDb),
        schema::num("fadeIn", "Audio: fade-in length in beats").min(0),
        schema::num("fadeOut", "Audio: fade-out length in beats").min(0),
        schema::num("offsetSec", "Audio: seconds into the file where the clip starts").min(0),
    });
    spec.mutates = true;
    spec.examples = {"maxdaw clip.set --clip c3 --start 16", "maxdaw clip.set --clip c3 --track t2 --name Chorus"};
    registry.add(std::move(spec), clipSet);
  }
  {
    CommandSpec spec;
    spec.name = "clip.duplicate";
    spec.summary = "Copy a clip, by default right after itself; 'count' makes back-to-back repeats";
    spec.params = schema::object({
        clipParam(),
        schema::num("start", "Project beat of the first copy (default: the end of the source)").min(0),
        schema::str("track", "Put the copies on this track (default: the same track)"),
        schema::integer("count", "Number of copies, placed one after another").min(1).max(1000).def(1),
    });
    spec.mutates = true;
    spec.examples = {"maxdaw clip.duplicate --clip c3 --count 3", "maxdaw clip.duplicate --clip c3 --start 32 --track t2"};
    registry.add(std::move(spec), clipDuplicate);
  }
  {
    CommandSpec spec;
    spec.name = "clip.split";
    spec.summary = "Cut a clip in two at a project beat";
    spec.details =
        "Returns ids [left, right]; the left part keeps the original id. A note sounding across the cut is cut "
        "in two, and the right part starts with the controller and pitch-bend values in force at the cut. An "
        "audio clip's right part continues in the file where the left one stops. Comments on the clip from the "
        "cut on move to the right part (listed in movedComments).";
    spec.params = schema::object({clipParam(), schema::num("at", "Project beat of the cut, strictly inside the clip").required().min(0)});
    spec.mutates = true;
    spec.examples = {"maxdaw clip.split --clip c3 --at 8"};
    registry.add(std::move(spec), clipSplit);
  }
  {
    CommandSpec spec;
    spec.name = "clip.write";
    spec.summary = "Write notes in notation into a MIDI clip (create, replace, merge or append)";
    spec.details = std::string(
                       "Target: 'clip' writes into an existing MIDI clip; without it, 'track' (+ 'start', default 0) "
                       "creates a new clip. Modes: replace (default) discards the clip's notes first; merge adds to "
                       "them; append continues at the first bar line at or after the end of the last note that plays "
                       "(notes past the end of a shortened clip do not count). 'at' is "
                       "the clip beat where the notation's beat 0 goes (replace and merge): @N positions count from "
                       "'at' (@0 = at), while '|' bar checks follow the project's bar lines, so with an 'at' that "
                       "is not on a bar line the first '|' comes at the next project bar line, not a whole bar after "
                       "'at'. Text read with clip.get --from/--bars (or comment.get) carries its own 'at' and "
                       "writes back unchanged. The clip grows to the "
                       "next bar line when the notes written reach past its end and never shrinks (notes a "
                       "shortened clip hides stay hidden); 'length' sets it "
                       "explicitly. Bar lines in the notation follow the project's time signatures at the clip's "
                       "position. Result: {clip, noteCount, length, written, warnings?}. On a notation error "
                       "nothing is changed.\n\n") +
                   notation::grammarHelp();
    spec.params = schema::object({
        schema::str("clip", "Existing MIDI clip to write into"),
        schema::str("track", "Create a new clip on this track (when 'clip' is not given)"),
        schema::num("start", "New clip: project beat where it starts (default 0)").min(0),
        schema::num("length", "Clip length in beats (default: grows to fit, rounded up to a bar)").moreThan(0),
        schema::str("name", "New clip: display name (default: the track name)"),
        schema::str("notes", "The notes in notation, e.g. 'C4:q!mf E4 G4 [C4 E4 G4]:h | r:q kick:e hh hh snare'").required(),
        schema::str("mode", "What happens to the notes already in the clip").oneOf({"replace", "merge", "append"}).def("replace"),
        schema::num("at", "Clip beat where the notation starts (default 0; not with append)").min(0),
    });
    spec.mutates = true;
    spec.examples = {"maxdaw clip.write --track t1 --start 0 --notes \"C4:q!mf E4 G4 [C4 E4 G4]:h | r:q G3:e A3 B3:h\"",
                     "maxdaw clip.write --clip c3 --mode append --notes \"(kick:e hh snare hh)*2\"",
                     "maxdaw clip.write --clip c3 --mode merge --at 8 --notes \"C2:w | G2\""};
    registry.add(std::move(spec), clipWrite);
  }
  {
    CommandSpec spec;
    spec.name = "clip.quantize";
    spec.summary = "Move note starts to a grid, with optional strength and swing";
    spec.details =
        "grid is in beats (0.25 = sixteenth) or a duration name (s, e, e3, q). strength 0..1 moves notes only "
        "part of the way. swing 0..1 delays every second grid line by swing * grid / 2: 0 is straight, 0.667 "
        "is a triplet feel, 1 a dotted feel. 'lengths' also rounds note lengths to whole grid steps. "
        "'indices' / 'filter' limit which notes are touched (default: all).";
    spec.params = schema::object({
        clipParam(),
        schema::any("grid", "Grid spacing: beats (0.25) or a duration name (\"s\", \"e\", \"e3\")").required(),
        schema::num("strength", "0 = no change, 1 = fully on the grid").min(0).max(1).def(1),
        schema::num("swing", "0 = straight, 0.667 = triplet swing, 1 = dotted").min(0).max(1).def(0),
        schema::boolean("lengths", "Also quantize note lengths").def(false),
        indicesParam(),
        filterParam(),
    });
    spec.mutates = true;
    spec.examples = {"maxdaw clip.quantize --clip c3 --grid 0.25", "maxdaw clip.quantize --clip c3 --grid e --swing 0.667 --strength 0.8"};
    registry.add(std::move(spec), clipQuantize);
  }
  {
    CommandSpec spec;
    spec.name = "clip.transpose";
    spec.summary = "Shift notes up or down by semitones";
    spec.details = "Fails without changing anything when a note would leave the MIDI range 0..127.";
    spec.params = schema::object({clipParam(),
                                  schema::integer("semitones", "Positive = up, negative = down; 12 is an octave").required().min(-127).max(127),
                                  indicesParam(), filterParam()});
    spec.mutates = true;
    spec.examples = {"maxdaw clip.transpose --clip c3 --semitones -12",
                     "maxdaw clip.transpose --clip c3 --semitones 7 --filter '{\"from\":8,\"to\":16}'"};
    registry.add(std::move(spec), clipTranspose);
  }
  {
    CommandSpec spec;
    spec.name = "clip.humanize";
    spec.summary = "Add small random timing and velocity variation (repeatable with a seed)";
    spec.details = "Each note start moves by up to 'timing' beats and each velocity by up to 'velocity', either way. "
                   "The same seed on the same notes gives the same result.";
    spec.params = schema::object({
        clipParam(),
        schema::num("timing", "Largest start offset in beats").min(0).max(4).def(0.02),
        schema::integer("velocity", "Largest velocity offset").min(0).max(126).def(8),
        schema::integer("seed", "Random seed").min(0).max(9007199254740991.0).def(0),
        indicesParam(),
        filterParam(),
    });
    spec.mutates = true;
    spec.examples = {"maxdaw clip.humanize --clip c3 --timing 0.01 --velocity 10 --seed 7"};
    registry.add(std::move(spec), clipHumanize);
  }
  {
    CommandSpec spec;
    spec.name = "clip.velocity";
    spec.summary = "Set, scale or offset note velocities";
    spec.details = "new = 'set', or old * scale + offset, clamped to 1..127. 'indices' / 'filter' limit the notes.";
    spec.params = schema::object({
        clipParam(),
        schema::num("scale", "Multiply velocities by this").min(0).max(100),
        schema::num("offset", "Add this to velocities").min(-127).max(127),
        schema::integer("set", "Fixed velocity for all selected notes").min(1).max(127),
        indicesParam(),
        filterParam(),
    });
    spec.mutates = true;
    spec.examples = {"maxdaw clip.velocity --clip c3 --scale 0.8", "maxdaw clip.velocity --clip c3 --set 100 --filter '{\"pitchMax\":47}'"};
    registry.add(std::move(spec), clipVelocity);
  }
  {
    CommandSpec spec;
    spec.name = "clip.cc";
    spec.summary = "Write MIDI controller events (sustain pedal, mod wheel, expression, ...)";
    spec.details =
        "events: [[beat, controller, value], ...] with clip-relative beats. mode replace (default) first removes "
        "the existing events of the controllers being written (of 'controller' when given; of every controller "
        "when 'events' is empty and no 'controller' is given). mode merge keeps them, replacing only events at "
        "the same beat. Common controllers: 1 mod wheel, 7 volume, 10 pan, 11 expression, 64 sustain pedal.";
    spec.params = schema::object({
        clipParam(),
        schema::array("events", "[[beat, controller, value], ...]").required(),
        schema::str("mode", "replace or merge").oneOf({"replace", "merge"}).def("replace"),
        schema::integer("controller", "Limit the write (or the clearing) to this controller").min(0).max(127),
    });
    spec.mutates = true;
    spec.examples = {"maxdaw clip.cc --clip c3 --events '[[0,64,127],[3.75,64,0]]'",
                     "maxdaw clip.cc --clip c3 --events '[]' --controller 64"};
    registry.add(std::move(spec), clipCc);
  }
  {
    CommandSpec spec;
    spec.name = "clip.bend";
    spec.summary = "Write pitch-bend events";
    spec.details = "events: [[beat, value], ...] with clip-relative beats and value -8192..8191 (0 = no bend). mode "
                   "replace (default) discards the existing bend events; merge keeps them. Pass an empty list "
                   "to clear.";
    spec.params = schema::object({
        clipParam(),
        schema::array("events", "[[beat, value], ...]").required(),
        schema::str("mode", "replace or merge").oneOf({"replace", "merge"}).def("replace"),
    });
    spec.mutates = true;
    spec.examples = {"maxdaw clip.bend --clip c3 --events '[[0,0],[0.5,4096],[1,0]]'"};
    registry.add(std::move(spec), clipBend);
  }
}

}  // namespace maxdaw
