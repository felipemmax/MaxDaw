#include <algorithm>
#include <chrono>
#include <cmath>
#include <optional>
#include <set>
#include <string_view>
#include <system_error>
#include <thread>

#include <juce_core/juce_core.h>

#include "core/commands/CoreCommands.h"
#include "core/commands/Schema.h"
#include "core/util/Drives.h"
#include "core/util/Files.h"
#include "core/util/Git.h"
#include "core/util/Text.h"
#include "core/util/VerifiedMove.h"

// media.*: where the project's audio, exports and older exports are kept (MediaFolder.h).
// Worker commands: measuring folders and copying files must not stop the window.

namespace maxdaw {

namespace {

constexpr const char* kFolders[] = {Session::kAudioDir, Session::kRendersDir, Session::kHistoryDir};
constexpr std::uint64_t kLowSpaceBytes = 10ull << 30;

double megabytes(std::uint64_t bytes) { return std::round(static_cast<double>(bytes) / (1024.0 * 1024.0) * 100.0) / 100.0; }
double gigabytes(std::uint64_t bytes) { return std::round(static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0) * 10.0) / 10.0; }

// The session's side of the matter, read in one go on the message thread.
struct Situation {
  std::filesystem::path directory;  // of the project; empty = never saved
  std::filesystem::path root;       // the media root; empty = none
  media::Home home;                 // where the project's audio goes now, and where it may be
  std::set<std::string> clips;      // what clips call their audio, also those that undo would bring back
  std::vector<std::pair<std::string, std::filesystem::path>> borrowed;  // Session::borrowedAudio
  std::vector<Session::SamplerFile> samplers;

  // Where media.move takes the files.
  std::filesystem::path destination() const { return root.empty() ? directory : home.folder; }
  // The places media.move may empty.
  std::vector<std::filesystem::path> own() const {
    std::vector<std::filesystem::path> places;
    for (const auto& place : home.places)
      if (std::find(home.borrowed.begin(), home.borrowed.end(), place) == home.borrowed.end()) places.push_back(place);
    return places;
  }
};

Situation readSituation(const Session& session, bool again = false) {
  Situation now;
  now.directory = session.directory();
  now.root = session.mediaRoot();
  now.home = session.mediaHome(again);
  now.clips = session.audioFiles(/*history=*/true);
  now.borrowed = session.borrowedAudio();
  now.samplers = session.samplerFiles();
  return now;
}

Situation situationOf(const Session& session, bool again = false) {
  Situation now;
  session.callOnMainThread([&] { now = readSituation(session, again); });
  return now;
}

std::uint64_t mediaBytes(const std::filesystem::path& place) {
  std::uint64_t total = 0;
  for (const char* folder : kFolders) total += files::folderBytes(place / folder);
  return total;
}

// What is not where media.move would put it.
std::uint64_t bytesToMove(const Situation& now) {
  std::uint64_t total = 0;
  std::error_code ec;
  for (const auto& place : now.own())
    if (!std::filesystem::equivalent(place, now.destination(), ec)) total += mediaBytes(place);
  for (const auto& entry : now.borrowed)
    if (const auto size = std::filesystem::file_size(entry.second, ec); !ec) total += size;
  return total;
}

json driveJson(const DriveInfo& drive) {
  json j = {{"root", drive.root},
            {"label", drive.label},
            {"freeGb", gigabytes(drive.freeBytes)},
            {"totalGb", gigabytes(drive.totalBytes)},
            {"ssd", drive.ssd ? json(*drive.ssd) : json(nullptr)},
            {"bus", drive.bus}};
  if (drive.external) j["external"] = true;
  return j;
}

std::string driveText(const DriveInfo& drive) {
  std::string out = drive.root;
  if (!drive.label.empty()) out += " \"" + drive.label + "\"";
  out += " " + text::formatNumber(gigabytes(drive.freeBytes)) + " of " + text::formatNumber(gigabytes(drive.totalBytes)) + " GB free, ";
  out += drive.ssd ? (*drive.ssd ? "SSD" : "hard disk") : "SSD or not: unknown";
  if (!drive.bus.empty()) out += ", " + drive.bus;
  return out;
}

bool isInside(const std::filesystem::path& path, const std::filesystem::path& folder) {
  if (folder.empty()) return false;
  std::error_code ec;
  for (std::filesystem::path current = path; !current.empty(); current = current.parent_path()) {
    if (std::filesystem::equivalent(current, folder, ec) || current == folder) return true;
    if (current == current.parent_path()) break;
  }
  return false;
}

// What is worth telling about keeping audio in `folder`.
std::vector<std::string> warningsAbout(const Situation& now, const std::filesystem::path& folder, const std::vector<DriveInfo>& drives) {
  std::vector<std::string> warnings;
  const auto drive = driveOf(folder);
  std::error_code ec;
  if (!now.root.empty() && !std::filesystem::is_directory(now.root, ec)) {
    warnings.push_back("The media folder " + files::toUtf8(now.root) +
                       " is not there: its audio is silent and exports fail until its drive is connected or another folder is chosen.");
    return warnings;
  }
  if (!drive) return warnings;
  if (drive->freeBytes < kLowSpaceBytes)
    warnings.push_back(drive->root + " has only " + text::formatNumber(gigabytes(drive->freeBytes)) + " GB free.");
  if (drive->ssd == false)
    warnings.push_back(drive->root + " is a hard disk: with many audio tracks, playback may stutter. An SSD is better.");
  else if (!drive->ssd)
    warnings.push_back(drive->root + " does not say whether it is an SSD; on a hard disk, playback with many audio tracks may stutter.");
  const auto projectDrive = now.directory.empty() ? std::nullopt : driveOf(now.directory);
  if (!now.root.empty() && projectDrive && sameDisk(*drive, *projectDrive)) {
    // Only news when there is somewhere better to go.
    const DriveInfo* better = recommendDrive(drives, projectDrive);
    if (better != nullptr && !sameDisk(*better, *projectDrive))
      warnings.push_back("Audio and project are on the same disk; " + better->root + " would keep them apart.");
  }
  if (!now.root.empty() && isInside(now.root, now.directory))
    warnings.push_back("The media folder is inside this project's folder, so it goes where the project goes.");
  else if (!now.root.empty() && insideWorkTree(now.root))
    warnings.push_back("The media folder is inside a Git repository: keep it out of the commits, or choose a folder outside.");
  return warnings;
}

// --- media.info -----------------------------------------------------------------

json mediaInfo(CommandContext& context, const json&) {
  const Situation now = situationOf(context.session());
  const media::Root configured = media::configuredRoot();
  const std::filesystem::path home = !now.home.folder.empty() ? now.home.folder : !now.root.empty() ? now.root : std::filesystem::path();
  const std::vector<DriveInfo> drives = listDrives();
  const auto projectDrive = now.directory.empty() ? std::nullopt : driveOf(now.directory);
  const auto drive = home.empty() ? std::nullopt : driveOf(home);
  std::error_code ec;
  const bool available = now.root.empty() || std::filesystem::is_directory(now.root, ec);

  std::vector<std::string> warnings;
  if (now.root.empty())
    warnings.push_back("No media folder is set: audio and exports are kept in each project's own folder (Git ignores them there).");
  if (!home.empty())
    for (auto& warning : warningsAbout(now, home, drives)) warnings.push_back(std::move(warning));

  json result = {{"root", now.root.empty() ? json(nullptr) : json(files::toUtf8(now.root))},
                 {"source", now.root.empty() ? "" : configured.source},
                 {"dir", now.home.folder.empty() ? json(nullptr) : json(files::toUtf8(now.home.folder))},
                 {"available", available}};
  std::string out = now.root.empty() ? "media folder: none (audio stays in the project folders)\n"
                                     : "media folder: " + files::toUtf8(now.root) + (available ? "" : " (NOT AVAILABLE)") +
                                           (configured.source == "env" ? " (from MAXDAW_MEDIA_DIR)" : "") + "\n";
  if (!now.home.folder.empty()) {
    const std::uint64_t audio = files::folderBytes(now.home.folder / Session::kAudioDir);
    const std::uint64_t renders = files::folderBytes(now.home.folder / Session::kRendersDir);
    const std::uint64_t history = files::folderBytes(now.home.folder / Session::kHistoryDir);
    const std::uint64_t inProject = mediaBytes(now.directory);
    const std::uint64_t toMove = bytesToMove(now);
    result["audioMb"] = megabytes(audio);
    result["rendersMb"] = megabytes(renders);
    result["historyMb"] = megabytes(history);
    result["inProjectMb"] = megabytes(inProject);
    result["toMoveMb"] = megabytes(toMove);
    if (toMove > 0)
      warnings.push_back(text::formatNumber(megabytes(toMove)) + " MB of this project are not in " +
                         files::toUtf8(now.destination()) + " yet; media.move takes them there.");
    out += "this project: " + files::toUtf8(now.home.folder) + "\n  audio " + text::formatNumber(megabytes(audio)) + " MB, exports " +
           text::formatNumber(megabytes(renders)) + " MB, older exports " + text::formatNumber(megabytes(history)) + " MB\n";
  }
  if (!now.home.original.empty()) {
    result["copyOf"] = files::toUtf8(now.home.original);
    out += "copy of: " + files::toUtf8(now.home.original) + "\n";
  }
  if (!now.home.borrowed.empty()) result["borrowedFiles"] = now.borrowed.size();
  if (!now.borrowed.empty()) {
    std::uint64_t bytes = 0;
    for (const auto& entry : now.borrowed)
      if (const auto size = std::filesystem::file_size(entry.second, ec); !ec) bytes += size;
    warnings.push_back("This project still plays " + std::to_string(now.borrowed.size()) + (now.borrowed.size() == 1 ? " file" : " files") +
                       " from another copy of the song, " + files::toUtf8(now.borrowed.front().second) +
                       (now.borrowed.size() == 1 ? "" : " for example") + "; " +
                       (bytes > Session::kMaxAdoptedAtSave ? "media.move copies them here (too much for a save, which would stop the window)."
                                                           : "project.save or media.move copies them here."));
  }
  result["drive"] = drive ? driveJson(*drive) : json(nullptr);

  const DriveInfo* recommended = recommendDrive(drives, projectDrive);
  result["drives"] = json::array();
  out += "drives:\n";
  for (const auto& each : drives) {
    result["drives"].push_back(driveJson(each));
    out += "  " + driveText(each) + (&each == recommended ? "  <- recommended for audio" : "") + "\n";
  }
  result["recommended"] = recommended == nullptr ? json(nullptr) : json(recommended->root);
  result["warnings"] = warnings;
  for (const auto& warning : warnings) out += "! " + warning + "\n";
  result["text"] = out;
  return result;
}

// --- media.set ------------------------------------------------------------------

// Creates the folder and proves that files can be written to it.
void requireWritableFolder(const std::filesystem::path& root) {
  std::error_code ec;
  if (std::filesystem::exists(root, ec) && !std::filesystem::is_directory(root, ec))
    throw CommandError(errc::invalid, files::toUtf8(root) + " is a file, not a folder", "Pass a folder, e.g. E:/MaxDaw Media.");
  try {
    files::createDirectories(root);
    const std::filesystem::path probe = root / files::fromUtf8("maxdaw-" + juce::Uuid().toString().toStdString() + ".part");
    files::writeTextAtomic(probe, "");
    std::filesystem::remove(probe, ec);
  } catch (const CommandError& e) {
    throw CommandError(errc::io, "Files cannot be written to " + files::toUtf8(root) + " (" + e.what() + ")",
                       "Choose a folder on another drive (media.info lists them), or check the folder's permissions.");
  }
}

json mediaSet(CommandContext& context, const json& params) {
  Session& session = context.session();
  const bool inProject = params.value("inProject", false);
  if (inProject == params.contains("root"))
    throw CommandError(errc::invalid, "media.set needs either root or inProject=true",
                       "media.set --root <folder>, or media.set --inProject to keep audio in the project folders.");
  if (media::configuredRoot().source == "env")
    throw CommandError(errc::state, "MAXDAW_MEDIA_DIR is set and wins over this setting",
                       "Change or remove that environment variable, then restart the host.");

  std::filesystem::path root;
  if (!inProject) {
    root = files::fromUtf8(params.at("root").get<std::string>()).lexically_normal();
    if (!root.has_filename() && root.has_relative_path()) root = root.parent_path();  // "E:/Audio/"
    // It is kept for every project and every host: "media" would be another folder for each.
    if (!root.is_absolute())
      throw CommandError(errc::invalid, "'" + params["root"].get<std::string>() + "' is not a full path",
                         "Pass the whole path with its drive, e.g. E:/MaxDaw Media. media.info lists the drives.");
    const Situation before = situationOf(session);
    for (const char* folder : kFolders)
      if (!before.directory.empty() && isInside(root, before.directory / folder))
        throw CommandError(errc::invalid, files::toUtf8(root) + " is inside the project's own " + folder + " folder",
                           "Choose a folder outside the project, best on another SSD: media.info lists the drives.");
    requireWritableFolder(root);
  }
  media::configureRoot(root);
  session.callOnMainThread([&] { session.mediaMoved(); });

  const Situation now = situationOf(session);
  json result = {{"root", root.empty() ? json(nullptr) : json(files::toUtf8(root))}};
  const std::filesystem::path home = root.empty() ? now.directory : root;
  if (!now.directory.empty()) {
    result["dir"] = files::toUtf8(now.destination());
    result["toMoveMb"] = megabytes(bytesToMove(now));
  }
  if (const auto drive = home.empty() ? std::nullopt : driveOf(home)) {
    result["freeGb"] = gigabytes(drive->freeBytes);
    result["ssd"] = drive->ssd ? json(*drive->ssd) : json(nullptr);
  }
  result["warnings"] = home.empty() ? std::vector<std::string>() : warningsAbout(now, home, listDrives());
  return result;
}

// --- media.move -----------------------------------------------------------------

bool exportRuns(const CommandContext& context) {
  return context.engine() != nullptr && context.engine()->renderer() != nullptr && context.engine()->renderer()->exportStatus().active;
}

json movedResult(const files::VerifiedMove& move, std::size_t count, std::uint64_t bytes) {
  json kept = json::array();
  for (const auto& file : move.kept()) kept.push_back({{"file", files::toUtf8(file.file)}, {"reason", file.reason}});
  json result = {{"movedFiles", count}, {"movedMb", megabytes(bytes)}, {"kept", std::move(kept)}};
  if (move.copies() > 0) result["copiedFiles"] = move.copies();
  return result;
}

bool sameFile(const std::string& named, const std::filesystem::path& file) {
  std::error_code ec;
  return std::filesystem::equivalent(files::fromUtf8(named), file, ec);
}

// What is known by its full path would not be found at another place. Samplers that play one
// file are pointed at its copy (Session::repointSamplers); `alsoThose`: that was done, so
// one that still names the original needs it.
files::VerifiedMove::ReasonToKeep fullPathsIn(const Situation& now, bool alsoThose) {
  return [now, alsoThose](const std::filesystem::path& file) -> std::string {
    for (const auto& clip : now.clips)
      if (files::fromUtf8(clip).is_absolute() && sameFile(clip, file)) return "a clip names it by its full path";
    for (const auto& sampler : now.samplers)
      if (sampler.folder ? isInside(file.parent_path(), files::fromUtf8(sampler.path))
                         : (sampler.removed || alsoThose) && sameFile(sampler.path, file))
        return sampler.removed ? "a sampler that undo can bring back plays it" : "a sampler plays it";
    return {};
  };
}

// A folder that was another project's, which is gone: what this one uses is its own, the rest
// may be somebody's recordings. fullPathsIn() knows neither. That project may only have been
// moved to another drive: below a media root it finds its recordings by the name of the song,
// in the folder of this project it does not, so what this one uses stays for it too. What was
// written after the folder changed hands is no more that project's than any other file.
std::string foreignIn(const Situation& now, const std::set<std::string>& used, const std::filesystem::path& file) {
  for (const auto& [place, project, at] : now.home.takenOver) {
    if (!isInside(file, place)) continue;
    if (juce::File(juce::String::fromUTF8(files::toUtf8(file).c_str())).getLastModificationTime().toMilliseconds() > at) continue;
    const std::string from = "it was recorded or exported in " + files::toUtf8(project) + ", which is gone";
    if (used.count(files::nameKey(file)) == 0) return from + ", and this project does not use it: delete it here when nobody needs it";
    if (now.root.empty()) return from + " but may only have been moved, and would need it: delete it here when nobody needs it";
  }
  return {};
}

// Without a media root only the project folder is looked at: what a clip plays has to be
// there before the other folder is given up. (Audio may be imported during the copying.
// This runs on the message thread; contents were compared when the copying began.)
void requireClipsAt(const Session& session, const std::filesystem::path& destination) {
  std::error_code ec;
  for (const auto& file : session.audioFiles(/*history=*/true)) {
    if (!files::staysInside(file)) continue;
    const std::filesystem::path played = session.resolvePath(file);
    if (std::filesystem::is_regular_file(played, ec) && !std::filesystem::is_regular_file(destination / files::fromUtf8(file), ec))
      throw CommandError(errc::state, file + " was added while the audio was being copied, or cannot be copied",
                         "Every original is still in its place. Run media.move again; if it stays like this, copy " +
                             files::toUtf8(played) + " to " + files::toUtf8(destination) + " yourself.");
  }
}

json mediaMove(CommandContext& context, const json& params) {
  Session& session = context.session();
  const Situation now = situationOf(session, /*again=*/true);
  if (now.directory.empty())
    throw CommandError(errc::state, "The project has no folder yet, so there is nothing to move", "Save it first: project.save --dir <directory>.");
  const std::filesystem::path destination = now.destination();
  if (!now.root.empty()) media::requireAvailable(destination);
  if (!now.home.settled)
    throw CommandError(errc::io, "It could not be written down that " + files::toUtf8(now.home.folder) + " is this project's media folder",
                       "Check that the drives of the project and of the media folder can be written, then run media.move again.");

  // Two moves into one folder at once, by this host or another one, would write the same
  // ".part" files.
  const std::string id = media::idForDirectory(destination);
  juce::InterProcessLock lock(juce::String::fromUTF8(("MaxDawMediaMove-" + id.substr(id.rfind('-') + 1)).c_str()));
  if (!lock.enter(0))
    throw CommandError(errc::state, "This project's audio is being moved already", "Wait until that has finished, then run media.move again.");
  const juce::ScopeGuard unlock{[&] { lock.exit(); }};

  std::vector<files::VerifiedMove::Folder> folders;
  std::vector<std::filesystem::path> sources;
  std::error_code ec;
  for (const auto& place : now.own()) {
    if (place == destination || std::filesystem::equivalent(place, destination, ec) || !std::filesystem::is_directory(place, ec)) continue;
    sources.push_back(place);
    const bool takenOver = std::any_of(now.home.takenOver.begin(), now.home.takenOver.end(), [&](const auto& entry) { return entry.place == place; });
    for (const char* folder : kFolders)
      folders.push_back({place / folder, destination / folder, /*renameOnConflict=*/folder != std::string_view(Session::kAudioDir),
                         /*copyKept=*/takenOver});
  }
  // What a copy of a project plays from the other one's folder. Only this, and only copied.
  std::vector<files::VerifiedMove::Copy> copies;
  for (const auto& [file, from] : now.borrowed) copies.push_back({from, (destination / files::fromUtf8(file)).lexically_normal()});
  if (now.root.empty() && sources.empty() && copies.empty())
    throw CommandError(errc::state, "No media folder is set, and this project's audio is in its own folder already",
                       "Choose where audio is kept first: media.set --root <folder>. media.info recommends a drive.");

  // Files known by name: what clips play. What samplers play is used too, but may be renamed.
  std::set<std::string> played;
  for (const auto& clip : now.clips)
    if (files::staysInside(clip)) played.insert(files::nameKey(media::resolve(now.directory, now.home.folder, clip)));
  std::set<std::string> used = played;
  for (const auto& sampler : now.samplers)
    if (!sampler.folder) used.insert(files::nameKey(files::fromUtf8(sampler.path)));
  const auto reasonsIn = [&used, before = now](const Situation& situation, bool alsoThose) -> files::VerifiedMove::ReasonToKeep {
    return [&used, before, fullPath = fullPathsIn(situation, alsoThose)](const std::filesystem::path& file) {
      const std::string reason = fullPath(file);
      return !reason.empty() ? reason : foreignIn(before, used, file);
    };
  };
  files::VerifiedMove move(std::move(folders), reasonsIn(now, /*alsoThose=*/false), copies,
                           [&](const std::filesystem::path& file) { return played.count(files::nameKey(file)) != 0; });
  if (params.at("dryRun").get<bool>()) {
    json result = movedResult(move, move.files(), move.bytes());
    result["dryRun"] = true;
    return result;
  }

  // Going back into the project folder the clips play what is in the media folder; with
  // another file of that name in the project they would change to that one.
  if (now.root.empty()) {
    const auto conflict = std::find_if(move.kept().begin(), move.kept().end(), [](const auto& file) { return file.conflict; });
    if (conflict != move.kept().end()) {
      const std::string folder = files::toUtf8(conflict->file.parent_path().filename());
      throw CommandError(errc::state, "The project folder already has another file named " + files::toUtf8(conflict->file.filename()) +
                                          " in " + folder + ", so nothing was moved",
                         "Take that one out of " + files::toUtf8(destination / files::fromUtf8(folder)) + " (or rename it), then run media.move again.");
    }
  }

  const std::filesystem::path emptied =
      now.root.empty() && now.home.folder != now.directory ? now.home.folder : std::filesystem::path();
  if (move.files() + move.copies() > 0) {
    move.copy([&](double fraction, const std::string& message) {
      context.progress(fraction * 0.98, message);
      return !session.commentFeed().isShutdown();  // the host is quitting
    });
    // Everything that plays, shows or exports from now on uses the copies. An export that
    // began since the command was let through still reads the originals: it goes first.
    for (bool switched = false; !switched;) {
      while (exportRuns(context)) {
        context.progress(0.98, "waiting for the export to finish");
        if (session.commentFeed().isShutdown())
          throw CommandError(errc::cancelled, "Moving the audio was stopped", "Every original is still in its place. Run media.move again to go on.");
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
      }
      session.callOnMainThread([&] {
        if (exportRuns(context)) return;
        if (session.directory() != now.directory || session.mediaRoot() != now.root || session.mediaHome().folder != now.home.folder)
          throw CommandError(errc::state, "Another project was opened, or another media folder chosen, while the audio was being copied",
                             "Every original is still in its place. Open the project and run media.move again.");
        if (now.root.empty()) requireClipsAt(session, destination);
        // The project's folder below the media root has its name in project.json: without
        // it, a clone made with Git would not find the audio.
        session.storeMediaId();
        session.repointSamplers([&](const std::string& path) { return files::toUtf8(move.copyOf(files::fromUtf8(path))); });
        const Situation after = readSituation(session);
        const auto stillThere = [&](const Session::SamplerFile& sampler) {
          return !sampler.folder && !sampler.removed && !move.copyOf(files::fromUtf8(sampler.path)).empty();
        };
        if (after.clips != now.clips || after.samplers.size() != now.samplers.size() ||
            std::any_of(after.samplers.begin(), after.samplers.end(), stillThere))
          move.keep(reasonsIn(after, /*alsoThose=*/true));
        session.mediaMoved(emptied);
        switched = true;
      });
    }
    context.progress(0.98, "removing the originals");
    move.removeOriginals(std::chrono::milliseconds(2000));
  }
  // The project's folder below a former root, when nothing is left in it, or nothing of its own.
  for (const auto& source : sources)
    if (source != now.directory) media::removeIfEmpty(source);
  bool left = false;
  for (const auto& entry : now.home.takenOver)
    if (std::find(sources.begin(), sources.end(), entry.place) != sources.end()) {
      media::leaveBehind(entry.place);
      left = true;
    }
  if (!emptied.empty() || left)
    session.callOnMainThread([&] {
      if (session.directory() == now.directory) session.mediaMoved(emptied);
    });
  return movedResult(move, move.movedFiles(), move.movedBytes());
}

}  // namespace

void registerMediaCommands(CommandRegistry& registry) {
  {
    CommandSpec spec;
    spec.name = "media.info";
    spec.summary = "Where audio and exports are kept, how much, and which drives have room";
    spec.details =
        "The media folder is where the big files live, away from the project folder that goes into Git: one folder per "
        "project below 'root' (null: none is set, audio stays in the project folders), with audio/, renders/ (exports) "
        "and history/ (older exports kept by render keepPrevious). Returns {root, source (env|settings), dir (this "
        "project's), available, audioMb, rendersMb, historyMb, inProjectMb (still inside the project folder), toMoveMb "
        "(what media.move would move), drive, drives: [{root, label, freeGb, totalGb, ssd (null = the disk does not "
        "say), bus, external?}], recommended (a drive root: a separate SSD with room), warnings, text}; --text prints it "
        "readably. A project folder that is a copy of another one (made in Explorer, saved from it with project.save "
        "--dir, or a second Git clone or worktree) has a media folder of its own; copyOf is then the other project's "
        "folder. Files that only another copy of the song has, or the same folder in another worktree of the Git "
        "repository, are played from there, also those that came with a merge: borrowedFiles counts them. They are only "
        "read; media.move copies them, and so does project.save when they are not more than 200 MB. Do that before the "
        "other one is deleted. Clones without a media folder do not find each other's audio: copy it.";
    spec.params = schema::none();
    spec.thread = CommandThread::Worker;
    spec.examples = {"maxdaw media.info --text"};
    registry.add(std::move(spec), mediaInfo);
  }
  {
    CommandSpec spec;
    spec.name = "media.set";
    spec.summary = "Choose the folder where audio and exports are kept, best on another SSD";
    spec.details =
        "For every project on this computer; other computers have their own. Creates the folder and checks that it can "
        "be written. Nothing is moved: audio that is elsewhere is still found, new recordings, imports and exports go to "
        "the new folder, and media.move takes one project's files there. inProject=true goes back to keeping audio in "
        "each project's folder. Returns {root, dir, toMoveMb, freeGb, ssd, warnings}. E_STATE when the environment "
        "variable MAXDAW_MEDIA_DIR is set: it wins.";
    spec.params = schema::object({
        schema::path("root", "The folder, e.g. E:/MaxDaw Media; created when missing").nonEmpty(),
        schema::boolean("inProject", "Instead of root: keep audio in the project folders").def(false),
    });
    spec.thread = CommandThread::Worker;
    spec.lockedByExport = true;
    spec.examples = {"maxdaw media.set --root \"E:/MaxDaw Media\"", "maxdaw media.set --inProject"};
    registry.add(std::move(spec), mediaSet);
  }
  {
    CommandSpec spec;
    spec.name = "media.move";
    spec.summary = "Move the open project's audio and exports to its media folder, safely";
    spec.details =
        "Takes audio/, renders/ and history/ from the project folder, and from its folder below an earlier media folder, "
        "to where media.set says. Each file is copied, compared byte for byte, and only when all copies are good are the "
        "originals deleted; stopped at any moment nothing is lost, and running it again goes on. Links are not followed. "
        "Built-in samplers that play a moved file play the copy from then on; third-party samplers keep the full path of "
        "their samples where MaxDaw cannot see it, so do not move files they play from audio/. "
        "Returns {movedFiles, movedMb, copiedFiles?, kept: [{file, reason}]}: 'kept' files stay where they are, for "
        "example audio whose name another file has there, a file still in use, or what a project that is gone left in the "
        "media folder and this copy of it does not use (all of it, on the way back into the project folder); copiedFiles counts "
        "what is at both places afterwards, such as audio of another project that this one, a copy of it, plays. dryRun=true "
        "only tells what would be moved. Needs free space for the copies.";
    spec.params = schema::object({schema::boolean("dryRun", "Change nothing, only tell what would be moved").def(false)});
    spec.thread = CommandThread::Worker;
    spec.lockedByExport = true;
    spec.examples = {"maxdaw media.move --dryRun", "maxdaw media.move"};
    registry.add(std::move(spec), mediaMove);
  }
}

}  // namespace maxdaw
