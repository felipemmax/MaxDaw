#include "core/rpc/InstanceDiscovery.h"

#include <algorithm>
#include <functional>
#include <system_error>

#if defined(_WIN32)
#include <windows.h>
#else
#include <cerrno>
#include <signal.h>
#include <unistd.h>
#endif

#include "core/Json.h"
#include "core/commands/CommandError.h"
#include "core/util/AppPaths.h"
#include "core/util/Files.h"

namespace maxdaw {

namespace {

std::filesystem::path instanceFile(const std::string& name, const std::filesystem::path& directory) {
  return directory / files::fromUtf8(name + ".json");
}

std::filesystem::path startingFile(const std::string& name, const std::filesystem::path& directory) {
  return directory / files::fromUtf8(name + ".starting");
}

}  // namespace

std::filesystem::path instancesDirectory() { return appDataDirectory() / "instances"; }

bool isValidInstanceName(const std::string& name) {
  if (name.empty() || name.size() > 64 || name.front() == '.') return false;
  return std::all_of(name.begin(), name.end(), [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
  });
}

std::string resolveInstanceName(const std::string& explicitName) {
  if (!explicitName.empty()) return explicitName;
  return environmentVariable("MAXDAW_INSTANCE", kDefaultInstanceName);
}

void writeInstanceFile(const InstanceInfo& info, const std::filesystem::path& directory) {
  if (!isValidInstanceName(info.name))
    throw CommandError(errc::invalid, "Invalid instance name '" + info.name + "'",
                       "Use 1-64 characters from A-Z a-z 0-9 _ - .");
  files::createDirectories(directory);
  json content = {{"pid", info.pid}, {"port", info.port}, {"token", info.token}, {"version", info.version}};
  if (info.startedAt != 0) content["startedAt"] = info.startedAt;
  files::writeTextAtomic(instanceFile(info.name, directory), content.dump(2) + "\n");
}

namespace {

// The file's content, whether or not its process is alive.
std::optional<InstanceInfo> parseInstanceFile(const std::string& name, const std::filesystem::path& directory) {
  if (!isValidInstanceName(name)) return std::nullopt;
  const std::filesystem::path file = instanceFile(name, directory);
  std::error_code ec;
  if (!std::filesystem::is_regular_file(file, ec)) return std::nullopt;

  json content;
  try {
    content = json::parse(files::readText(file), nullptr, /*allow_exceptions=*/false);
  } catch (const CommandError&) {
    return std::nullopt;  // being replaced right now; the caller polls again
  }
  if (!content.is_object() || !content.contains("pid") || !content["pid"].is_number_integer() ||
      !content.contains("port") || !content["port"].is_number_integer())
    return std::nullopt;

  InstanceInfo info;
  info.name = name;
  info.pid = content["pid"].get<long long>();
  info.port = content["port"].get<int>();
  if (content.contains("token") && content["token"].is_string()) info.token = content["token"].get<std::string>();
  if (content.contains("version") && content["version"].is_string()) info.version = content["version"].get<std::string>();
  if (content.contains("startedAt") && content["startedAt"].is_number_integer())
    info.startedAt = content["startedAt"].get<long long>();
  return info;
}

}  // namespace

std::optional<InstanceInfo> readInstanceFile(const std::string& name, const std::filesystem::path& directory) {
  auto info = parseInstanceFile(name, directory);
  if (!info || !isSameProcess(info->pid, info->startedAt)) return std::nullopt;
  return info;
}

void removeInstanceFile(const std::string& name, const std::filesystem::path& directory) {
  if (!isValidInstanceName(name)) return;
  std::error_code ec;
  std::filesystem::remove(instanceFile(name, directory), ec);
}

void removeInstanceFileIfMatches(const InstanceInfo& seen, const std::filesystem::path& directory) {
  const auto current = parseInstanceFile(seen.name, directory);
  if (current && current->pid == seen.pid && current->token == seen.token) removeInstanceFile(seen.name, directory);
}

std::vector<InstanceInfo> listInstances(const std::filesystem::path& directory) {
  std::vector<InstanceInfo> instances;
  std::error_code ec;
  std::vector<std::string> names;
  for (std::filesystem::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec))
    if (it->path().extension() == ".json") names.push_back(files::toUtf8(it->path().stem()));
  std::sort(names.begin(), names.end());
  for (const auto& name : names)
    if (auto info = readInstanceFile(name, directory)) instances.push_back(std::move(*info));
  return instances;
}

std::string instanceLockName(const std::string& name, const std::filesystem::path& directory) {
  return "MaxDawHost:" + name + ":" + std::to_string(std::hash<std::string>{}(files::toUtf8(directory)));
}

void writeStartingMarker(const std::string& name, const std::filesystem::path& directory) {
  if (!isValidInstanceName(name)) return;
  try {
    files::createDirectories(directory);
    const long long pid = currentProcessId();
    files::writeTextAtomic(startingFile(name, directory),
                           json{{"pid", pid}, {"startedAt", processStartTime(pid)}}.dump() + "\n");
  } catch (const CommandError&) {
    // Only a courtesy to waiting clients: they fall back to a shorter wait.
  }
}

void removeStartingMarker(const std::string& name, const std::filesystem::path& directory) {
  if (!isValidInstanceName(name)) return;
  std::error_code ec;
  std::filesystem::remove(startingFile(name, directory), ec);
}

std::optional<long long> startingHost(const std::string& name, const std::filesystem::path& directory) {
  if (!isValidInstanceName(name)) return std::nullopt;
  json content;
  try {
    content = json::parse(files::readText(startingFile(name, directory)), nullptr, /*allow_exceptions=*/false);
  } catch (const CommandError&) {
    return std::nullopt;
  }
  if (!content.is_object() || !content.contains("pid") || !content["pid"].is_number_integer()) return std::nullopt;
  const long long pid = content["pid"].get<long long>();
  const long long startedAt =
      content.contains("startedAt") && content["startedAt"].is_number_integer() ? content["startedAt"].get<long long>() : 0;
  if (!isSameProcess(pid, startedAt)) return std::nullopt;
  return pid;
}

long long currentProcessId() {
#if defined(_WIN32)
  return static_cast<long long>(GetCurrentProcessId());
#else
  return static_cast<long long>(getpid());
#endif
}

bool isProcessAlive(long long pid) {
  if (pid <= 0) return false;
#if defined(_WIN32)
  const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
  if (process == nullptr) return GetLastError() == ERROR_ACCESS_DENIED;  // exists but is not ours
  DWORD exitCode = 0;
  const bool alive = GetExitCodeProcess(process, &exitCode) != 0 && exitCode == STILL_ACTIVE;
  CloseHandle(process);
  return alive;
#else
  return kill(static_cast<pid_t>(pid), 0) == 0 || errno == EPERM;
#endif
}

long long processStartTime(long long pid) {
  if (pid <= 0) return 0;
#if defined(_WIN32)
  const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
  if (process == nullptr) return 0;
  FILETIME created{}, exited{}, kernel{}, user{};
  DWORD exitCode = 0;
  long long result = 0;
  if (GetExitCodeProcess(process, &exitCode) != 0 && exitCode == STILL_ACTIVE &&
      GetProcessTimes(process, &created, &exited, &kernel, &user) != 0)
    result = static_cast<long long>((static_cast<unsigned long long>(created.dwHighDateTime) << 32) | created.dwLowDateTime);
  CloseHandle(process);
  return result;
#elif defined(__linux__)
  // Field 22 of /proc/<pid>/stat: start time in clock ticks since boot. The command
  // name (field 2) may contain spaces, so count from the closing parenthesis.
  try {
    const std::string stat = files::readText("/proc/" + std::to_string(pid) + "/stat");
    auto position = stat.rfind(')');
    if (position == std::string::npos) return 0;
    for (int field = 2; field < 22; ++field) {
      position = stat.find(' ', position + 1);
      if (position == std::string::npos) return 0;
    }
    return std::stoll(stat.substr(position + 1));
  } catch (const std::exception&) {
    return 0;
  }
#else
  return 0;
#endif
}

bool isSameProcess(long long pid, long long startedAt) {
  if (!isProcessAlive(pid)) return false;
  if (startedAt == 0) return true;
  const long long actual = processStartTime(pid);
#if defined(_WIN32) || defined(__linux__)
  // A process we cannot inspect is not a host this user started.
  return actual == startedAt;
#else
  return actual == 0 || actual == startedAt;
#endif
}

}  // namespace maxdaw
