#pragma once

// The world of one end-to-end test: the real programs with a data directory and an instance
// name of their own, so tests never touch the user's hosts or data and can run in parallel.
// Every host is stopped (and killed if it will not stop) when the test ends, pass or fail.

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <juce_core/juce_core.h>

#include "core/Json.h"
#include "core/rpc/InstanceDiscovery.h"
#include "core/util/Files.h"

#if defined(_WIN32)
#include <windows.h>
#else
#include <signal.h>
#endif

namespace maxdaw::test {

#if defined(_WIN32)
inline constexpr const char* kExeSuffix = ".exe";
#else
inline constexpr const char* kExeSuffix = "";
#endif

struct CliResult {
  int exitCode = -1;
  std::string output;  // stdout, or stdout+stderr when requested
  json parsed() const { return json::parse(output); }
};

inline void setEnvironment(const std::string& name, const std::string& value) {
#if defined(_WIN32)
  _putenv_s(name.c_str(), value.c_str());
#else
  setenv(name.c_str(), value.c_str(), 1);
#endif
}

inline bool waitUntil(const std::function<bool()>& condition, int seconds = 30) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
  while (!condition()) {
    if (std::chrono::steady_clock::now() >= deadline) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return true;
}

inline void killProcess(long long pid) {
#if defined(_WIN32)
  if (const HANDLE process = OpenProcess(PROCESS_TERMINATE, FALSE, static_cast<DWORD>(pid))) {
    TerminateProcess(process, 1);
    CloseHandle(process);
  }
#else
  kill(static_cast<pid_t>(pid), SIGKILL);
#endif
}

#if defined(_WIN32)
// One of ours that a human sees. Windows itself now and then puts another one into a process
// (UAC_InputIndicatorOverlayWnd), which nobody sees and which counts as visible all the same.
inline bool isMainWindow(HWND window) {
  wchar_t kind[8] = {};
  GetClassNameW(window, kind, 8);
  return std::wstring(kind).rfind(L"JUCE_", 0) == 0 && IsWindowVisible(window) && GetWindow(window, GW_OWNER) == nullptr;
}

// What the title bar's close button does: WM_CLOSE to the process's visible top-level
// windows. Returns how many got it.
inline int closeWindowsOf(long long pid) {
  struct Search {
    DWORD pid;
    int closed = 0;
  } search{static_cast<DWORD>(pid)};
  EnumWindows(
      [](HWND window, LPARAM param) -> BOOL {
        auto& found = *reinterpret_cast<Search*>(param);
        DWORD owner = 0;
        GetWindowThreadProcessId(window, &owner);
        if (owner == found.pid && isMainWindow(window)) {
          PostMessageW(window, WM_CLOSE, 0, 0);
          ++found.closed;
        }
        return TRUE;
      },
      reinterpret_cast<LPARAM>(&search));
  return search.closed;
}
#endif

// Quotes an argument so the C runtime's argv parser gives it back unchanged.
inline std::string quoteArgument(const std::string& arg) {
  std::string out = "\"";
  std::size_t backslashes = 0;
  for (const char c : arg) {
    if (c == '\\') {
      ++backslashes;
      continue;
    }
    out.append(c == '"' ? backslashes * 2 + 1 : backslashes, '\\');
    backslashes = 0;
    out += c;
  }
  out.append(backslashes * 2, '\\');
  return out + "\"";
}

// One isolated MaxDaw world: private data dir, unique instance, guaranteed cleanup.
class Sandbox {
 public:
  Sandbox() {
    static std::atomic<int> counter{0};
    const std::string unique = std::to_string(currentProcessId()) + "-" + std::to_string(counter++);
    instance_ = "e2e-" + unique;
    root_ = std::filesystem::temp_directory_path() / ("maxdaw-e2e-" + unique);
    std::filesystem::create_directories(root_);
    // Inherited by maxdaw.exe and, through it, by the host it starts. Nothing the developer
    // set for their own work reaches either: no media folder, instance or name.
    setEnvironment("MAXDAW_DATA_DIR", files::toUtf8(root_ / "data"));
    for (const char* name : {"MAXDAW_MEDIA_DIR", "MAXDAW_INSTANCE", "MAXDAW_AUTHOR", "MAXDAW_AUTHOR_KIND", "MAXDAW_SONG"}) setEnvironment(name, "");
    // No window opens on the developer's desktop, and none shows what a test does.
    setEnvironment("MAXDAW_LIVE", "off");
    setEnvironment("MAXDAW_LIVE_DIR", files::toUtf8(root_ / "live"));
    setEnvironment("MAXDAW_LANG", "en");
  }

  ~Sandbox() {
    stopHosts();
    // A process that has just ended can hold its files for a moment longer.
    std::error_code ec;
    for (int attempt = 0; attempt < 20; ++attempt) {
      std::filesystem::remove_all(root_, ec);
      if (!ec) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
  }

  // Ends every host of this data directory, whatever its instance and state: politely
  // first, then for sure.
  void stopHosts() const {
    std::vector<long long> pids;
    // A test may play a host itself: not that one.
    const auto add = [&](long long pid) {
      if (pid != currentProcessId()) pids.push_back(pid);
      return pid != currentProcessId();
    };
    for (const auto& host : listInstances(instancesDir()))
      if (add(host.pid)) runLine(commandLineFor(host.name, {"host", "stop", "--discard"}), false);
    std::error_code ec;
    for (std::filesystem::directory_iterator it(instancesDir(), ec), end; !ec && it != end; it.increment(ec))
      if (it->path().extension() == ".starting")
        if (const auto pid = startingHost(files::toUtf8(it->path().stem()), instancesDir())) add(*pid);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    for (const long long pid : pids) {
      while (isProcessAlive(pid) && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
      if (isProcessAlive(pid)) killProcess(pid);
    }
  }

  // "maxdaw.exe" --instance <ours> <args...>, quoted by us: juce::ChildProcess does
  // not escape quotes inside arguments, which would mangle --json values.
  std::string commandLine(const std::vector<std::string>& args) const { return commandLineFor(instance_, args); }
  static std::string commandLineFor(const std::string& instance, const std::vector<std::string>& args) {
    std::string line = quoteArgument(std::string(MAXDAW_BIN_DIR) + "/maxdaw" + kExeSuffix);
    line += " --instance " + quoteArgument(instance);
    for (const auto& arg : args) line += " " + quoteArgument(arg);
    return line;
  }

  // Runs maxdaw.exe --instance <ours> <args...> and waits for it.
  CliResult run(const std::vector<std::string>& args, bool captureStderr = false) const {
    return runLine(commandLine(args), captureStderr);
  }

  // The same for a command that has to succeed: its result. A failure shows the error.
  json ok(const std::vector<std::string>& args) const {
    const CliResult result = run(args, /*captureStderr=*/true);
    INFO(result.output);
    REQUIRE(result.exitCode == 0);
    return result.parsed();
  }

  // The same on another instance of this sandbox.
  CliResult runOn(const std::string& instance, const std::vector<std::string>& args, bool captureStderr = false) const {
    return runLine(commandLineFor(instance, args), captureStderr);
  }

  // Same, with the content of `inputFile` as its standard input (for `maxdaw mcp`).
  CliResult runWithInput(const std::vector<std::string>& args, const std::filesystem::path& inputFile) const {
    const std::string redirected = commandLine(args) + " < " + quoteArgument(files::toUtf8(inputFile));
#if defined(_WIN32)
    // /s: cmd strips the outer pair of quotes and takes the rest literally.
    return runLine("cmd.exe /d /s /c \"" + redirected + "\"", false);
#else
    return runLine("/bin/sh -c " + quoteArgument(redirected), false);
#endif
  }

  // Starts the CLI without waiting, to run several at the same moment.
  std::unique_ptr<juce::ChildProcess> launch(const std::vector<std::string>& args) const {
    auto process = std::make_unique<juce::ChildProcess>();
    process->start(juce::String::fromUTF8(commandLine(args).c_str()), juce::ChildProcess::wantStdOut);
    return process;
  }

  // Waits for a process of launch().
  static CliResult finish(juce::ChildProcess& process) {
    CliResult result;
    // Returns at end-of-file on the pipe: this also proves the detached host does
    // not hold the CLI's stdout open (the call would hang until the host exits).
    result.output = process.readAllProcessOutput().toStdString();
    process.waitForProcessToFinish(30000);
    result.exitCode = static_cast<int>(process.getExitCode());
    return result;
  }

  const std::string& instance() const { return instance_; }
  const std::filesystem::path& root() const { return root_; }
  std::filesystem::path instancesDir() const { return root_ / "data" / "instances"; }

 private:
  static CliResult runLine(const std::string& line, bool captureStderr) {
    const juce::String command = juce::String::fromUTF8(line.c_str());

    juce::ChildProcess process;
    const int streams = captureStderr ? (juce::ChildProcess::wantStdOut | juce::ChildProcess::wantStdErr)
                                      : juce::ChildProcess::wantStdOut;
    if (!process.start(command, streams)) return {};
    return finish(process);
  }

  std::string instance_;
  std::filesystem::path root_;
};

}  // namespace maxdaw::test
