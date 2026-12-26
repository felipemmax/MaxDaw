#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "core/Json.h"

// How clients find a running host: the host writes
//   <dataDir>/instances/<instance>.json = {"pid", "port", "token", "version", "startedAt"}
// when its RPC server is up and deletes it on clean exit. A file whose process is
// gone is stale (the host crashed) and is treated as "not running". `startedAt` is
// the creation time of process `pid`, so a pid that the OS has since given to
// another program is recognised as stale too.
//
// Only the host that owns an instance (it holds the instance lock) writes or
// deletes its file. Clients never delete on the strength of a read alone, since a
// new host may have replaced the file in the meantime; see removeInstanceFileIfMatches.
//
// Every function takes the instances directory explicitly so tests can use a
// temporary one; pass instancesDirectory() for the real location.

namespace maxdaw {

inline constexpr const char* kDefaultInstanceName = "default";

struct InstanceInfo {
  std::string name;
  long long pid = 0;
  int port = 0;
  std::string token;
  std::string version;
  long long startedAt = 0;  // processStartTime(pid) when written; 0 = unknown, pid check only
};

// Exit code of a maxdaw-host that found its instance already running. Not an error
// for the client that spawned it: the other host is the one to talk to.
inline constexpr int kExitInstanceAlreadyRunning = 3;

// <appDataDirectory()>/instances
std::filesystem::path instancesDirectory();

// Instance names become file names: 1-64 chars of [A-Za-z0-9_.-], not starting with '.'.
bool isValidInstanceName(const std::string& name);
// "--instance" value, else $MAXDAW_INSTANCE, else "default".
std::string resolveInstanceName(const std::string& explicitName);

// Writes the file atomically, creating the directory. Throws CommandError E_IO.
void writeInstanceFile(const InstanceInfo& info, const std::filesystem::path& directory);
// nullopt when there is no file, it is unreadable, or its process is gone. Never
// deletes anything.
std::optional<InstanceInfo> readInstanceFile(const std::string& name, const std::filesystem::path& directory);
// Removes the file if it exists; never throws. For the host that owns the instance.
void removeInstanceFile(const std::string& name, const std::filesystem::path& directory);
// For a client that found `seen` to be dead (nothing answers on its port): removes
// the file only if it still describes that same pid and token, so a file a new host
// has just written is left alone. Never throws.
void removeInstanceFileIfMatches(const InstanceInfo& seen, const std::filesystem::path& directory);
// All live instances in the directory, sorted by name.
std::vector<InstanceInfo> listInstances(const std::filesystem::path& directory);

// Name of the system-wide lock a host holds for the life of its process: one host per
// instance name per instances directory.
std::string instanceLockName(const std::string& name, const std::filesystem::path& directory);
// Where a host that failed to start leaves its reason, for the client that spawned it (a
// GUI-subsystem process has no console to print to).
std::filesystem::path startupErrorFile(const std::string& name, const std::filesystem::path& directory);

// A host that has taken the lock but is not ready yet (loading its project can take a
// while) says so in <instance>.starting = {"pid", "startedAt"}, so a client whose own
// host lost the race keeps waiting for it instead of giving up. The host removes the
// marker once its discovery file is written, or when it fails.
void writeStartingMarker(const std::string& name, const std::filesystem::path& directory);  // this process; never throws
void removeStartingMarker(const std::string& name, const std::filesystem::path& directory);  // never throws
// The pid of the live process that is starting this instance, if there is one.
std::optional<long long> startingHost(const std::string& name, const std::filesystem::path& directory);

// Which project a host has open: <instance>.project = {"pid", "startedAt", "dir", "name",
// "opened"}, next to the discovery file, kept up to date by the host, which names a project
// before it begins to load it. Lets a double-click on a project and project.open find the
// window (or the agent) that already has it, without asking every host over RPC, and an MCP
// client notice that the project it works in was replaced. `projectDirectory` is empty while
// it was never saved, `opened` is Session::projectNumber(). Never throws; false when the file
// could not be written just now (a client is reading it): try again.
bool writeInstanceProject(const std::string& name, const std::filesystem::path& projectDirectory,
                          const std::string& projectName, const std::filesystem::path& directory, int opened = 1);
void removeInstanceProject(const std::string& name, const std::filesystem::path& directory);
struct InstanceProject {
  std::filesystem::path directory;  // empty: never saved, no project file, or its host is gone
  std::string name;
  long long pid = 0;  // 0: no project file (hosts up to 0.3.0 write none), or its host is gone
  int opened = 0;     // another number: another project, even when neither was ever saved
};
InstanceProject readInstanceProject(const std::string& name, const std::filesystem::path& directory);
// The same of a host that may have ended: hosts leave the file behind, so that a client that
// worked in it finds where the human saved the project before they closed the window.
InstanceProject lastInstanceProject(const std::string& name, const std::filesystem::path& directory);
// The live instances that have `projectDirectory` open, sorted by name.
std::vector<InstanceInfo> instancesWithProject(const std::filesystem::path& projectDirectory,
                                               const std::filesystem::path& directory);
// The host that is starting right now to open `projectDirectory` (it writes its .project
// file before it loads anything): somebody to wait for instead of opening it twice.
std::optional<std::string> instanceOpeningProject(const std::filesystem::path& projectDirectory,
                                                  const std::filesystem::path& directory);
// The instance name for a project that needs a host of its own because the usual one is
// busy: "Cancao-Nova-3fa2c1", always the same for the same folder.
std::string instanceNameForProject(const std::filesystem::path& projectDirectory);
// Name of the system-wide lock that whoever opens a project for a human holds from looking
// for a host that has it until one says so in its .project file (src/host/OpenRequest.h).
std::string projectLockName(const std::filesystem::path& projectDirectory, const std::filesystem::path& directory);
// [{"instance", "pid", "project", "dir", "version"}] of every live host, sorted by instance;
// project and dir are null while its project has never been saved.
json describeInstances(const std::filesystem::path& directory);

long long currentProcessId();
bool isProcessAlive(long long pid);
// Opaque creation time of a running process; 0 when it cannot be told (no such
// process, not ours to inspect, or a platform without the information).
long long processStartTime(long long pid);
// True when `pid` is running and, if `startedAt` is known, is still the process that
// was started then (not an unrelated one that inherited the pid).
bool isSameProcess(long long pid, long long startedAt);

}  // namespace maxdaw
