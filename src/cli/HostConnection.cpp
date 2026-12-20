#include "cli/HostConnection.h"

#include <chrono>
#include <thread>

#include "cli/Process.h"
#include "core/commands/CommandError.h"
#include "core/util/AppPaths.h"
#include "core/util/Files.h"

namespace maxdaw {

namespace {

#if defined(_WIN32)
constexpr const char* kHostExecutable = "maxdaw-host.exe";
#else
constexpr const char* kHostExecutable = "maxdaw-host";
#endif

// How long to wait for the discovery file of a host that beat ours to the instance
// lock. It took the lock before our child gave up, so it is normally almost ready.
constexpr int kOtherHostGraceMs = 5000;
constexpr int kRetrySpawnMs = 500;
// A live host on the loopback answers within milliseconds; a dead port makes us
// wait this long before the file is declared stale.
constexpr int kConnectTimeoutMs = 1500;

std::filesystem::path startupErrorFile(const std::string& instance) {
  return instancesDirectory() / files::fromUtf8(instance + ".error.txt");
}

// Written by the host when it cannot start (see src/host/Main.cpp). Consumed here:
// the reason is reported once and no file is left behind.
std::string takeStartupError(const std::string& instance) {
  std::string message;
  try {
    message = files::readText(startupErrorFile(instance));
  } catch (const CommandError&) {
    return {};
  }
  std::error_code ec;
  std::filesystem::remove(startupErrorFile(instance), ec);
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

std::optional<InstanceInfo> connectToRunningHost(RpcClient& client, const std::string& instance) {
  const auto info = findHost(instance);
  if (!info) return std::nullopt;
  try {
    client.connect(info->port, info->token, kConnectTimeoutMs);
  } catch (const CommandError& e) {
    // Nothing listens there, or what does is not our host (wrong token): the file
    // outlived its host. Auth is answered by the RPC threads even while the host is
    // busy, so a live host does not end up here.
    if (e.code != errc::connection && e.code != errc::unauthorized) throw;
    removeInstanceFileIfMatches(*info, instancesDirectory());
    return std::nullopt;
  }
  return info;
}

InstanceInfo startHost(const HostOptions& options) {
  if (!isValidInstanceName(options.instance))
    throw CommandError(errc::usage, "Invalid instance name '" + options.instance + "'",
                       "Use 1-64 characters from A-Z a-z 0-9 _ - .");

  const std::filesystem::path executable = executableDirectory() / kHostExecutable;
  std::error_code ec;
  if (!std::filesystem::is_regular_file(executable, ec))
    throw CommandError(errc::connection, "Cannot start the host: " + files::toUtf8(executable) + " does not exist",
                       "maxdaw-host must sit next to maxdaw; build it with scripts/build.ps1.");

  std::vector<std::string> args = {"--instance", options.instance};
  if (!options.gui) args.push_back("--headless");
  if (!options.projectDir.empty()) {
    args.push_back("--project");
    args.push_back(files::toUtf8(std::filesystem::absolute(files::fromUtf8(options.projectDir))));
  }

  // Forget the reason an earlier start failed, so it cannot be mistaken for ours.
  std::filesystem::remove(startupErrorFile(options.instance), ec);

  // The host outlives this client: give it a neutral working directory, not ours.
  const std::filesystem::path dataDirectory = appDataDirectory();
  files::createDirectories(dataDirectory);
  const auto spawn = [&] {
    SpawnedProcess child = spawnDetached(executable, args, dataDirectory);
    if (!child)
      throw CommandError(errc::connection, "Cannot start the host: launching " + files::toUtf8(executable) + " failed");
    return child;
  };
  SpawnedProcess child = spawn();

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
      // same instance a moment before us and that host is about to publish its
      // file; or it is a host on its way out, and a new attempt will get the lock.
      // Keep trying for a short while only: after that it is a host we cannot reach.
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
      child = spawn();
      continue;
    }

    if (Clock::now() >= deadline)
      throw CommandError(errc::connection,
                         "The host did not come up within " + std::to_string(options.startTimeoutMs / 1000) + " s",
                         "Check for a stuck maxdaw-host process (pid " + std::to_string(child.pid()) + ").");
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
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
