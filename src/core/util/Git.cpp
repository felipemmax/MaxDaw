#include "core/util/Git.h"

#include <algorithm>
#include <map>
#include <set>
#include <string_view>
#include <system_error>

#include "core/commands/CommandError.h"
#include "core/util/AppPaths.h"
#include "core/util/ChildProcess.h"
#include "core/util/Files.h"

namespace maxdaw {

namespace {

// Git LFS may have to fetch something.
constexpr std::chrono::milliseconds kTimeout{180000};
constexpr std::size_t kMaxMessage = 600;  // of what git says, in an error

std::filesystem::path findGit() {
  if (const auto found = findInPath("git")) return *found;
#if defined(_WIN32)
  // Installed after this program's parent was started, or without "add to PATH".
  for (const auto& [variable, folder] : {std::pair{"ProgramFiles", "Git/cmd"}, std::pair{"ProgramW6432", "Git/cmd"},
                                         std::pair{"LOCALAPPDATA", "Programs/Git/cmd"}}) {
    const std::string base = environmentVariable(variable);
    if (base.empty()) continue;
    const std::filesystem::path candidate = files::fromUtf8(base) / folder / "git.exe";
    std::error_code ec;
    if (std::filesystem::is_regular_file(candidate, ec)) return candidate;
  }
#endif
  throw CommandError(errc::unsupported, "Versions need Git, which is not installed on this computer",
                     "Install it from https://git-scm.com and try again; everything else in MaxDaw works without it.");
}

// "commit", past options like --no-optional-locks.
std::string commandIn(const std::vector<std::string>& args) {
  const auto found = std::find_if(args.begin(), args.end(), [](const std::string& arg) { return arg.rfind('-', 0) != 0; });
  return found == args.end() ? std::string("git") : "git " + *found;
}

std::string trimmed(std::string text) {
  while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
  return text;
}

// Where it is, as git sees it: a junction to a folder in a repository has no .git above it.
std::filesystem::path resolved(const std::filesystem::path& folder) {
  std::error_code ec;
  const std::filesystem::path real = std::filesystem::canonical(folder, ec);
  return ec ? folder : real;
}

// The nearest folder at or above `folder` that has a .git; "" when there is none.
std::filesystem::path topOfWorkTree(const std::filesystem::path& folder) {
  std::error_code ec;
  for (std::filesystem::path current = folder; !current.empty(); current = current.parent_path()) {
    if (std::filesystem::exists(current / ".git", ec)) return current;
    if (current == current.parent_path()) break;
  }
  return {};
}

// The path in one of git's one-line files, after `label`; "" when it is no such file. A
// relative one starts at the folder of the file.
std::filesystem::path pathIn(const std::filesystem::path& file, std::string_view label = {}) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(file, ec)) return {};
  try {
    std::string line = trimmed(files::readText(file));
    if (line.rfind(label, 0) != 0) return {};
    line.erase(0, label.size());
    line.erase(0, line.find_first_not_of(' '));
    if (line.empty()) return {};
    const std::filesystem::path path = (file.parent_path() / files::fromUtf8(line)).lexically_normal();
    return path.has_filename() ? path : path.parent_path();  // "../.." ends in a separator
  } catch (const CommandError&) {
    return {};
  }
}

bool startsWith(const std::string& text, std::string_view begin) { return text.rfind(begin, 0) == 0; }
bool endsWith(const std::string& text, std::string_view end) {
  return text.size() >= end.size() && text.compare(text.size() - end.size(), end.size(), end) == 0;
}

// Settings whose value git, or Git LFS, runs as a program in what version.* does. The name
// as `git config --list` prints it: section and last part in lower case.
bool namesProgram(const std::string& key) {
  for (const char* name : {"core.sshcommand", "core.askpass", "core.gitproxy", "core.alternaterefscommand", "diff.external", "gpg.program",
                           "lfs.standalonetransferagent"})
    if (key == name) return true;
  for (const auto& [section, name] :
       {std::pair{"filter.", ".clean"}, std::pair{"filter.", ".smudge"}, std::pair{"filter.", ".process"}, std::pair{"diff.", ".command"},
        std::pair{"diff.", ".textconv"}, std::pair{"merge.", ".driver"}, std::pair{"gpg.", ".program"}, std::pair{"credential.", "helper"},
        std::pair{"lfs.customtransfer.", ".path"}, std::pair{"lfs.extension.", ".clean"}, std::pair{"lfs.extension.", ".smudge"},
        std::pair{"lfs.", ".standalonetransferagent"}, std::pair{"remote.", ".uploadpack"}, std::pair{"remote.", ".vcs"},
        std::pair{"hook.", ".command"}})
    if (startsWith(key, section) && endsWith(key, name)) return true;
  return false;
}

// What `git lfs install --local` writes.
bool isGitLfs(const std::string& key, const std::string& value) {
  return (endsWith(key, ".clean") && value == "git-lfs clean -- %f") ||
         (endsWith(key, ".smudge") && (value == "git-lfs smudge -- %f" || value == "git-lfs smudge --skip -- %f")) ||
         (endsWith(key, ".process") && (value == "git-lfs filter-process" || value == "git-lfs filter-process --skip"));
}

}  // namespace

Git::Git(std::filesystem::path directory) : executable_(findGit()), directory_(std::move(directory)) { readConfiguration(); }

void Git::readConfiguration() {
  const Result listed = run({"config", "--show-scope", "--includes", "-z", "--list"});
  if (!listed.ok()) {
    if (listed.err.find("show-scope") != std::string::npos)
      throw CommandError(errc::unsupported, "The Git on this computer is too old for versions", "Install a new one from https://git-scm.com.");
    throw CommandError(errc::io, "git cannot read its configuration for " + files::toUtf8(directory_) + ": " + trimmed(listed.err),
                       "Correct the file it names, or try git config --list in that folder.");
  }
  // scope, "name\nvalue", scope, ... in the order git reads them: later ones win.
  std::map<std::string, std::vector<std::string>> users;  // what applies without the repository
  std::set<std::string> repositorys;
  const std::vector<std::string> parts = splitNul(listed.out);
  for (std::size_t i = 0; i + 1 < parts.size(); i += 2) {
    const std::size_t lineEnd = parts[i + 1].find('\n');
    const std::string key = parts[i + 1].substr(0, lineEnd);
    const std::string value = lineEnd == std::string::npos ? std::string() : parts[i + 1].substr(lineEnd + 1);
    if (!namesProgram(key)) continue;
    if (parts[i] != "local" && parts[i] != "worktree")
      users[key].push_back(value);
    else if (!(startsWith(key, "filter.") && isGitLfs(key, value)))
      repositorys.insert(key);
    else
      filterPrograms_.insert(key);
    // Hooks in the configuration, the user's too: see core.hooksPath.
    if (startsWith(key, "hook.")) repositorys.insert(key);
  }
  for (const auto& key : repositorys) {
    // git splits "-c name=value" at the first "=".
    if (key.find('=') != std::string::npos)
      throw CommandError(errc::state, "The repository of " + files::toUtf8(directory_) + " names a program to run in a way that cannot be switched off: " + key,
                         "MaxDaw runs no program that a repository names. Remove it: git config --unset-all \"" + key + "\".");
    if (startsWith(key, "hook.")) {
      overrides_.push_back(key.substr(0, key.rfind('.')) + ".enabled=false");
      continue;
    }
    const auto own = users.find(key);
    // Helpers add up, and an empty one forgets those before it.
    if (own == users.end() || startsWith(key, "credential.")) overrides_.push_back(key + "=");
    if (own != users.end())
      for (const auto& value : own->second) overrides_.push_back(key + "=" + value);
    else if (startsWith(key, "filter.")) {
      overrides_.push_back(key.substr(0, key.rfind('.')) + ".required=false");
      switchedOff_.insert(key);
    }
  }
  for (const auto& [key, values] : users)
    if (startsWith(key, "filter.") && !values.back().empty()) filterPrograms_.insert(key);
  for (const auto& key : switchedOff_) filterPrograms_.erase(key);
}

bool Git::runsFilter(const std::string& name) const {
  const auto in = [&](const std::set<std::string>& programs, const char* program) { return programs.count("filter." + name + "." + program) != 0; };
  bool known = false;
  for (const char* direction : {"clean", "smudge"}) {
    const bool runs = in(filterPrograms_, direction) || in(filterPrograms_, "process");
    if (!runs && (in(switchedOff_, direction) || in(switchedOff_, "process"))) return false;
    known = known || runs;
  }
  return known || name == "lfs";
}

Git::Result Git::run(const std::vector<std::string>& args, const std::string& input, const Environment& environment) const {
  std::vector<std::string> all = {"--no-pager", "--literal-pathspecs", "-C", files::toUtf8(directory_)};
  for (const char* setting : {
           "core.quotepath=false", "core.longpaths=true", "color.ui=false", "log.showSignature=false",
           "i18n.commitEncoding=UTF-8", "i18n.logOutputEncoding=UTF-8", "advice.addIgnoredFile=false",
           "core.fsmonitor=false", "submodule.recurse=false", "status.submoduleSummary=false", "diff.ignoreSubmodules=all",
           // Tidying up in the background would be ended together with the command (ChildProcess).
           "gc.auto=0", "maintenance.auto=false",
           // The sound of a plugin is no text whose line ends may be changed.
           "core.autocrlf=false", "core.safecrlf=false"})
    all.insert(all.end(), {"-c", setting});
  // A folder of ours that does not exist: no hooks.
  all.insert(all.end(), {"-c", "core.hooksPath=" + files::toUtf8(appDataDirectory() / "no-git-hooks")});
  for (const auto& setting : overrides_) all.insert(all.end(), {"-c", setting});
  all.insert(all.end(), args.begin(), args.end());

  ChildProcessOptions options;
  options.input = input;
  options.timeout = kTimeout;
  // Nothing here needs git to talk to another repository, and "ext::" would be a program.
  options.environment = {{"GIT_TERMINAL_PROMPT", "0"}, {"GCM_INTERACTIVE", "never"}, {"GIT_EDITOR", "true"},
                         {"LC_ALL", "C.UTF-8"},        {"LANGUAGE", "en"},           {"LANG", "C.UTF-8"},
                         {"GIT_ALLOW_PROTOCOL", "none"}, {"GIT_NO_LAZY_FETCH", "1"}};
  // Set when this program was started from a git hook or alias: they would point every
  // call at that repository.
  for (const char* name : {"GIT_DIR", "GIT_WORK_TREE", "GIT_INDEX_FILE", "GIT_PREFIX", "GIT_COMMON_DIR", "GIT_NAMESPACE",
                           "GIT_OBJECT_DIRECTORY", "GIT_ALTERNATE_OBJECT_DIRECTORIES", "GIT_GLOB_PATHSPECS",
                           "GIT_NOGLOB_PATHSPECS", "GIT_ICASE_PATHSPECS", "GIT_EXTERNAL_DIFF"})
    options.environment.emplace_back(name, std::nullopt);
  options.environment.insert(options.environment.end(), environment.begin(), environment.end());

  ChildProcessResult ran = runChildProcess(executable_, all, options);
  if (ran.timedOut)
    throw CommandError(errc::io, commandIn(args) + " did not finish in time in " +
                                     files::toUtf8(directory_),
                       "Git LFS may be waiting for its server, or the drive is slow. Try the same git command in a terminal.");
  return {ran.exitCode, std::move(ran.out), std::move(ran.err)};
}

std::string Git::requireRaw(const std::vector<std::string>& args, const std::string& input, const Environment& environment) const {
  Result result = run(args, input, environment);
  if (result.ok()) return std::move(result.out);
  // `commit` explains itself on stdout too.
  std::string said = trimmed(result.err.empty() ? result.out : result.err);
  if (said.empty()) said = "it ended with code " + std::to_string(result.exitCode) + " and no words";
  if (said.size() > kMaxMessage) {
    std::size_t end = kMaxMessage;
    while (end > 0 && (static_cast<unsigned char>(said[end]) & 0xC0) == 0x80) --end;  // not inside a character
    said = said.substr(0, end) + "...";
  }
  const bool locked = said.find("index.lock") != std::string::npos;
  throw CommandError(locked ? errc::state : errc::io, commandIn(args) + " failed: " + said,
                     locked ? "Another git command is running in this repository: wait for it and try again."
                            : "Nothing was lost. Try the same git command in " + files::toUtf8(directory_) + " to see more.");
}

std::string Git::require(const std::vector<std::string>& args, const std::string& input, const Environment& environment) const {
  return trimmed(requireRaw(args, input, environment));
}

bool insideWorkTree(const std::filesystem::path& folder) { return !topOfWorkTree(resolved(folder)).empty(); }

WorkTrees otherWorkTrees(const std::filesystem::path& given) {
  WorkTrees found;
  const std::filesystem::path folder = resolved(given);
  const std::filesystem::path top = topOfWorkTree(folder);
  if (top.empty()) return found;
  const std::filesystem::path below = folder.lexically_relative(top);
  const auto sameFolderIn = [&](const std::filesystem::path& tree) {
    std::error_code ec;
    std::filesystem::path place = below == "." ? tree : tree / below;
    if (!std::filesystem::is_directory(place, ec) || std::filesystem::equivalent(place, folder, ec)) place.clear();
    return place;
  };

  // In a linked worktree .git is a file: "gitdir: <repository>/worktrees/<name>".
  std::error_code ec;
  const bool isMain = std::filesystem::is_directory(top / ".git", ec);
  const std::filesystem::path gitDir = isMain ? top / ".git" : pathIn(top / ".git", "gitdir:");
  if (gitDir.empty()) return found;
  std::filesystem::path repository = pathIn(gitDir / "commondir");
  if (repository.empty()) repository = gitDir;
  // One that is kept elsewhere (a bare repository, a submodule) does not say where its main folder is.
  if (!isMain && repository.filename() == ".git") found.main = sameFolderIn(repository.parent_path());

  std::filesystem::directory_iterator it(repository / "worktrees", ec);
  for (const std::filesystem::directory_iterator end; !ec && it != end; it.increment(ec)) {
    // What was deleted or moved without git stays listed: something else may be there now.
    const std::filesystem::path link = pathIn(it->path() / "gitdir");
    std::error_code error;
    if (!link.empty() && std::filesystem::equivalent(pathIn(link, "gitdir:"), it->path(), error))
      if (auto place = sameFolderIn(link.parent_path()); !place.empty()) found.linked.push_back(std::move(place));
  }
  std::sort(found.linked.begin(), found.linked.end());
  return found;
}

std::optional<GitRepository> findRepository(const Git& git) {
  const Git::Result found = git.run({"rev-parse", "--show-toplevel", "--absolute-git-dir", "--show-prefix"});
  if (!found.ok()) {
    if (found.err.find("dubious ownership") != std::string::npos) {
      // git's own advice names the folder it wants to hear about.
      const std::size_t advice = found.err.find("git config ");
      const std::string command = advice == std::string::npos
                                      ? "git config --global --add safe.directory <the folder that holds .git>"
                                      : found.err.substr(advice, found.err.find('\n', advice) - advice);
      throw CommandError(errc::state,
                         "Git does not trust the repository of " + files::toUtf8(git.directory()) +
                             ": its folder belongs to another user, or the drive does not say to whom",
                         "If it is yours, run once: " + trimmed(command));
    }
    if (found.err.find("not a git repository") != std::string::npos) return std::nullopt;
    throw CommandError(errc::io, "git cannot use " + files::toUtf8(git.directory()) + ": " + trimmed(found.err));
  }
  std::vector<std::string> lines;
  for (std::size_t start = 0; start < found.out.size();) {
    const std::size_t end = std::min(found.out.find('\n', start), found.out.size());
    lines.push_back(trimmed(found.out.substr(start, end - start)));
    start = end + 1;
  }
  lines.resize(3);

  GitRepository repository;
  repository.root = files::fromUtf8(lines[0]);
  repository.gitDir = files::fromUtf8(lines[1]);
  repository.prefix = lines[2];
  if (const auto branch = git.run({"symbolic-ref", "--quiet", "--short", "HEAD"}); branch.ok()) repository.branch = trimmed(branch.out);
  repository.hasCommits = git.run({"rev-parse", "--verify", "--quiet", "HEAD"}).ok();
  std::error_code ec;
  for (const auto& [file, what] : {std::pair{"MERGE_HEAD", "merge"}, std::pair{"rebase-merge", "rebase"},
                                   std::pair{"rebase-apply", "rebase"}, std::pair{"CHERRY_PICK_HEAD", "cherry-pick"},
                                   std::pair{"REVERT_HEAD", "revert"}, std::pair{"BISECT_LOG", "bisect"}})
    if (repository.unfinished.empty() && std::filesystem::exists(repository.gitDir / file, ec)) repository.unfinished = what;
  return repository;
}

std::vector<std::string> splitNul(const std::string& text) {
  std::vector<std::string> parts;
  for (std::size_t start = 0; start < text.size();) {
    const std::size_t end = std::min(text.find('\0', start), text.size());
    parts.push_back(text.substr(start, end - start));
    start = end + 1;
  }
  return parts;
}

}  // namespace maxdaw
