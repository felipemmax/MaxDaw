#include "core/rpc/InstanceDiscovery.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <system_error>
#include <thread>

#if defined(_WIN32)
#include <windows.h>
#else
#include <cerrno>
#include <signal.h>
#include <unistd.h>
#endif

#include <juce_core/juce_core.h>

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

// Clients read these files again and again while they wait, and Windows deletes none that is open.
void removeUnlessRead(const std::filesystem::path& file) {
  std::error_code ec;
  for (int tries = 0; tries < 50; ++tries) {
    std::filesystem::remove(file, ec);
    if (!ec) return;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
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
  removeUnlessRead(instanceFile(name, directory));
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

std::filesystem::path startupErrorFile(const std::string& name, const std::filesystem::path& directory) {
  return directory / files::fromUtf8(name + ".error.txt");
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
  removeUnlessRead(startingFile(name, directory));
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

namespace {

std::filesystem::path projectFile(const std::string& name, const std::filesystem::path& directory) {
  return directory / files::fromUtf8(name + ".project");
}

// Same folder, however it was written: links and case resolved by the filesystem, or, when
// one of them is gone, the same text.
bool sameDirectory(const std::filesystem::path& a, const std::filesystem::path& b) {
  std::error_code ec;
  if (std::filesystem::equivalent(a, b, ec)) return true;
  return ec && a.lexically_normal() == b.lexically_normal();
}

}  // namespace

bool writeInstanceProject(const std::string& name, const std::filesystem::path& projectDirectory,
                          const std::string& projectName, const std::filesystem::path& directory, int opened) {
  if (!isValidInstanceName(name)) return false;
  try {
    const long long pid = currentProcessId();
    files::writeTextAtomic(projectFile(name, directory), json{{"pid", pid},
                                                              {"startedAt", processStartTime(pid)},
                                                              {"dir", files::toUtf8(projectDirectory)},
                                                              {"name", projectName},
                                                              {"opened", opened}}
                                                                 .dump() +
                                                             "\n");
    return true;
  } catch (const CommandError&) {
    return false;
  }
}

void removeInstanceProject(const std::string& name, const std::filesystem::path& directory) {
  if (!isValidInstanceName(name)) return;
  removeUnlessRead(projectFile(name, directory));
}

namespace {

struct ProjectRecord {
  InstanceProject project;
  long long startedAt = 0;
};

std::optional<ProjectRecord> readRecord(const std::string& name, const std::filesystem::path& directory) {
  if (!isValidInstanceName(name)) return std::nullopt;
  json content;
  try {
    content = json::parse(files::readText(projectFile(name, directory)), nullptr, /*allow_exceptions=*/false);
  } catch (const CommandError&) {
    return std::nullopt;
  }
  const auto number = [&](const char* key) {
    const auto it = content.find(key);
    return it != content.end() && it->is_number_integer() ? it->get<long long>() : 0;
  };
  if (!content.is_object() || number("pid") == 0 || !content.contains("dir") || !content["dir"].is_string()) return std::nullopt;
  ProjectRecord record;
  record.startedAt = number("startedAt");
  record.project.directory = files::fromUtf8(content["dir"].get<std::string>());
  if (content.contains("name") && content["name"].is_string()) record.project.name = content["name"].get<std::string>();
  record.project.pid = number("pid");
  record.project.opened = static_cast<int>(number("opened"));
  return record;
}

}  // namespace

InstanceProject readInstanceProject(const std::string& name, const std::filesystem::path& directory) {
  auto record = readRecord(name, directory);
  if (!record || !isSameProcess(record->project.pid, record->startedAt)) return {};
  return std::move(record->project);
}

InstanceProject lastInstanceProject(const std::string& name, const std::filesystem::path& directory) {
  auto record = readRecord(name, directory);
  return record ? std::move(record->project) : InstanceProject{};
}

std::vector<InstanceInfo> instancesWithProject(const std::filesystem::path& projectDirectory,
                                               const std::filesystem::path& directory) {
  std::vector<InstanceInfo> found;
  for (auto& instance : listInstances(directory)) {
    const InstanceProject project = readInstanceProject(instance.name, directory);
    if (!project.directory.empty() && sameDirectory(project.directory, projectDirectory)) found.push_back(std::move(instance));
  }
  return found;
}

std::optional<std::string> instanceOpeningProject(const std::filesystem::path& projectDirectory,
                                                  const std::filesystem::path& directory) {
  std::error_code ec;
  for (std::filesystem::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
    if (it->path().extension() != ".starting") continue;
    const std::string name = files::toUtf8(it->path().stem());
    if (!startingHost(name, directory)) continue;
    const InstanceProject project = readInstanceProject(name, directory);
    if (!project.directory.empty() && sameDirectory(project.directory, projectDirectory)) return name;
  }
  return std::nullopt;
}

namespace {

// One text per folder, however its path was written: links resolved and the case as on the
// disk, or, when it is not there, the path itself with ASCII case folded.
std::uint32_t folderHash(const std::filesystem::path& folder) {
  std::error_code ec;
  std::filesystem::path path = std::filesystem::canonical(folder, ec);
  if (ec) path = folder.lexically_normal();
  std::uint32_t hash = 2166136261u;  // FNV-1a
  for (const char c : files::toUtf8(path)) {
    const char folded = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    hash = (hash ^ static_cast<unsigned char>(folded)) * 16777619u;
  }
  return hash;
}

}  // namespace

std::string instanceNameForProject(const std::filesystem::path& projectDirectory) {
  // Instance names are ASCII: letters lose their accents, anything else becomes a dash.
  const juce::String folder =
      juce::String::fromUTF8(files::toUtf8(projectDirectory.lexically_normal().filename()).c_str())
          .replaceCharacters(juce::String::fromUTF8("ÀÁÂÃÄÅÇÈÉÊËÌÍÎÏÑÒÓÔÕÖÙÚÛÜÝàáâãäåçèéêëìíîïñòóôõöùúûüýÿ"),
                             "AAAAAACEEEEIIIINOOOOOUUUUYaaaaaaceeeeiiiinooooouuuuyy");
  std::string name;
  for (auto character = folder.getCharPointer(); !character.isEmpty() && name.size() < 40;) {
    const juce::juce_wchar c = character.getAndAdvance();
    const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
    if (plain)
      name += static_cast<char>(c);
    else if (!name.empty() && name.back() != '-')
      name += '-';
  }
  while (!name.empty() && name.back() == '-') name.pop_back();
  char suffix[8];
  std::snprintf(suffix, sizeof suffix, "%06x", static_cast<unsigned>(folderHash(projectDirectory) & 0xffffffu));
  return (name.empty() ? std::string("project") : name) + "-" + suffix;
}

std::string projectLockName(const std::filesystem::path& projectDirectory, const std::filesystem::path& directory) {
  return "MaxDawOpen:" + std::to_string(folderHash(projectDirectory)) + ":" +
         std::to_string(std::hash<std::string>{}(files::toUtf8(directory)));
}

json describeInstances(const std::filesystem::path& directory) {
  json instances = json::array();
  for (const auto& info : listInstances(directory)) {
    const InstanceProject project = readInstanceProject(info.name, directory);
    const bool saved = !project.directory.empty();
    instances.push_back({{"instance", info.name},
                         {"pid", info.pid},
                         {"project", saved ? json(project.name) : json(nullptr)},
                         {"dir", saved ? json(files::toUtf8(project.directory)) : json(nullptr)},
                         {"version", info.version}});
  }
  return instances;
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
