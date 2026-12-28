#include "cli/HostConnection.h"

#include <chrono>
#include <thread>

#include "core/commands/CommandError.h"
#include "core/util/AppPaths.h"
#include "core/util/DetachedProcess.h"
#include "core/util/Files.h"

namespace maxdaw {

namespace {

#if defined(_WIN32)
constexpr const char* kHostExecutable = "maxdaw-host.exe";
#else
constexpr const char* kHostExecutable = "maxdaw-host";
#endif

// How long to wait for the discovery file of a host that beat ours to the instance
// lock and has not said it is starting (see writeStartingMarker): normally it is a
// host on its way out, and a new attempt gets the lock.
constexpr int kOtherHostGraceMs = 5000;
constexpr int kRetrySpawnMs = 500;

std::filesystem::path hostExecutable() {
  const std::filesystem::path executable = executableDirectory() / kHostExecutable;
  std::error_code ec;
  if (!std::filesystem::is_regular_file(executable, ec))
    throw CommandError(errc::connection, "Cannot start the host: " + files::toUtf8(executable) + " does not exist",
                       "maxdaw-host must sit next to maxdaw; build it with scripts/build.ps1.");
  return executable;
}

// The host outlives this client: give it a neutral working directory, not ours, and so a
// MAXDAW_DATA_DIR relative to ours must reach it as an absolute path.
SpawnedProcess spawnHost(const std::filesystem::path& executable, const std::vector<std::string>& args) {
  exportAbsoluteDirectories();
  const std::filesystem::path dataDirectory = appDataDirectory();
  files::createDirectories(dataDirectory);
  SpawnedProcess child = spawnDetached(executable, args, dataDirectory);
  if (!child)
    throw CommandError(errc::connection, "Cannot start the host: launching " + files::toUtf8(executable) + " failed");
  return child;
}

// Written by the host when it cannot start (see src/host/Main.cpp). Consumed here:
// the reason is reported once and no file is left behind.
std::string takeStartupError(const std::string& instance) {
  const std::filesystem::path file = startupErrorFile(instance, instancesDirectory());
  std::string message;
  try {
    message = files::readText(file);
  } catch (const CommandError&) {
    return {};
  }
  std::error_code ec;
  std::filesystem::remove(file, ec);
  while (!message.empty() && (message.back() == '\n' || message.back() == '\r')) message.pop_back();
  return message;
}

}  // namespace

std::optional<InstanceInfo> findHost(const std::string& instance) {
  return readInstanceFile(instance, instancesDirectory());
}

bool waitForExit(long long pid, int timeoutMs) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
  while (isProcessAlive(pid)) {
    if (std::chrono::steady_clock::now() >= deadline) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
  }
  return true;
}

InstanceInfo startHost(const HostOptions& options) {
  if (!isValidInstanceName(options.instance))
    throw CommandError(errc::usage, "Invalid instance name '" + options.instance + "'",
                       "Use 1-64 characters from A-Z a-z 0-9 _ - .");

  const std::filesystem::path executable = hostExecutable();
  std::vector<std::string> args = {"--instance", options.instance};
  if (!options.gui) args.push_back("--headless");
  if (!options.projectDir.empty()) {
    args.push_back("--project");
    args.push_back(files::toUtf8(std::filesystem::absolute(files::fromUtf8(options.projectDir))));
  }

  // Forget the reason an earlier start failed, so it cannot be mistaken for ours.
  std::error_code ec;
  std::filesystem::remove(startupErrorFile(options.instance, instancesDirectory()), ec);

  SpawnedProcess child = spawnHost(executable, args);

  using Clock = std::chrono::steady_clock;
  const auto deadline = Clock::now() + std::chrono::milliseconds(options.startTimeoutMs);
  std::optional<Clock::time_point> otherHostDeadline;
  for (;;) {
    if (const auto info = findHost(options.instance)) return *info;

    if (const auto exitCode = child.exitCode()) {
      if (const auto info = findHost(options.instance)) return *info;
      if (*exitCode != kExitInstanceAlreadyRunning) {
        const std::string reason = takeStartupError(options.instance);
        throw CommandError(errc::connection,
                           "The host exited during startup" +
                               (reason.empty() ? " (exit code " + std::to_string(*exitCode) + ")" : ": " + reason));
      }
      // Another host holds the instance lock. Usually a second client started the
      // same instance a moment before us and that host is still starting (it may be
      // loading a big project): wait for it as long as we would for our own. Or it
      // is a host on its way out, and a new attempt will get the lock. Without a
      // starting marker keep trying for a short while only: after that it is a host
      // we cannot reach.
      if (const auto starting = startingHost(options.instance, instancesDirectory())) {
        if (Clock::now() >= deadline)
          throw CommandError(errc::connection,
                             "Instance '" + options.instance + "' is being started by another maxdaw-host (pid " +
                                 std::to_string(*starting) + "), which did not become ready within " +
                                 std::to_string(options.startTimeoutMs / 1000) + " s",
                             "It may still be loading its project: try again in a moment, or end that process.");
        otherHostDeadline.reset();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        continue;  // the child that lost has exited; poll for the other host's file
      }
      if (!otherHostDeadline) otherHostDeadline = Clock::now() + std::chrono::milliseconds(kOtherHostGraceMs);
      if (Clock::now() >= *otherHostDeadline)
        throw CommandError(
            errc::connection,
            "Instance '" + options.instance + "' is already running, but it has no discovery file in " +
                files::toUtf8(instancesDirectory()),
            "Another maxdaw-host holds this instance: it is stuck, or it uses a different data directory (a "
            "sandboxed app can see its own). Set MAXDAW_DATA_DIR to the same directory for the host and its "
            "clients, use another --instance, or end that maxdaw-host process.");
      std::this_thread::sleep_for(std::chrono::milliseconds(kRetrySpawnMs));
      if (const auto info = findHost(options.instance)) return *info;
      child = spawnHost(executable, args);
      continue;
    }

    if (Clock::now() >= deadline)
      throw CommandError(errc::connection,
                         "The host did not come up within " + std::to_string(options.startTimeoutMs / 1000) + " s",
                         "Check for a stuck maxdaw-host process (pid " + std::to_string(child.pid()) + ").");
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
}

json openForHuman(const HostOptions& options, const std::filesystem::path& projectDirectory, int timeoutMs) {
  const std::filesystem::path executable = hostExecutable();
  // The host writes how it went into this file, in place, so a read can meet half of it. It
  // must exist: a client that gave up has removed it, and then nobody is left to clean it up.
  struct ReportFile {
    std::filesystem::path path;
    ~ReportFile() {
      // The host has it open while it writes, a moment longer than it takes to read it.
      std::error_code ec;
      for (int attempt = 0; attempt < 50; ++attempt) {
        std::filesystem::remove(path, ec);
        if (!ec) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
    }
  } report{instancesDirectory() / ("open-" + std::to_string(currentProcessId()) + ".report")};
  files::createDirectories(instancesDirectory());
  files::writeTextAtomic(report.path, "");

  const SpawnedProcess child = spawnHost(
      executable, {"--instance", options.instance, "--report", files::toUtf8(report.path), files::toUtf8(projectDirectory)});
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
  for (;;) {
    const auto exitCode = child.exitCode();  // asked first: its report is complete once it has ended
    json outcome;
    try {
      outcome = json::parse(files::readText(report.path), nullptr, /*allow_exceptions=*/false);
    } catch (const CommandError&) {
      // Asked again below.
    }
    if (outcome.is_object()) {
      if (!outcome.contains("error")) return outcome;
      const json& error = outcome["error"];
      throw CommandError(error.value("code", errc::internal), error.value("message", ""), error.value("hint", ""));
    }
    if (exitCode)
      throw CommandError(errc::connection, "The host exited during startup (exit code " + std::to_string(*exitCode) + ")");
    if (std::chrono::steady_clock::now() >= deadline)
      throw CommandError(errc::timeout, "The project did not open within " + std::to_string(timeoutMs / 1000) + " s",
                         "It may still be loading its plugins: 'maxdaw host list' shows when it is up, or pass a longer --timeout.");
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
  }
}

InstanceInfo connectToHost(RpcClient& client, const HostOptions& options) {
  if (const auto running = connectToRunningHost(client, options.instance)) return *running;
  if (!options.autoStart)
    throw CommandError(errc::connection, "No MaxDaw host is running for instance '" + options.instance + "'",
                       "Start one with 'maxdaw host start'.");
  const InstanceInfo info = startHost(options);
  client.connect(info.port, info.token);
  return info;
}

}  // namespace maxdaw
