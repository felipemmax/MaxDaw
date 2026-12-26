#pragma once

#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace maxdaw {

// Runs a console program to its end, without a window and without a shell, and collects
// what it wrote. (juce::ChildProcess joins stdout and stderr, gives no stdin, no
// environment and no timeout, and does not escape quotes in arguments.)
struct ChildProcessOptions {
  std::filesystem::path workingDirectory;  // empty: this process's
  // Changes to this process's environment; nullopt removes the variable.
  std::vector<std::pair<std::string, std::optional<std::string>>> environment;
  std::string input;  // its stdin
  std::chrono::milliseconds timeout{60000};
};

struct ChildProcessResult {
  int exitCode = -1;
  std::string out;
  std::string err;
  bool timedOut = false;  // it was ended, with everything it had started
};

// All text is UTF-8. Throws CommandError E_IO when the program cannot be started.
ChildProcessResult runChildProcess(const std::filesystem::path& executable, const std::vector<std::string>& args,
                                   const ChildProcessOptions& options = {});

// The full path of `name` ("git" finds git.exe) in one of the absolute folders of PATH.
// Never the current directory: a project folder could hold a program of that name.
std::optional<std::filesystem::path> findInPath(const std::string& name);

}  // namespace maxdaw
