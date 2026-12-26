#pragma once

#include <chrono>
#include <filesystem>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace maxdaw {

// The user's git program, run in one folder: no window, no prompts, no pager, no
// colours, UTF-8 file names, a time limit. A repository can come with a project from
// anybody, so nothing it names is run: no hooks at all, and of the programs in its own
// configuration (filters, external diffs, credential helpers...) only Git LFS. What the
// user configured for all repositories stays. Pathspecs are taken literally ("Take [2]" is
// a folder, not a pattern) and are relative to the folder.
class Git {
 public:
  using Environment = std::vector<std::pair<std::string, std::optional<std::string>>>;
  struct Result {
    int exitCode = -1;
    std::string out;
    std::string err;
    bool ok() const { return exitCode == 0; }
  };

  // Throws CommandError E_UNSUPPORTED, with a hint, when there is no git on this computer or
  // it is too old, E_IO when the configuration cannot be read, E_STATE when it names a
  // program that cannot be kept from running.
  explicit Git(std::filesystem::path directory);

  const std::filesystem::path& directory() const { return directory_; }

  // Whether files with the attribute filter=<name> pass through that filter here. False when
  // it is one only the repository sets up, or that nobody does: git would then keep their
  // content as it is, which may be a secret that the filter encrypts. True for a "lfs" that
  // is not installed: that is no secret, and Git LFS takes the files over later.
  bool runsFilter(const std::string& name) const;

  // `input` is its stdin. Throws only when git cannot run or does not finish (E_IO).
  Result run(const std::vector<std::string>& args, const std::string& input = {}, const Environment& environment = {}) const;
  // The same for a call that has to work: returns stdout without the last line break;
  // throws E_IO with what git said.
  std::string require(const std::vector<std::string>& args, const std::string& input = {},
                      const Environment& environment = {}) const;
  // require() for output that is binary, or ends in a line break that counts.
  std::string requireRaw(const std::vector<std::string>& args, const std::string& input = {},
                         const Environment& environment = {}) const;

 private:
  void readConfiguration();

  std::filesystem::path executable_;
  std::filesystem::path directory_;
  std::vector<std::string> overrides_;  // "name=value" for what the repository may not choose
  std::set<std::string> filterPrograms_;  // "filter.<name>.clean" etc. that run...
  std::set<std::string> switchedOff_;     // ...and that do not
};

// The repository a folder belongs to.
struct GitRepository {
  std::filesystem::path root;    // its top folder
  std::filesystem::path gitDir;  // usually <root>/.git
  std::string prefix;            // the folder inside it, "Songs/Cinzas/"; "" = the top
  std::string branch;            // "" when no branch is checked out (detached HEAD)
  bool hasCommits = false;
  std::string unfinished;  // "merge", "rebase", ... in progress; "" = none
};

// A cheap look, without git: there is a .git in the folder or above it.
bool insideWorkTree(const std::filesystem::path& folder);

// The same folder in the other worktrees of its repository (git worktree add), where it is
// there. Read from .git without running git; clones do not know each other.
struct WorkTrees {
  std::filesystem::path main;                 // in the one the others were made from; "" when that is this one
  std::vector<std::filesystem::path> linked;  // in the others
};
WorkTrees otherWorkTrees(const std::filesystem::path& folder);

// nullopt when the folder is in no repository. Throws E_STATE when git refuses to use the
// one it is in (it belongs to another user of the computer).
std::optional<GitRepository> findRepository(const Git& git);

// The parts of a -z output.
std::vector<std::string> splitNul(const std::string& text);

}  // namespace maxdaw
