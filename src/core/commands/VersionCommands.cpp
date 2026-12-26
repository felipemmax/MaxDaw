#include <algorithm>
#include <cstdlib>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <system_error>

#include <juce_core/juce_core.h>

#include "core/commands/CoreCommands.h"
#include "core/commands/Schema.h"
#include "core/model/ProjectJson.h"
#include "core/model/Validation.h"
#include "core/util/Files.h"
#include "core/util/Git.h"
#include "core/util/Text.h"

// version.*: versions of the open project, kept as commits of a Git repository.
//
// The repository is the one the project folder is in, or a new one in the folder. It may
// hold the user's other work, so these commands touch only MaxDaw's own files of this one
// folder, commit nothing else that is staged, and never push, pull or change branches.
// They are Worker commands: git runs off the message thread, which is visited only to
// save the project and to load a restored one.

namespace maxdaw {

namespace {

constexpr const char* kProjectFile = "project.json";
constexpr const char* kStateDir = Session::kPluginStateDir;
// What makes a version. .gitignore and .gitattributes are committed along with it, but a
// change to them alone is no version of the song.
const std::vector<std::string> kSongFiles = {kProjectFile, kStateDir};
const std::vector<std::string> kCommittedFiles = {kProjectFile, kStateDir, ".gitignore", ".gitattributes"};

constexpr int kRepositoryWaitMs = 30000;

// One version at a time per repository, which can hold the songs of several MaxDaws. Any other
// git at work there makes ours fail with "index.lock" (E_STATE).
class RepositoryTurn {
 public:
  explicit RepositoryTurn(const std::filesystem::path& repositoryRoot)
      : inProcess_(mutex()), lock_(juce::String("MaxDawVersions:" + std::to_string(std::hash<std::string>{}(files::nameKey(repositoryRoot.lexically_normal()))))) {
    if (!lock_.enter(kRepositoryWaitMs))
      throw CommandError(errc::state, "Another MaxDaw is still at work on the versions in " + files::toUtf8(repositoryRoot),
                         "Nothing was written; try again in a moment.");
  }
  ~RepositoryTurn() { lock_.exit(); }
  RepositoryTurn(const RepositoryTurn&) = delete;
  RepositoryTurn& operator=(const RepositoryTurn&) = delete;

 private:
  static std::mutex& mutex() {
    static std::mutex mutex;
    return mutex;
  }
  std::lock_guard<std::mutex> inProcess_;
  juce::InterProcessLock lock_;
};

std::vector<std::string> withPaths(std::vector<std::string> args, const std::vector<std::string>& paths) {
  args.push_back("--");
  args.insert(args.end(), paths.begin(), paths.end());
  return args;
}

std::string firstLine(const std::string& text) { return text.substr(0, text.find('\n')); }

std::filesystem::path projectDirectory(CommandContext& context) {
  std::filesystem::path directory;
  bool isHumans = false;
  context.session().callOnMainThread([&] {
    directory = context.session().directory();
    isHumans = context.session().heldByHuman() && !context.caller().isHuman();
  });
  if (directory.empty())
    throw CommandError(errc::state, "The project has no folder yet, so it can have no versions",
                       isHumans ? "Ask the human where to keep it, or let them save it (File > Save project); then project.save --dir <that folder>."
                                : "Save it first: project.save --dir <directory>.");
  return directory;
}

// git looks into a repository inside ours with that one's configuration, which may name
// programs to run (see Git). MaxDaw never makes one there.
void requireNoRepositoryInside(const std::filesystem::path& directory) {
  std::error_code ec;
  std::filesystem::recursive_directory_iterator it(directory / kStateDir, ec);
  for (const std::filesystem::recursive_directory_iterator end; !ec && it != end; it.increment(ec))
    if (text::toLower(files::toUtf8(it->path().filename())) == ".git")
      throw CommandError(errc::state, files::toUtf8(it->path().parent_path()) + " is a Git repository of its own, so its files cannot be part of a version",
                         "Take " + files::toUtf8(it->path()) + " away, then try again.");
}

// The repository versions of this folder go into; nullopt when it has to be created.
std::optional<GitRepository> repositoryOf(const Git& git) {
  requireNoRepositoryInside(git.directory());
  auto repository = findRepository(git);
  // A folder that the repository around it ignores (a scratch folder, a "songs/" kept out
  // on purpose) is not meant to be in that one.
  if (repository && !repository->prefix.empty() &&
      git.run({"--no-literal-pathspecs", "check-ignore", "--quiet", "--", kProjectFile}).ok())
    return std::nullopt;
  return repository;
}

void requireReady(const GitRepository& repository) {
  const std::string where = files::toUtf8(repository.root);
  if (!repository.unfinished.empty())
    throw CommandError(errc::state, "The repository " + where + " is in the middle of a " + repository.unfinished,
                       "Finish it or give it up in git (git status says how), then try again. The project itself was not touched.");
  if (repository.branch.empty())
    throw CommandError(errc::state, "The repository " + where + " has an old commit checked out and no branch, so a new version would get lost",
                       "Go back to a branch first (git switch <branch>) or make one (git switch -c <name>), then try again.");
}

// "name <name@maxdaw.local>" for an agent; the user's own git identity for the human, and
// for everybody a stand-in where git has none, which would make the commit fail.
Git::Environment identityFor(const CallerInfo& caller, const Git& git) {
  std::string address;
  for (const char c : text::toLower(caller.name))
    address += (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_' ? c : '-';
  address = (address.empty() ? caller.kind : address) + "@maxdaw.local";
  const std::string name = caller.name.empty() ? caller.kind : caller.name;

  Git::Environment environment;
  if (!caller.isHuman() || !git.run({"var", "GIT_AUTHOR_IDENT"}).ok()) {
    environment.emplace_back("GIT_AUTHOR_NAME", name);
    environment.emplace_back("GIT_AUTHOR_EMAIL", address);
  }
  if (!git.run({"var", "GIT_COMMITTER_IDENT"}).ok()) {
    environment.emplace_back("GIT_COMMITTER_NAME", caller.isHuman() ? name : "MaxDaw");
    environment.emplace_back("GIT_COMMITTER_EMAIL", caller.isHuman() ? address : "maxdaw@maxdaw.local");
  }
  return environment;
}

// The filter that git would pass each of `files` (paths from the project folder on) through,
// as the .gitattributes say; without those that have none. Throws E_STATE when one of them
// would be left out, see Git::runsFilter.
std::map<std::string, std::string> filtersOf(const Git& git, const std::set<std::string>& files) {
  std::string names;
  for (const auto& file : files) names += file + std::string(1, '\0');
  std::map<std::string, std::string> filters;
  if (names.empty()) return filters;
  const auto answers = splitNul(git.requireRaw({"check-attr", "-z", "--stdin", "filter"}, names));  // path, "filter", value
  for (std::size_t i = 0; i + 2 < answers.size(); i += 3) {
    const std::string& filter = answers[i + 2];
    if (filter == "unspecified" || filter == "unset" || filter == "set") continue;
    if (!git.runsFilter(filter))
      throw CommandError(errc::state,
                         "Git is told to pass " + answers[i] + " through the filter '" + filter +
                             "', which only the repository names or nobody has set up, so MaxDaw does not run it",
                         "Nothing was written: without the filter, what it may be meant to encrypt would be readable in the repository. "
                         "Use git itself for the versions of this project: project.save, then git add and git commit.");
    filters[answers[i]] = filter;
  }
  return filters;
}

// What commitProject would put into the repository after a save.
std::set<std::string> filesToCommit(const std::filesystem::path& directory, const Project& project) {
  std::set<std::string> files;
  std::error_code ec;
  for (const auto& name : kCommittedFiles) {
    if (name != kStateDir) files.insert(name);
  }
  project.forEachSlot([&](const PluginSlot& slot) { files.insert(std::string(kStateDir) + "/" + slot.id + ".bin"); });
  std::filesystem::recursive_directory_iterator it(directory / kStateDir, ec);
  for (const std::filesystem::recursive_directory_iterator end; !ec && it != end; it.increment(ec))
    if (it->is_regular_file(ec)) files.insert(files::toUtf8(it->path().lexically_relative(directory)));
  return files;
}

struct Commit {
  std::string id;  // short
  std::size_t files = 0;
};

// Commits MaxDaw's files as they are on disk; nullopt when none differs from the last
// commit. Whatever else is staged stays staged.
std::optional<Commit> commitProject(const Git& git, const CallerInfo& caller, const std::string& message) {
  // git refuses a name that is neither on disk nor in the repository.
  const auto anyIn = [](const std::vector<std::string>& names, const std::string& file) {
    return std::any_of(names.begin(), names.end(), [&](const std::string& name) { return name == file || name.rfind(file + "/", 0) == 0; });
  };
  const auto tracked = splitNul(git.requireRaw(withPaths({"ls-files", "-z"}, kCommittedFiles)));
  std::vector<std::string> present;
  std::error_code ec;
  for (const auto& file : kCommittedFiles)
    if (anyIn(tracked, file) || std::filesystem::exists(git.directory() / files::fromUtf8(file), ec)) present.push_back(file);
  // --force: a rule like "*.bin", common in a global .gitignore, would silently leave the
  // sounds of the plugins out of every version.
  git.require(withPaths({"add", "--all", "--force"}, present));

  // --relative: names from the project folder on, not from the top of the repository.
  const auto changed = splitNul(git.requireRaw(withPaths({"diff", "--cached", "--name-only", "--no-renames", "--no-ext-diff",
                                                          "--no-textconv", "--ignore-submodules=all", "--relative", "-z"},
                                                         present)));
  if (changed.empty()) return std::nullopt;
  // `commit --only` refuses a path in which git knows no file, such as an empty plugin-state/.
  std::vector<std::string> paths;
  for (const auto& file : present)
    if (anyIn(changed, file)) paths.push_back(file);
  // No signature: a signing key may ask for its password in a window nobody expects.
  git.require(withPaths({"commit", "--quiet", "--only", "--no-gpg-sign", "--cleanup=whitespace", "--file=-"}, paths), message,
              identityFor(caller, git));
  return Commit{git.require({"rev-parse", "--short", "HEAD"}), changed.size()};
}

struct Saved {
  std::filesystem::path directory;
  GitRepository repository;
  std::string projectText;  // project.json as it was saved
  std::optional<Commit> commit;
  std::string last;  // the newest version now
  std::vector<std::string> problems;  // Session::SaveReport
  bool created = false;
};

// Id of the newest commit that changed the song at or before `from`; "" when there is none.
std::string lastVersion(const Git& git, const std::string& from = "HEAD", bool full = false) {
  const Git::Result found =
      git.run(withPaths({"log", "-1", std::string("--format=") + (full ? "%H" : "%h"), from}, kSongFiles));
  return found.ok() ? firstLine(found.out) : std::string();
}

// Saves the project in git's folder and commits it to `repository`, or to a new one there.
// `overwrite`: also when the files changed on disk meanwhile. The caller has the RepositoryTurn.
Saved saveVersion(CommandContext& context, const Git& git, std::optional<GitRepository> repository, const std::string& message, bool overwrite) {
  Saved saved;
  saved.directory = git.directory();
  if (repository) {
    requireReady(*repository);
    filtersOf(git, filesToCommit(saved.directory, *context.session().snapshotOnMainThread()));
  }

  context.session().callOnMainThread([&] {
    if (context.session().directory() != saved.directory)
      throw CommandError(errc::state, "Another project was opened meanwhile", "Nothing was saved; try again.");
    saved.problems = context.session().save({}, {.overwrite = overwrite}).problems;
    saved.projectText = files::readText(saved.directory / kProjectFile);
  });
  if (!repository) {
    std::vector<std::string> init = {"init", "--quiet"};
    if (git.run({"config", "--get", "init.defaultBranch"}).out.empty()) init.push_back("--initial-branch=main");
    git.require(init);
    repository = findRepository(git);
    saved.created = true;
  }
  if (repository) saved.repository = *repository;
  saved.commit = commitProject(git, context.caller(), message);
  saved.last = saved.commit ? saved.commit->id : lastVersion(git);
  return saved;
}

std::string requiredMessage(const json& params) {
  std::string message = params.at("message").get<std::string>();
  if (message.find_first_not_of(" \t\r\n") == std::string::npos)
    throw CommandError(errc::invalid, "version.save: the message is empty", "Say in a few words what changed, e.g. \"New bridge\".");
  return message;
}

// --- version.save ---------------------------------------------------------------

json versionSave(CommandContext& context, const json& params) {
  const std::string message = requiredMessage(params);
  context.progress(0, "saving a version");
  const Git git(projectDirectory(context));
  const auto repository = repositoryOf(git);
  const RepositoryTurn turn(repository ? repository->root : git.directory());
  const Saved saved = saveVersion(context, git, repository, message, params.at("overwrite").get<bool>());
  json result = json::object();
  if (saved.commit) {
    result = {{"commit", saved.commit->id},
              {"message", firstLine(message)},
              {"files", saved.commit->files},
              {"repo", files::toUtf8(saved.repository.root)},
              {"branch", saved.repository.branch}};
    if (saved.created) result["created"] = true;
  } else {
    result["changed"] = false;
    if (!saved.last.empty()) result["commit"] = saved.last;
  }
  if (!saved.problems.empty()) result["problems"] = saved.problems;
  return result;
}

// --- version.list ---------------------------------------------------------------

struct Version {
  std::string id;
  std::string date;  // ISO 8601, when it was saved
  std::string by;
  std::string message;
};

std::vector<Version> versionsOf(const Git& git, int limit) {
  std::vector<Version> versions;
  const std::string records =
      git.requireRaw(withPaths({"log", "-z", "-n", std::to_string(limit), "--format=%h%x1f%aI%x1f%an%x1f%s"}, kSongFiles));
  for (const auto& record : splitNul(records)) {
    std::vector<std::string> fields;
    for (std::size_t start = 0; fields.size() < 3;) {
      const std::size_t end = record.find('\x1f', start);
      if (end == std::string::npos) break;
      fields.push_back(record.substr(start, end - start));
      start = end + 1;
    }
    if (fields.size() < 3) continue;
    const std::size_t message = fields[0].size() + fields[1].size() + fields[2].size() + 3;
    versions.push_back({fields[0], fields[1], fields[2], record.substr(message)});
  }
  return versions;
}

// "2026-07-24T18:05:33-03:00" -> "2026-07-24 18:05"
std::string readableDate(const std::string& iso) {
  std::string date = iso.substr(0, 16);
  if (date.size() > 10) date[10] = ' ';
  return date;
}

// The contents of `objects` (anything that names one, without line breaks), in their order;
// nullopt for one that is not there. A single git process.
std::vector<std::optional<std::string>> contentsOf(const Git& git, const std::vector<std::string>& objects) {
  std::vector<std::optional<std::string>> contents(objects.size());
  if (objects.empty()) return contents;
  std::string input;
  for (const auto& object : objects) input += object + "\n";
  const std::string out = git.requireRaw({"cat-file", "--batch"}, input);
  std::size_t at = 0;
  for (auto& content : contents) {
    // "<id> blob <size>\n<content>\n", or "<object> missing\n"
    const std::size_t lineEnd = out.find('\n', at);
    if (lineEnd == std::string::npos) break;
    const std::string header = out.substr(at, lineEnd - at);
    at = lineEnd + 1;
    const std::size_t type = header.find(' ');
    if (type == std::string::npos || header.compare(type, 6, " blob ") != 0) continue;
    const auto size = static_cast<std::size_t>(std::strtoull(header.c_str() + type + 6, nullptr, 10));
    if (out.size() - at < size) break;
    content = out.substr(at, size);
    at += size + 1;
  }
  return contents;
}

// Where the versions of this project are that were made before its folder got another name (or
// place) in the repository: "Abertura", from its top on; "" when it was not renamed. git does
// not know: it sees one song that is gone and a new one. The media id says that they are one.
std::string formerFolder(const Git& git, const GitRepository& repository, const std::string& mediaId) {
  if (mediaId.empty()) return {};
  const std::string top = files::toUtf8(repository.root);
  std::vector<std::string> gone, objects;
  for (const auto& file : splitNul(git.run({"-C", top, "ls-files", "-z", "--deleted"}).out)) {
    const std::filesystem::path path = files::fromUtf8(file);
    if (path.filename() != kProjectFile || !path.has_parent_path() || file.find('\n') != std::string::npos) continue;
    gone.push_back(file);
    objects.push_back(":" + file);
  }
  const std::string quotedId = json(mediaId).dump();
  const auto projects = contentsOf(git, objects);
  for (std::size_t i = 0; i < gone.size(); ++i) {
    if (!projects[i] || projects[i]->find(quotedId) == std::string::npos) continue;
    const json project = json::parse(*projects[i], nullptr, /*allow_exceptions=*/false, /*ignore_comments=*/true);
    if (!project.is_object() || project.value("media", json()) != mediaId) continue;
    // A copy of the song has its id too. One that was deleted was there together with this
    // folder; a former name was not.
    const std::string last = firstLine(git.run({"-C", top, "log", "-1", "--format=%H", "--", gone[i]}).out);
    if (last.empty() || git.run({"cat-file", "-e", last + ":" + repository.prefix + kProjectFile}).ok()) continue;
    return files::toUtf8(files::fromUtf8(gone[i]).parent_path());
  }
  return {};
}

std::string renamedHint(const std::string& former) {
  return "Older versions are under " + former + ", the former name of this folder: give it that name again to restore one.";
}

json versionList(CommandContext& context, const json& params) {
  const std::filesystem::path directory = projectDirectory(context);
  bool dirty = false;
  std::string mediaId;
  context.session().callOnMainThread([&] {
    dirty = context.session().isDirty();
    mediaId = context.session().project().media;
  });
  const Git git(directory);
  const auto repository = repositoryOf(git);
  if (!repository)
    return json{{"repo", nullptr}, {"branch", nullptr}, {"unsaved", true}, {"versions", json::array()},
                {"text", "No versions yet. version.save keeps the first one.\n"}};

  std::vector<Version> versions;
  if (repository->hasCommits) versions = versionsOf(git, params.at("limit").get<int>());
  const bool unsaved = dirty || versions.empty() ||
                       !git.requireRaw(withPaths({"--no-optional-locks", "status", "--porcelain", "-z", "--untracked-files=all",
                                                  "--ignore-submodules=all", "--ignored"},
                                                 kSongFiles))
                            .empty();
  json rows = json::array();
  std::string out = files::toUtf8(repository->root) + (repository->branch.empty() ? " (no branch)" : " (" + repository->branch + ")") + "\n";
  if (unsaved) out += "*        now               not saved as a version yet\n";
  for (const auto& version : versions) {
    rows.push_back({{"commit", version.id}, {"date", version.date}, {"by", version.by}, {"message", version.message}});
    out += version.id + "  " + readableDate(version.date) + "  " + version.by + ": " + version.message + "\n";
  }
  const std::string former = repository->hasCommits ? formerFolder(git, *repository, mediaId) : std::string();
  if (!former.empty()) out += renamedHint(former) + "\n";
  json result = {{"repo", files::toUtf8(repository->root)},
                 {"branch", repository->branch.empty() ? json(nullptr) : json(repository->branch)},
                 {"unsaved", unsaved},
                 {"versions", std::move(rows)},
                 {"text", out}};
  if (!former.empty()) result["formerFolder"] = former;
  return result;
}

// --- version.restore ------------------------------------------------------------

using StateFiles = std::map<std::string, std::string>;  // "plugin-state/p4.bin" -> content

struct Snapshot {
  std::string id;       // short
  std::string message;  // its first line
  Project project;
  StateFiles state;
};

[[noreturn]] void unknownVersion(const std::string& given) {
  throw CommandError(errc::notFound, "'" + given + "' is not a version of this project", "version.list shows them: pass one of its commits.");
}

// A file directly in plugin-state/ whose name is no path. What git hands out may come
// from a repository somebody else made, and it becomes a file name here.
bool isStateFile(const std::string& path) {
  const std::string prefix = std::string(kStateDir) + "/";
  return path.rfind(prefix, 0) == 0 && media::isValidId(path.substr(prefix.size()));
}

// The repository around the project may pass files through a filter: with Git LFS it holds
// a short note about each, and the content comes only out of the filter.
void undoFilters(const Git& git, const std::string& commit, StateFiles& contents) {
  std::set<std::string> names;
  for (const auto& entry : contents) names.insert(entry.first);
  for (const auto& [name, filter] : filtersOf(git, names)) contents[name] = git.requireRaw({"cat-file", "--filters", commit + ":./" + name});
}

// Reads a version without touching the working tree. `given` is user input: it is never
// read as an option, and has to name a commit that changed this project.
Snapshot readVersion(const Git& git, const std::string& given) {
  if (given.empty() || given.front() == '-') unknownVersion(given);
  const Git::Result resolved = git.run({"rev-parse", "--verify", "--quiet", "--end-of-options", given + "^{commit}"});
  if (!resolved.ok()) unknownVersion(given);
  const std::string commit = firstLine(resolved.out);
  if (lastVersion(git, commit, /*full=*/true) != commit) unknownVersion(given);

  // "<mode> <type> <object>\t<path>", paths relative to the project folder.
  std::vector<std::pair<std::string, std::string>> wanted;  // path, object
  for (const auto& entry : splitNul(git.requireRaw(withPaths({"ls-tree", "-r", "-z", commit}, kSongFiles)))) {
    const std::size_t tab = entry.find('\t');
    if (tab == std::string::npos || entry.rfind("100", 0) != 0) continue;  // a link or a submodule is none of our files
    const std::string path = entry.substr(tab + 1);
    if (path != kProjectFile && !isStateFile(path)) continue;
    const std::size_t object = entry.rfind(' ', tab) + 1;
    wanted.emplace_back(path, entry.substr(object, tab - object));
  }

  std::vector<std::string> objects;
  for (const auto& each : wanted) objects.push_back(each.second);
  auto contents = contentsOf(git, objects);
  Snapshot snapshot;
  for (std::size_t i = 0; i < wanted.size(); ++i) {
    if (!contents[i])
      throw CommandError(errc::io, "Cannot read " + wanted[i].first + " of version " + given + " from the repository",
                         "The repository may be damaged: run git fsck in " + files::toUtf8(git.directory()) + ". The project was not touched.");
    snapshot.state[wanted[i].first] = std::move(*contents[i]);
  }
  if (snapshot.state.count(kProjectFile) == 0) unknownVersion(given);  // the commit that removed it
  undoFilters(git, commit, snapshot.state);
  snapshot.project = parseProject(snapshot.state.extract(kProjectFile).mapped());
  requireValidProject(snapshot.project);
  const std::string about = git.require({"log", "-1", "--format=%h%x1f%s", commit});
  const std::size_t separator = about.find('\x1f');
  snapshot.id = about.substr(0, separator);
  snapshot.message = separator == std::string::npos ? std::string() : about.substr(separator + 1);
  return snapshot;
}

StateFiles stateOnDisk(const std::filesystem::path& directory, const std::set<std::string>& paths) {
  StateFiles state;
  std::error_code ec;
  for (const auto& path : paths)
    if (const auto file = directory / files::fromUtf8(path); std::filesystem::is_regular_file(file, ec)) state[path] = files::readText(file);
  return state;
}

// Makes `paths` hold exactly `state`: files it does not have are removed.
void writeState(const std::filesystem::path& directory, const std::set<std::string>& paths, const StateFiles& state) {
  files::createDirectories(directory / kStateDir);
  for (const auto& path : paths) {
    const std::filesystem::path file = directory / files::fromUtf8(path);
    if (const auto it = state.find(path); it != state.end()) {
      files::writeTextAtomic(file, it->second, files::Flush::ToDisk);
    } else {
      std::error_code ec;
      std::filesystem::remove(file, ec);  // one that stays is not referenced by the project
    }
  }
}

json versionRestore(CommandContext& context, const json& params) {
  Session& session = context.session();
  const std::filesystem::path directory = projectDirectory(context);
  const Git git(directory);
  const auto repository = repositoryOf(git);
  if (!repository || !repository->hasCommits)
    throw CommandError(errc::state, "This project has no versions yet", "version.save keeps the first one.");
  const RepositoryTurn turn(repository->root);
  requireReady(*repository);

  // Everything that can fail about the old version fails before anything is changed.
  context.progress(0, "reading the version");
  Snapshot target = readVersion(git, params.at("commit").get<std::string>());

  context.progress(0.3, "keeping the present state as a version");
  const Saved backup = saveVersion(context, git, repository, "Before restoring " + target.id, params.at("overwrite").get<bool>());

  // Only files that are in the repository, as they are now, may be replaced or removed.
  std::set<std::string> paths;
  for (const auto& path : splitNul(git.requireRaw(withPaths({"ls-files", "-z"}, {kStateDir}))))
    if (isStateFile(path)) paths.insert(path);
  for (const auto& entry : target.state) paths.insert(entry.first);

  context.progress(0.5, "restoring " + target.id);
  bool changed = false;
  std::vector<std::string> warnings;
  session.callOnMainThread([&] {
    if (session.directory() != directory || session.isDirty() || files::readText(directory / kProjectFile) != backup.projectText)
      throw CommandError(errc::state, "The project was edited while its present state was being kept, so nothing was restored",
                         "Run version.restore again when nobody is editing.");
    // The registry let the command start, but an export may have begun since.
    if (context.engine() != nullptr && context.engine()->renderer() != nullptr && context.engine()->renderer()->exportStatus().active)
      throw CommandError(errc::state, "An audio export started meanwhile, so nothing was restored",
                         "Wait for it (render.status) and run version.restore again.");

    // Two things are not part of the version: where this computer keeps the audio, and
    // the id counter, so that an id handed out since never names something else.
    if (!session.project().media.empty()) target.project.media = session.project().media;
    target.project.nextId = std::max(target.project.nextId, session.project().nextId);
    const std::string wanted = serializeProject(target.project);
    const std::filesystem::path projectFile = directory / kProjectFile;
    const std::string previous = files::readText(projectFile);
    const StateFiles previousState = stateOnDisk(directory, paths);
    changed = wanted != previous || previousState != target.state;
    if (!changed) return;
    try {
      writeState(directory, paths, target.state);
      files::writeTextAtomic(projectFile, wanted, files::Flush::ToDisk);
    } catch (...) {
      // A full disk, a file somebody holds open: back to what was there.
      try {
        writeState(directory, paths, previousState);
        files::writeTextAtomic(projectFile, previous, files::Flush::ToDisk);
      } catch (const std::exception&) {
        // The version "Before restoring" has it all.
      }
      throw;
    }
    session.load(directory);
    warnings = session.missingSounds();
  });

  json result = {{"restored", target.id}, {"message", target.message}};
  if (backup.commit) result["backup"] = backup.commit->id;
  if (!changed) {
    result["changed"] = false;
    result["commit"] = backup.last;
    return result;
  }
  context.progress(0.9, "saving it as the newest version");
  try {
    const auto commit = commitProject(git, context.caller(), "Restore " + target.id + ": " + target.message);
    result["commit"] = commit ? commit->id : lastVersion(git);
  } catch (const CommandError& e) {
    // Restored it is; saying "failed" would make the caller do it again.
    result["commit"] = nullptr;
    warnings.insert(warnings.begin(), std::string("It is restored, but not saved as a version yet (run version.save): ") + e.what());
  }
  if (!warnings.empty()) result["warning"] = text::join(warnings, "\n");
  return result;
}

}  // namespace

void registerVersionCommands(CommandRegistry& registry) {
  const auto overwriteParam = [] {
    return schema::boolean("overwrite", "Keep the project as it is here, although its files changed on disk meanwhile").def(false);
  };
  {
    CommandSpec spec;
    spec.name = "version.save";
    spec.summary = "Save the project and keep it as a version (a Git commit)";
    spec.details =
        "Saves the project, then commits project.json, plugin-state/, .gitignore and .gitattributes of the project "
        "folder, and nothing else: other work in the same repository stays as it is, staged or not. Without a "
        "repository around the folder one is created in it (created: true). Audio and exports are never committed; "
        "they live in the media folder (media.info). An agent's version carries its own name, a human's the git "
        "identity of this computer. Never pushes and never changes branches; commits are not signed. Programs that a "
        "repository names do not run: hooks (not the user's global ones either), filters other than Git LFS, external "
        "diffs; when such a filter is meant for one of the project's files (git-crypt, say) this is E_STATE and nothing "
        "is written. Returns "
        "{commit, message, files, repo, branch, created?, problems?}, or {changed: false, commit, problems?} when nothing "
        "changed since the last version; problems as in project.save. E_STATE while a merge or rebase is unfinished, with no branch checked out, or when the project's "
        "files were changed on disk since it was opened or saved here (after a git pull, say): project.reload takes over "
        "what is there.";
    spec.params = schema::object({schema::str("message", "What is new, in a few words").required().nonEmpty(), overwriteParam()});
    spec.thread = CommandThread::Worker;
    spec.examples = {"maxdaw version.save --message \"Bridge with strings\""};
    registry.add(std::move(spec), versionSave);
  }
  {
    CommandSpec spec;
    spec.name = "version.list";
    spec.summary = "The versions of the project, newest first";
    spec.details =
        "Returns {repo, branch, unsaved, versions: [{commit, date, by, message}], text, formerFolder?}; --text prints one "
        "line per version. Only commits that changed this project count, whatever else the repository holds. unsaved: the "
        "project is not the same as its last version. repo is null before the first version.save. formerFolder: the "
        "project's folder had this name in the repository before, and its older versions are there; to restore one, give "
        "the folder that name again.";
    spec.params = schema::object({schema::integer("limit", "Maximum number of versions").def(20).min(1).max(1000)});
    spec.thread = CommandThread::Worker;
    spec.examples = {"maxdaw version.list --text"};
    registry.add(std::move(spec), versionList);
  }
  {
    CommandSpec spec;
    spec.name = "version.restore";
    spec.summary = "Go back to a version of the project; the present state is kept as one";
    spec.details =
        "First keeps the present state as a version (\"Before restoring <commit>\") when it differs from the last one, "
        "then puts project.json (comments included) and plugin-state/ back as they were, opens them (fresh undo "
        "history) and keeps the result as the newest version (\"Restore <commit>: ...\"). Nothing is lost, so a restore "
        "can itself be undone by restoring 'backup'. Audio files are not versioned: one deleted from the media folder "
        "since stays missing. Built-in samplers play their samples from where the project keeps them now. "
        "Returns {commit, restored, message, backup?, warning?}; warning also names recordings and samples that are not there. changed: false when the project already was like that. E_STATE "
        "like version.save. Repository hooks do not run.";
    spec.params = schema::object({schema::str("commit", "The version: a commit from version.list").required().nonEmpty(), overwriteParam()});
    spec.thread = CommandThread::Worker;
    spec.lockedByExport = true;
    spec.examples = {"maxdaw version.restore --commit 3fa2c1d"};
    registry.add(std::move(spec), versionRestore);
  }
}

}  // namespace maxdaw
