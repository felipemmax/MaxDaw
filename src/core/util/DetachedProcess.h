#pragma once

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/util/ProcessStart.h"

namespace maxdaw {

// A child started with spawnDetached. Copyable; the OS handle is released with the
// last copy (the child keeps running).
class SpawnedProcess {
 public:
  long long pid() const { return pid_; }
  explicit operator bool() const { return pid_ != 0; }
  // The exit code once the child has ended; nullopt while it is running.
  std::optional<int> exitCode() const;

 private:
  friend SpawnedProcess spawnDetached(const std::filesystem::path&, const std::vector<std::string>&,
                                      const std::filesystem::path&, const EnvironmentChanges&);
  struct State;
  long long pid_ = 0;
  std::shared_ptr<State> state_;
};

// Starts `executable` fully detached from this process: no console, no inherited
// handles, its own process group, and `workingDirectory` as its current directory
// (a long-lived child must not sit in, and on Windows thereby lock, whatever
// directory the caller happened to be in). Evaluates to false on failure.
//
// Not inheriting handles is essential: the CLI is usually run with its stdout
// captured through a pipe, and a long-lived child holding that pipe open would
// make the caller wait forever for end-of-file after the CLI itself has exited.
SpawnedProcess spawnDetached(const std::filesystem::path& executable, const std::vector<std::string>& args,
                             const std::filesystem::path& workingDirectory, const EnvironmentChanges& environment = {});

}  // namespace maxdaw
