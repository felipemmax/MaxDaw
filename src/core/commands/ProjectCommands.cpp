#include <algorithm>
#include <cmath>
#include <map>

#include "core/commands/CoreCommands.h"
#include "core/commands/Schema.h"
#include "core/model/Comments.h"
#include "core/model/ProjectJson.h"
#include "core/model/TempoMap.h"
#include "core/model/Validation.h"
#include "core/util/Files.h"
#include "core/util/Text.h"

namespace maxdaw {

namespace {

using text::formatNumber;

std::size_t clipCount(const Project& project) {
  std::size_t count = 0;
  for (const auto& track : project.tracks) count += track.clips.size();
  return count;
}

// "4/4" -> TimeSigPoint at beat 0.
TimeSigPoint parseTimeSig(const std::string& value) {
  const auto slash = value.find('/');
  TimeSigPoint point;
  try {
    if (slash == std::string::npos) throw std::invalid_argument("no slash");
    std::size_t usedNum = 0, usedDen = 0;
    point.num = std::stoi(value.substr(0, slash), &usedNum);
    point.den = std::stoi(value.substr(slash + 1), &usedDen);
    if (usedNum != slash || usedDen != value.size() - slash - 1) throw std::invalid_argument("trailing text");
  } catch (const std::exception&) {
    throw CommandError(errc::invalid, "timeSig '" + value + "' is not of the form N/D", "Examples: 4/4, 3/4, 6/8, 7/8.");
  }
  return point;
}

void requireCleanOrDiscard(const Session& session, const json& params, const char* action) {
  if (session.isDirty() && !params.value("discard", false))
    throw CommandError(errc::state,
                       std::string("The current project has unsaved changes; ") + action + " would lose them",
                       "Run project.save first, or pass discard=true (--discard) to drop the changes.");
}

std::string directoryText(const Session& session) {
  return session.hasDirectory() ? files::toUtf8(session.directory()) : std::string();
}

// --- project.overview --------------------------------------------------------

std::string quote(const std::string& s) { return "\"" + s + "\""; }

// "p17 vst3:Hype program \"Lead Soft - Lonely Lead\"": the library preset the slot was
// set up with, and the factory program the live plugin is on when it has several.
std::string slotText(const PluginSlot& slot, const PluginService* plugins) {
  std::string out = slot.id + " " + slot.plugin;
  if (!slot.preset.empty()) out += " " + quote(slot.preset);
  if (plugins != nullptr)
    if (const std::string program = plugins->programName(slot.id); !program.empty() && program != slot.preset)
      out += " program " + quote(program);
  if (slot.bypass) out += " (bypassed)";
  if (!slot.sidechain.empty()) out += " sidechain " + slot.sidechain;
  for (const auto& route : slot.outputs) out += " out " + std::to_string(route.output) + " -> " + route.to;
  return out;
}

// "bars 1-4" for a region, using the project's time signatures.
std::string barRange(const Project& project, double start, double length) {
  const int first = beatToBarPosition(project, start).bar;
  const int last = length > 0 ? beatToBarPosition(project, start + length - 1e-6).bar : first;
  return first == last ? "bar " + std::to_string(first)
                       : "bars " + std::to_string(first) + "-" + std::to_string(last);
}

// The outline an LLM reads to orient itself: one line per track, one indented line
// per clip, ids first, defaults omitted. Kept free of JSON punctuation on purpose.
std::string buildOverview(const Session& session, const PluginService* plugins) {
  const Project& project = session.project();
  const double length = project.lengthBeats();
  std::string out;

  out += quote(project.name);
  if (project.tempo.size() == 1)
    out += " | " + formatNumber(project.tempo.front().bpm, 3) + " bpm";
  else
    out += " | " + std::to_string(project.tempo.size()) + " tempo points";
  if (project.timeSig.size() == 1)
    out += " | " + std::to_string(project.timeSig.front().num) + "/" + std::to_string(project.timeSig.front().den);
  else
    out += " | " + std::to_string(project.timeSig.size()) + " time signatures";
  if (!project.key.empty()) out += " | key " + project.key;
  out += " | " + formatNumber(project.sampleRate) + " Hz";
  out += " | length " + formatNumber(length, 3) + " beats = " + std::to_string(barCount(project, length)) + " bars = " +
         formatNumber(beatsToSeconds(project, length), 1) + " s";
  out += session.hasDirectory() ? (session.isDirty() ? " | modified" : " | saved") : " | never saved";
  out += "\n";

  if (project.tempo.size() > 1) {
    out += "tempo:";
    for (const auto& point : project.tempo)
      out += " @" + formatNumber(point.beat, 3) + "=" + formatNumber(point.bpm, 3);
    out += "\n";
  }
  if (project.timeSig.size() > 1) {
    out += "timeSig:";
    for (const auto& point : project.timeSig)
      out += " @" + formatNumber(point.beat, 3) + "=" + std::to_string(point.num) + "/" + std::to_string(point.den);
    out += "\n";
  }
  if (project.loop.enabled)
    out += "loop: " + formatNumber(project.loop.start, 3) + ".." + formatNumber(project.loop.end, 3) + " beats\n";
  for (const auto& marker : project.markers) {
    out += "marker " + marker.id + " " + quote(marker.name) + " @" + formatNumber(marker.beat, 3);
    if (marker.length > 0) out += " len " + formatNumber(marker.length, 3);
    out += " (" + barRange(project, marker.beat, marker.length) + ")\n";
  }
  if (project.master.volumeDb != 0 || !project.master.fx.empty()) {
    out += "master vol " + formatNumber(project.master.volumeDb, 2);
    for (const auto& slot : project.master.fx) out += " | fx " + slotText(slot, plugins);
    out += "\n";
  }

  // Open comments: the work queue between the human and agents, where it applies.
  const std::vector<const Comment*> sortedComments = comments::sorted(project);
  std::vector<const Comment*> orphans;
  if (!project.comments.empty()) {
    std::map<std::string, int> openFor;
    int open = 0;
    for (const auto& comment : project.comments) {
      if (!comment.isOpen()) continue;
      ++open;
      ++openFor[comment.assignee];
    }
    out += "comments: " + std::to_string(open) + " open";
    if (open > 0) {
      std::vector<std::string> parts;
      for (const char* who : {comments::kAgent, comments::kHuman, comments::kAny})
        if (openFor[who] > 0) parts.push_back(std::to_string(openFor[who]) + " for " + who);
      out += " (" + text::join(parts, ", ") + ")";
    }
    const std::size_t closed = project.comments.size() - static_cast<std::size_t>(open);
    if (closed > 0) out += ", " + std::to_string(closed) + " resolved";
    out += "\n";
    for (const Comment* comment : sortedComments) {
      if (!comment->isOpen()) continue;
      if (comments::isOrphaned(project, *comment)) {
        orphans.push_back(comment);
      } else if (comment->anchor.track.empty() || comment->anchor.track == kMasterId) {
        out += "  " + comments::outlineLine(project, *comment, false) + "\n";
      }
    }
  }
  const auto trackComments = [&](const Track& track) {
    std::string lines;
    for (const Comment* comment : sortedComments)
      if (comment->isOpen() && comment->anchor.track == track.id && !comments::isOrphaned(project, *comment))
        lines += "  " + comments::outlineLine(project, *comment, true) + "\n";
    return lines;
  };
  const auto orphanLines = [&] {
    std::string lines;
    if (orphans.empty()) return lines;
    lines += "orphaned comments (their track, clip or plugin was deleted):\n";
    for (const Comment* comment : orphans) lines += "  " + comments::outlineLine(project, *comment, false) + "\n";
    return lines;
  };

  if (project.tracks.empty()) {
    out += "(no tracks; add one with track.add)\n";
    return out + orphanLines();
  }

  for (const auto& track : project.tracks) {
    out += track.id + " " + quote(track.name);
    out += track.instrument ? " [" + slotText(*track.instrument, plugins) + "]" : std::string(" [no instrument]");
    out += " vol " + formatNumber(track.volumeDb, 2) + " pan " + formatNumber(track.pan, 2);
    if (track.mute) out += " MUTE";
    if (track.solo) out += " SOLO";
    if (track.arm) out += " ARM";
    out += " -> " + track.output;
    for (const auto& send : track.sends)
      out += " | send " + send.id + " -> " + send.to + " " + formatNumber(send.gainDb, 2) + " dB" + (send.pre ? " pre" : "");
    for (const auto& slot : track.fx) out += " | fx " + slotText(slot, plugins);
    for (const auto& lane : track.automation)
      out += " | auto " + lane.id + " " + lane.target + " (" + std::to_string(lane.points.size()) + " pts)";
    out += "\n";
    out += trackComments(track);

    std::vector<const Clip*> clips;
    for (const auto& clip : track.clips) clips.push_back(&clip);
    std::stable_sort(clips.begin(), clips.end(), [](const Clip* a, const Clip* b) { return a->start < b->start; });
    for (const Clip* clip : clips) {
      out += "  " + clip->id + " " + clipTypeName(clip->type) + " " + quote(clip->name) + " @" +
             formatNumber(clip->start, 3) + " len " + formatNumber(clip->length, 3) + " (" +
             barRange(project, clip->start, clip->length) + ")";
      if (clip->type == ClipType::Midi) {
        out += " " + std::to_string(clip->notes.size()) + " notes";
        if (!clip->notes.empty()) {
          const auto [low, high] = std::minmax_element(
              clip->notes.begin(), clip->notes.end(), [](const Note& a, const Note& b) { return a.pitch < b.pitch; });
          out += " pitch " + std::to_string(low->pitch) + ".." + std::to_string(high->pitch);
        }
        if (!clip->cc.empty()) out += " " + std::to_string(clip->cc.size()) + " cc";
        if (!clip->bend.empty()) out += " " + std::to_string(clip->bend.size()) + " bend";
      } else {
        out += " file " + clip->file;
        if (clip->gainDb != 0) out += " gain " + formatNumber(clip->gainDb, 2);
      }
      out += "\n";
    }
  }
  return out + orphanLines();
}

// --- handlers ----------------------------------------------------------------

json projectNew(CommandContext& context, const json& params) {
  Session& session = context.session();
  requireCleanOrDiscard(session, params, "creating a new project");

  Project project;
  project.name = params.at("name").get<std::string>();
  project.sampleRate = params.at("sampleRate").get<double>();
  project.key = params.value("key", "");
  project.tempo = {TempoPoint{0, params.at("bpm").get<double>()}};
  project.timeSig = {parseTimeSig(params.at("timeSig").get<std::string>())};
  requireValidProject(project);

  std::filesystem::path directory;
  if (params.contains("dir")) {
    directory = files::fromUtf8(params["dir"].get<std::string>());
    std::error_code ec;
    if (std::filesystem::exists(directory / "project.json", ec) && !params.value("overwrite", false))
      throw CommandError(errc::state, "A project already exists at " + files::toUtf8(directory),
                         "Open it with project.open, choose another dir, or pass overwrite=true (--overwrite).");
  }

  session.newProject(std::move(project), directory);
  json result = {{"name", session.project().name}};
  if (!directory.empty()) result["dir"] = directoryText(session);
  return result;
}

json projectOpen(CommandContext& context, const json& params) {
  Session& session = context.session();
  requireCleanOrDiscard(session, params, "opening another project");
  session.load(files::fromUtf8(params.at("dir").get<std::string>()));
  return json{{"name", session.project().name},
              {"dir", directoryText(session)},
              {"tracks", session.project().tracks.size()},
              {"clips", clipCount(session.project())}};
}

json projectSave(CommandContext& context, const json& params) {
  Session& session = context.session();
  session.save(params.contains("dir") ? files::fromUtf8(params["dir"].get<std::string>()) : std::filesystem::path());
  return json{{"dir", directoryText(session)}, {"file", directoryText(session) + "/project.json"}};
}

json projectInfo(CommandContext& context, const json&) {
  const Session& session = context.session();
  const Project& project = session.project();
  const double length = project.lengthBeats();

  json result = {{"name", project.name},
                 {"dirty", session.isDirty()},
                 {"sampleRate", project.sampleRate},
                 {"bpm", project.tempo.front().bpm},
                 {"timeSig", std::to_string(project.timeSig.front().num) + "/" + std::to_string(project.timeSig.front().den)},
                 {"tracks", project.tracks.size()},
                 {"clips", clipCount(project)},
                 {"lengthBeats", length},
                 {"lengthBars", barCount(project, length)},
                 {"lengthSec", std::round(beatsToSeconds(project, length) * 1000.0) / 1000.0},
                 {"canUndo", session.canUndo()},
                 {"canRedo", session.canRedo()}};
  result["dir"] = session.hasDirectory() ? json(directoryText(session)) : json(nullptr);
  if (!project.key.empty()) result["key"] = project.key;
  if (project.tempo.size() > 1) result["tempoPoints"] = project.tempo.size();
  if (project.timeSig.size() > 1) result["timeSigPoints"] = project.timeSig.size();
  const auto open = std::count_if(project.comments.begin(), project.comments.end(), [](const Comment& c) { return c.isOpen(); });
  if (!project.comments.empty()) result["comments"] = json{{"open", open}, {"total", project.comments.size()}};
  return result;
}

json projectOverview(CommandContext& context, const json&) {
  const PluginService* plugins = context.engine() != nullptr ? context.engine()->plugins() : nullptr;
  return json{{"text", buildOverview(context.session(), plugins)}};
}

json projectReload(CommandContext& context, const json&) {
  // One undoable step; an invalid file leaves the session as it was.
  const bool changed = context.session().reloadFromDisk();
  const Project& project = context.project();
  return json{{"changed", changed}, {"tracks", project.tracks.size()}, {"clips", clipCount(project)}};
}

json stepHistory(CommandContext& context, const json& params, bool isUndo) {
  Session& session = context.session();
  const int steps = params.at("steps").get<int>();
  json labels = json::array();
  for (int i = 0; i < steps; ++i) {
    const auto pending = isUndo ? session.undoLabels() : session.redoLabels();
    if (pending.empty()) break;
    if (isUndo)
      session.undo();
    else
      session.redo();
    labels.push_back(pending.front());
  }
  if (labels.empty())
    throw CommandError(errc::state, isUndo ? "Nothing to undo" : "Nothing to redo",
                       "project.history shows the available steps.");
  return json{{isUndo ? "undone" : "redone", labels}, {"canUndo", session.canUndo()}, {"canRedo", session.canRedo()}};
}

json projectHistory(CommandContext& context, const json& params) {
  const Session& session = context.session();
  const auto limit = static_cast<std::size_t>(params.at("limit").get<int>());
  // {"label", "by"}: who made each step matters when a human and agents share a project.
  const auto head = [&](const std::vector<Session::HistoryEntry>& entries) {
    json out = json::array();
    for (const auto& entry : entries) {
      if (out.size() >= limit) break;
      json step = {{"label", entry.label}};
      if (!entry.by.empty()) step["by"] = entry.by;
      out.push_back(std::move(step));
    }
    return out;
  };
  return json{{"undo", head(session.undoHistory())}, {"redo", head(session.redoHistory())}, {"dirty", session.isDirty()}};
}

}  // namespace

void registerProjectCommands(CommandRegistry& registry) {
  const auto discardParam = [] {
    return schema::boolean("discard", "Drop unsaved changes of the current project").def(false);
  };

  {
    CommandSpec spec;
    spec.name = "project.new";
    spec.summary = "Start a new empty project (optionally saved to a directory right away)";
    spec.details = "Replaces the open project and clears the undo history.";
    spec.params = schema::object({
        schema::str("name", "Project name").def("Untitled"),
        schema::path("dir", "Directory to create the project in (saved immediately)"),
        schema::num("bpm", "Initial tempo").def(120).min(limits::minBpm).max(limits::maxBpm),
        schema::str("timeSig", "Initial time signature, N/D").def("4/4"),
        schema::str("key", "Key hint for agents, e.g. 'D minor'"),
        schema::num("sampleRate", "Project sample rate in Hz").def(48000).min(limits::minSampleRate).max(limits::maxSampleRate),
        schema::boolean("overwrite", "Replace a project that already exists in dir").def(false),
        discardParam(),
    });
    spec.examples = {"maxdaw project.new --name Demo", "maxdaw project.new --name Waltz --bpm 96 --timeSig 3/4 --dir C:/Music/Waltz"};
    spec.allowInBatch = false;
    registry.add(std::move(spec), projectNew);
  }
  {
    CommandSpec spec;
    spec.name = "project.open";
    spec.summary = "Open the project stored in a directory";
    spec.params = schema::object({schema::path("dir", "Project directory (contains project.json)").required().nonEmpty(), discardParam()});
    spec.examples = {"maxdaw project.open --dir C:/Music/Demo"};
    spec.allowInBatch = false;
    registry.add(std::move(spec), projectOpen);
  }
  {
    CommandSpec spec;
    spec.name = "project.save";
    spec.summary = "Save the project (pass dir the first time, or to save a copy elsewhere)";
    spec.details = "Writes project.json and plugin state. Saving to a new dir also copies referenced audio.";
    spec.params = schema::object({schema::path("dir", "Target directory; default: where the project lives").nonEmpty()});
    spec.examples = {"maxdaw project.save", "maxdaw project.save --dir C:/Music/Demo"};
    spec.allowInBatch = false;
    registry.add(std::move(spec), projectSave);
  }
  {
    CommandSpec spec;
    spec.name = "project.info";
    spec.summary = "Name, directory, tempo, length, counts and undo state as JSON";
    spec.params = schema::none();
    spec.examples = {"maxdaw project.info"};
    registry.add(std::move(spec), projectInfo);
  }
  {
    CommandSpec spec;
    spec.name = "project.overview";
    spec.summary = "Compact text outline of the whole project: tracks, instruments, clips";
    spec.details =
        "Returns {\"text\": ...}; the CLI prints it raw with --text. First line: project facts. Then one "
        "line per track (id, name, [instrument], vol, pan, flags, routing, fx) and one indented line "
        "per clip (id, type, name, @startBeat len beats, bar range, note count and pitch range). Open "
        "comments appear as '! <id> <where> → <assignee>: <text> (<kind>:<author>, replies)' lines: a "
        "'comments:' summary and project-wide ones under the header, the others under their track, orphaned "
        "ones (target deleted) at the end.";
    spec.params = schema::none();
    spec.examples = {"maxdaw project.overview --text"};
    registry.add(std::move(spec), projectOverview);
  }
  {
    CommandSpec spec;
    spec.name = "project.reload";
    spec.summary = "Re-read project.json from disk after editing it by hand (undoable)";
    spec.details = "Afterwards the project counts as saved (dirty=false), since it equals the file.";
    spec.params = schema::none();
    // Not `mutates`: Session::reloadFromDisk opens the transaction itself.
    spec.examples = {"maxdaw project.reload"};
    registry.add(std::move(spec), projectReload);
  }
  {
    const auto stepsParam = [] { return schema::integer("steps", "How many steps").def(1).min(1).max(1000); };
    CommandSpec undo;
    undo.name = "project.undo";
    undo.summary = "Undo the last edit(s); a batch counts as one step";
    undo.params = schema::object({stepsParam()});
    undo.examples = {"maxdaw project.undo", "maxdaw project.undo --steps 3"};
    undo.allowInBatch = false;
    registry.add(std::move(undo), [](CommandContext& context, const json& params) { return stepHistory(context, params, true); });

    CommandSpec redo;
    redo.name = "project.redo";
    redo.summary = "Redo edit(s) that were undone";
    redo.params = schema::object({stepsParam()});
    redo.examples = {"maxdaw project.redo"};
    redo.allowInBatch = false;
    registry.add(std::move(redo), [](CommandContext& context, const json& params) { return stepHistory(context, params, false); });
  }
  {
    CommandSpec spec;
    spec.name = "project.history";
    spec.summary = "Undo and redo steps (label, who made it), most recent first";
    spec.details =
        "Returns {undo: [{label, by}], redo: [...], dirty}. 'by' is the caller that made the step: the human's "
        "name for window edits, the client name for CLI/MCP agents. Comment edits are not undo steps.";
    spec.params = schema::object({schema::integer("limit", "Maximum labels per list").def(20).min(1).max(1000)});
    spec.examples = {"maxdaw project.history"};
    registry.add(std::move(spec), projectHistory);
  }
}

}  // namespace maxdaw
