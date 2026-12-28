#include <algorithm>
#include <cmath>
#include <map>
#include <optional>
#include <system_error>

#if defined(_WIN32)
#include <windows.h>
#endif

#include "core/Version.h"
#include "core/commands/CoreCommands.h"
#include "core/commands/HumansProject.h"
#include "core/commands/Schema.h"
#include "core/model/Comments.h"
#include "core/model/ProjectJson.h"
#include "core/model/TempoMap.h"
#include "core/model/Validation.h"
#include "core/rpc/InstanceDiscovery.h"
#include "core/rpc/RpcClient.h"
#include "core/session/ProjectFolder.h"
#include "core/util/Files.h"
#include "core/util/Text.h"
#include "core/util/VerifiedMove.h"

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

// `elsewhere`: where an agent can work instead while the project is the human's.
void requireCleanOrDiscard(const CommandContext& context, const json& params, const char* action, const std::string& elsewhere) {
  const Session& session = context.session();
  if (params.value("discard", false)) return;
  if (isHeldFrom(context)) {
    const bool unsaved = session.isDirty();
    throw CommandError(errc::state,
                       humanHasItOpen(session) + (unsaved ? ", with unsaved changes" : "") + "; " + action + " would take it away from them",
                       "To work on theirs, go on here. For another one use " + elsewhere +
                           ", or ask them to save and close that window, then try again. discard=true (--discard) replaces theirs all the same" +
                           (unsaved ? " and drops those changes (project.save first)" : "") + ": only when they said so.");
  }
  if (session.isDirty())
    throw CommandError(errc::state,
                       std::string("The current project has unsaved changes; ") + action + " would lose them",
                       "Run project.save first, or pass discard=true (--discard) to drop the changes.");
}

std::string directoryText(const Session& session) {
  return session.hasDirectory() ? files::toUtf8(session.directory()) : std::string();
}

// Whether `given` is the folder of the open project, however it is written (another case, a
// link, the path of its project.json).
bool isOpenHere(const Session& session, const std::filesystem::path& given) {
  if (given.empty() || !session.hasDirectory()) return false;
  const std::filesystem::path folder = Session::projectFolder(given);
  std::error_code ec;
  return folder == session.directory() || std::filesystem::equivalent(folder, session.directory(), ec);
}

// Whether a host is there for whoever is sent to it: a discovery file can outlive a crash, or
// belong to a host that hangs. RPC threads take a connection also while their host is busy.
bool answers(const InstanceInfo& instance) {
  RpcClient client;
  try {
    client.connect(instance.port, instance.token, 500, 1000);
    return true;
  } catch (const CommandError&) {
    return false;
  }
}

// Another MaxDaw that has the project in `folder` open, or is starting with it.
std::optional<std::string> otherHostWith(const std::filesystem::path& folder) {
  for (const auto& instance : instancesWithProject(folder, instancesDirectory()))
    if (instance.pid != currentProcessId() && answers(instance)) return instance.name;
  return instanceOpeningProject(folder, instancesDirectory());
}

// No command renames a project, so one that was begun without a name takes that of its
// folder. Empty: it has one, or its folder (the root of a drive) has none to give.
std::string nameFromFolder(const Project& project, const std::filesystem::path& folder) {
  const std::string name = project.name == Project{}.name ? files::toUtf8(folder.filename()) : std::string();
  return name == project.name ? std::string() : name;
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
  requireCleanOrDiscard(context, params, "creating a new project", kOwnMaxDaw);
  const bool discarded = session.isDirty();

  Project project;
  project.name = params.at("name").get<std::string>();
  project.sampleRate = params.at("sampleRate").get<double>();
  project.key = params.value("key", "");
  project.tempo = {TempoPoint{0, params.at("bpm").get<double>()}};
  project.timeSig = {parseTimeSig(params.at("timeSig").get<std::string>())};
  requireValidProject(project);

  std::filesystem::path directory;
  if (params.contains("dir")) {
    directory = Session::projectFolder(files::fromUtf8(params["dir"].get<std::string>()));
    std::error_code ec;
    if (std::filesystem::exists(directory / "project.json", ec) && !params.value("overwrite", false))
      throw CommandError(errc::state, "A project already exists at " + files::toUtf8(directory),
                         "Open it with project.open, choose another dir, or pass overwrite=true (--overwrite).");
    if (const std::string name = nameFromFolder(project, directory); !name.empty()) project.name = name;
  }

  session.newProject(std::move(project), directory);
  json result = {{"name", session.project().name}};
  if (!directory.empty()) result["dir"] = directoryText(session);
  if (discarded) result["discardedUnsavedChanges"] = true;
  return result;
}

json projectOpen(CommandContext& context, const json& params) {
  Session& session = context.session();
  const std::filesystem::path directory = files::fromUtf8(params.at("dir").get<std::string>());
  // An agent that comes to work on what the human has open finds it as they left it: loading
  // it again would drop what they have not saved, and refusing would send it to a second host.
  const bool discard = params.at("discard").get<bool>();
  const bool openHere = isOpenHere(session, directory);
  const bool alreadyOpen = isHeldFrom(context) && !discard && openHere;
  // Of two hosts that edit one project the second one to save is refused, and whoever watches
  // the first does not see what is done in the other.
  if (!context.caller().isHuman() && !discard && !openHere)
    if (const auto other = otherHostWith(Session::projectFolder(directory)))
      throw CommandError(errc::state, files::toUtf8(Session::projectFolder(directory)) + " is open in the MaxDaw " + *other,
                         "Work there: --instance " + *other + " (over MCP the `instance` of maxdaw_run). discard=true (--discard) opens it "
                         "here all the same; of the two, the second one to save then gets E_STATE.");
  bool discarded = false;
  if (!alreadyOpen) {
    requireCleanOrDiscard(context, params, "opening another project",
                          std::string(kOwnMaxDaw) + ", show it to them in a new window (maxdaw open <project folder>)");
    discarded = session.isDirty();
    session.load(directory);
  }
  json result = {{"name", session.project().name},
                 {"dir", directoryText(session)},
                 {"tracks", session.project().tracks.size()},
                 {"clips", clipCount(session.project())}};
  if (alreadyOpen) result["alreadyOpen"] = true;
  if (discarded) result["discardedUnsavedChanges"] = true;
  json elsewhere = json::array();
  for (const auto& instance : instancesWithProject(session.directory(), instancesDirectory()))
    if (instance.pid != currentProcessId()) elsewhere.push_back(instance.name);
  if (!elsewhere.empty()) result["alsoOpenIn"] = std::move(elsewhere);
  if (const auto missing = session.missingSounds(); !missing.empty()) result["warnings"] = missing;
  return result;
}

json projectSave(CommandContext& context, const json& params) {
  Session& session = context.session();
  const std::filesystem::path directory = params.contains("dir") ? files::fromUtf8(params["dir"].get<std::string>()) : std::filesystem::path();
  // Afterwards the copy is the open project, also in the window.
  if (isHeldFrom(context) && !directory.empty() && session.hasDirectory() && !isOpenHere(session, directory))
    throw CommandError(errc::state,
                       humanHasItOpen(session) + "; saving to " + files::toUtf8(Session::projectFolder(directory)) +
                           " would put the copy in its place in their window",
                       std::string("project.save without dir saves it where it is, and version.save keeps a state to come back to. For a copy "
                                   "to work on: project.save here, copy the folder, and project.open the copy in ") +
                           kOwnMaxDaw + ".");
  if (isHeldFrom(context) && directory.empty() && !session.hasDirectory())
    throw CommandError(errc::state, "The project has never been saved, so it has no directory", saveFirstHint(context));
  const Session::SaveReport report =
      session.save(directory,
                   {.overwrite = params.at("overwrite").get<bool>(), .allowMissing = params.at("allowMissing").get<bool>()});
  // After it: a save that is refused leaves the project as it was, its history included.
  if (const std::string name = nameFromFolder(session.project(), session.directory()); !name.empty()) {
    session.nameProject(name);
    session.save();
  }
  json result = {{"dir", directoryText(session)}, {"file", directoryText(session) + "/project.json"}};
  if (!session.mediaRoot().empty()) result["media"] = files::toUtf8(session.mediaDirectory());
  if (!report.missing.empty()) result["missing"] = report.missing;
  if (!report.problems.empty()) result["problems"] = report.problems;
  return result;
}

// --- project.prepare ---------------------------------------------------------

bool isProjectFolder(const std::filesystem::path& directory) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(directory / "project.json", ec)) return false;
  try {
    // Other programs have a project.json too.
    const json content = json::parse(files::readText(directory / "project.json"), nullptr, /*allow_exceptions=*/false);
    return content.is_object() && content.value("format", json()) == json(kProjectFormat);
  } catch (const CommandError&) {
    return false;
  }
}

bool isHidden(const std::filesystem::path& directory) {
  if (files::toUtf8(directory.filename()).rfind('.', 0) == 0) return true;
#if defined(_WIN32)
  const DWORD attributes = GetFileAttributesW(directory.c_str());
  return attributes != INVALID_FILE_ATTRIBUTES && (attributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) != 0;
#else
  return false;
#endif
}

// The MaxDaw projects below `directory` (and itself), without following links or
// looking into .git and other hidden folders.
void findProjects(const std::filesystem::path& directory, std::vector<std::filesystem::path>& found) {
  const bool isProject = isProjectFolder(directory);
  if (isProject) found.push_back(directory);
  std::error_code ec;
  std::vector<std::filesystem::path> children;
  std::filesystem::directory_iterator it(directory, ec);
  for (const std::filesystem::directory_iterator end; !ec && it != end; it.increment(ec)) children.push_back(it->path());
  std::sort(children.begin(), children.end());
  for (const auto& child : children) {
    const std::string name = files::toUtf8(child.filename());
    if (isProject && (name == Session::kPluginStateDir || name == Session::kAudioDir || name == Session::kRendersDir ||
                      name == Session::kHistoryDir))
      continue;
    std::error_code error;
    if (!files::isLink(child) && std::filesystem::is_directory(child, error) && !isHidden(child)) findProjects(child, found);
  }
}

json projectPrepare(CommandContext& context, const json& params) {
  std::filesystem::path directory;
  if (params.contains("dir"))
    directory = std::filesystem::absolute(files::fromUtf8(params["dir"].get<std::string>())).lexically_normal();
  else
    context.session().callOnMainThread([&] { directory = context.session().directory(); });
  if (directory.empty())
    throw CommandError(errc::state, "The open project has no folder yet", "Save it first (project.save --dir <directory>), or pass dir.");
  if (directory.filename() == "project.json") directory = directory.parent_path();
  std::error_code ec;
  if (!std::filesystem::is_directory(directory, ec))
    throw CommandError(errc::notFound, "No folder at " + files::toUtf8(directory),
                       "Pass a project folder, or with recursive=true one that holds projects.");

  const bool recursive = params.at("recursive").get<bool>();
  std::vector<std::filesystem::path> found;
  if (recursive)
    findProjects(directory, found);
  else if (isProjectFolder(directory))
    found.push_back(directory);
  if (found.empty())
    throw CommandError(errc::notFound, "No MaxDaw project in " + files::toUtf8(directory),
                       recursive ? "A project is a folder with a project.json that MaxDaw wrote."
                                 : "Pass recursive=true (--recursive) to look in the folders below it.");
  json folders = json::array();
  json problems = json::array();
  for (std::size_t i = 0; i < found.size(); ++i) {
    context.progress(static_cast<double>(i) / static_cast<double>(found.size()), files::toUtf8(found[i].filename()));
    const PreparedFolder prepared = prepareProjectFolder(found[i]);
    folders.push_back(files::toUtf8(found[i]));
    for (const auto& problem : prepared.problems) problems.push_back(files::toUtf8(found[i]) + ": " + problem);
  }
  json result = {{"prepared", found.size()}, {"folders", std::move(folders)}};
  if (!problems.empty()) result["problems"] = std::move(problems);
  return result;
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
  json result = {{"changed", changed}, {"tracks", project.tracks.size()}, {"clips", clipCount(project)}};
  if (const auto missing = context.session().missingSounds(); !missing.empty()) result["warnings"] = missing;
  return result;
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

json projectSnapshot(CommandContext& context, const json& params) {
  Session& session = context.session();
  Session::Copy copy;
  session.callOnMainThread([&] {
    // An export that is asked for now copies the project on this thread, so it waits for this.
    if (EngineServices* engine = context.engine(); engine != nullptr) {
      if (engine->renderer() != nullptr && engine->renderer()->isBusy())
        throw CommandError(errc::state, "The plugins are busy: an export or analysis runs", "Try again when it has ended (render.status).");
      const double settling = engine->plugins() != nullptr ? engine->plugins()->settlingSec() : 0.0;
      if (settling > 0)
        throw CommandError(errc::state, "A sample player is still loading, for about " + std::to_string(static_cast<int>(std::ceil(settling))) + " s",
                           "Try again then: a copy made now would be silent.");
    }
    copy = session.copyToListen();
  });
  const std::filesystem::path directory = files::fromUtf8(params.at("dir").get<std::string>());
  copy.write(directory);
  json result = {{"dir", files::toUtf8(directory)}, {"tracks", copy.project.tracks.size()}};
  if (!copy.missing.empty()) result["missing"] = copy.missing;
  return result;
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
    spec.details =
        "Replaces the open project and clears the undo history. Without a name it is called like its folder, from the "
        "first save on. Returns {name, dir?, discardedUnsavedChanges?}. E_STATE for an agent while the human works on a "
        "project in this MaxDaw's window: use one of your own (--instance <name>; over MCP the `instance` of maxdaw_run), ask "
        "them to save and close the window, or pass discard=true to replace theirs.";
    spec.params = schema::object({
        schema::str("name", "Project name").def(Project{}.name),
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
    spec.lockedByExport = true;
    registry.add(std::move(spec), projectNew);
  }
  {
    CommandSpec spec;
    spec.name = "project.open";
    spec.summary = "Open the project stored in a directory";
    spec.details =
        "Returns {name, dir, tracks, clips, alreadyOpen?, discardedUnsavedChanges?, alsoOpenIn?, warnings?}. warnings names "
        "recordings and samples that are not there, which play as silence. A built-in sampler whose file is gone from a folder of "
        "this song plays the one of that name from where the project keeps its audio now. For an agent, a project that another "
        "running MaxDaw has open is E_STATE, naming the instance: work there (--instance <name>; over MCP the `instance` of "
        "maxdaw_run). With discard=true it opens here too: alsoOpenIn then names the others, and the second one to save gets "
        "E_STATE. While the human works on a project in this MaxDaw's window, an agent that opens the same one gets "
        "alreadyOpen: true: nothing is loaded again, and what is not saved yet stays. Another one is E_STATE for an agent "
        "then: use a MaxDaw of your own, show it to them with 'maxdaw open <folder>', ask them to save and close the window, or "
        "pass discard=true to replace theirs.";
    spec.params = schema::object({
        schema::path("dir", "Project directory (contains project.json)").required().nonEmpty(),
        schema::boolean("discard", "Drop unsaved changes of the current project; also: open it although another MaxDaw has it").def(false),
    });
    spec.examples = {"maxdaw project.open --dir C:/Music/Demo"};
    spec.allowInBatch = false;
    spec.lockedByExport = true;
    registry.add(std::move(spec), projectOpen);
  }
  {
    CommandSpec spec;
    spec.name = "project.save";
    spec.summary = "Save the project (pass dir the first time, or to save a copy elsewhere)";
    spec.details =
        "Writes project.json and plugin state, and once .gitignore, .gitattributes and 'Open in MaxDaw.exe' (a "
        "double-click opens the project), so the folder can go into Git: version.save does that. Saving to a new dir "
        "makes a copy with the audio it uses, which is the open project from then on: for an agent that is E_STATE "
        "while the human works on the project in this MaxDaw's window. A project without a name takes that of its folder. "
        "Returns {dir, file, media?, missing?, problems?}: media is the project's folder for audio and exports when a "
        "media folder is set (media.info); missing lists audio the copy names but that was nowhere to be found; problems "
        "what could not be written next to the project. E_IO, with nothing written, when the audio of a copy is on a drive "
        "that is not connected (allowMissing=true saves it all the same). E_STATE, with nothing written, when project.json or a plugin's sound "
        "was changed on disk since it was opened or saved here (by Git, another MaxDaw, an editor): project.reload takes "
        "over what is there, overwrite=true replaces it; and when dir holds another project, unless overwrite=true.";
    spec.params = schema::object({
        schema::path("dir", "Target directory; default: where the project lives").nonEmpty(),
        schema::boolean("overwrite", "Replace a project.json changed on disk meanwhile, or the other project in dir").def(false),
        schema::boolean("allowMissing", "Save a copy although the drive with its audio is not connected").def(false),
    });
    spec.examples = {"maxdaw project.save", "maxdaw project.save --dir C:/Music/Demo"};
    spec.allowInBatch = false;
    registry.add(std::move(spec), projectSave);
  }
  {
    CommandSpec spec;
    spec.name = "project.prepare";
    spec.summary = "Give project folders their launcher and .gitignore without opening them";
    spec.details =
        "Writes what is missing: .gitignore and .gitattributes (never changed once they exist), 'Open in MaxDaw.exe' (a "
        "double-click opens the project) and .maxdaw/open.ini for it. Saving does the same for the open project; this "
        "is for collections made before. Returns {prepared, folders, problems?}. Skips links and hidden folders.";
    spec.params = schema::object({
        schema::path("dir", "Project folder, or with recursive a folder of projects; default: the open project").nonEmpty(),
        schema::boolean("recursive", "Every MaxDaw project in dir and the folders below it").def(false),
    });
    spec.thread = CommandThread::Worker;
    spec.examples = {"maxdaw project.prepare --dir C:/Music --recursive"};
    registry.add(std::move(spec), projectPrepare);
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
    spec.details =
        "Returns {changed, tracks, clips, warnings?}; warnings names recordings and samples that are not there. "
        "Afterwards the project counts as saved (dirty=false), since it equals the file. Plugins keep their present "
        "sound unless their file in plugin-state/ changed on disk too: then they take that one over, which undo does "
        "not take back.";
    spec.params = schema::none();
    // Not `mutates`: Session::reloadFromDisk opens the transaction itself.
    spec.examples = {"maxdaw project.reload"};
    spec.lockedByExport = true;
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
    undo.lockedByExport = true;
    registry.add(std::move(undo), [](CommandContext& context, const json& params) { return stepHistory(context, params, true); });

    CommandSpec redo;
    redo.name = "project.redo";
    redo.summary = "Redo edit(s) that were undone";
    redo.params = schema::object({stepsParam()});
    redo.examples = {"maxdaw project.redo"};
    redo.allowInBatch = false;
    redo.lockedByExport = true;
    registry.add(std::move(redo), [](CommandContext& context, const json& params) { return stepHistory(context, params, false); });
  }
  {
    CommandSpec spec;
    spec.name = "project.snapshot";
    spec.summary = "Write a copy of the project as it sounds now, to open it in another MaxDaw";
    spec.details =
        "The open project stays as it is, saved or not. The copy has the live plugins' sounds, and audio by its full path: it "
        "is for listening on this computer (MaxDaw Live does it for the human), not a way to save: that is project.save. "
        "Returns {dir, tracks, missing?}. E_STATE while an export or analysis runs, or a sample player is still loading.";
    spec.params = schema::object({schema::path("dir", "New folder, or one with an earlier copy, which it replaces").required().nonEmpty()});
    spec.examples = {"maxdaw project.snapshot --dir C:/Temp/listen"};
    spec.thread = CommandThread::Worker;
    registry.add(std::move(spec), projectSnapshot);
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
