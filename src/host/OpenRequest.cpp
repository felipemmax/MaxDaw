#include "host/OpenRequest.h"

#include <chrono>
#include <map>
#include <optional>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#endif

#include "core/Version.h"
#include "core/commands/CommandError.h"
#include "core/model/Project.h"
#include "core/rpc/InstanceDiscovery.h"
#include "core/rpc/RpcClient.h"
#include "core/rpc/RunningHost.h"
#include "core/util/Files.h"

namespace maxdaw {

namespace {

using Clock = std::chrono::steady_clock;

constexpr auto kPoll = std::chrono::milliseconds(50);
// A lock held by a process that neither runs nor says it is starting belongs to one between
// those two, or on its way out; so does a connection that breaks off. After this long it is
// one we cannot reach.
constexpr auto kSilentHostGrace = std::chrono::seconds(5);
// Sample libraries can take minutes; a host that takes longer than this is stuck.
constexpr auto kLoadingPatience = std::chrono::minutes(5);
constexpr int kStatusTimeoutMs = 5000;
constexpr int kMaxInstancesPerProject = 9;

// The human asked for this through a window that is not there yet.
void identify(RpcClient& client) { client.setIdentity("human", "human"); }

// Brings the window of the host `client` is connected to in front of the others, which
// Windows allows only with the permission of the process the user is dealing with: this one.
// Waits for a host that is loading a project, and for its first window, which can take many
// seconds itself (graphics initialisation).
void showWindow(RpcClient& client, const InstanceInfo& host) {
#if defined(_WIN32)
  AllowSetForegroundWindow(static_cast<DWORD>(host.pid));
#else
  (void)host;
#endif
  constexpr auto patience = std::chrono::duration_cast<std::chrono::milliseconds>(kLoadingPatience);
  client.call("host.showWindow", json::object(), static_cast<int>(patience.count()));
}

bool samePath(const std::filesystem::path& a, const std::filesystem::path& b) {
  std::error_code ec;
  return std::filesystem::equivalent(a, b, ec);
}

// Whether `host` has `project` open or is loading it. One that publishes no project is asked:
// usually it was never saved, but hosts up to 0.3.0 do not publish it at all, and right after
// an update an agent's old host can still be running with this very project.
bool hasProject(const InstanceInfo& host, const std::filesystem::path& project) {
  const std::filesystem::path published = readInstanceProject(host.name, instancesDirectory()).directory;
  if (!published.empty()) return samePath(published, project);
  try {
    RpcClient client;
    identify(client);
    if (!connectToRunningHost(client, host.name)) return false;
    const json open = client.call("host.status", json::object(), kStatusTimeoutMs).value("project", json::object());
    return open.contains("dir") && open["dir"].is_string() && samePath(files::fromUtf8(open["dir"].get<std::string>()), project);
  } catch (const CommandError&) {
    return false;  // it does not answer: nothing to learn from it
  }
}

std::optional<InstanceInfo> hostWithProject(const std::filesystem::path& project) {
  const auto known = instancesWithProject(project, instancesDirectory());
  if (!known.empty()) return known.front();
  for (const auto& info : listInstances(instancesDirectory()))
    if (hasProject(info, project)) return info;
  return std::nullopt;
}

// Whether a host has announced since the last look that it opens `project`: File > Open and an
// agent's project.open do not take the project's lock.
bool announcedMeanwhile(const std::filesystem::path& project) {
  return !project.empty() && (!instancesWithProject(project, instancesDirectory()).empty() ||
                              instanceOpeningProject(project, instancesDirectory()).has_value());
}

// Step 3. True when the running `instance` took the project over and shows it. Throws
// E_CONNECTION when it ends meanwhile.
bool openInUnusedHost(const std::string& instance, const std::filesystem::path& project, OpenTarget& target) {
  RpcClient client;
  identify(client);
  std::optional<InstanceInfo> host;
  try {
    host = connectToRunningHost(client, instance);
    // An older host could misread the project; a newer one is not ours to fill either.
    if (!host || host->version != kVersion) return false;
    const json open = client.call("host.status", json::object(), kStatusTimeoutMs).at("project");
    if (!open.at("dir").is_null() || open.at("dirty") != false || open.at("tracks") != 0 || open.at("name") != Project{}.name)
      return false;
  } catch (const std::exception&) {
    return false;  // busy with something, or not answering: leave it alone
  }
  try {
    client.call("project.open", json{{"dir", files::toUtf8(project)}});
  } catch (const CommandError& e) {
    // Somebody began to use it this very moment. Anything else is wrong with the project.
    if (e.code == errc::state) return false;
    throw;
  }
  showWindow(client, *host);
  target.instance = instance;
  target.pid = host->pid;
  return true;
}

// Shows the window of the running `host`. False when there is no such host any more.
bool showHost(const InstanceInfo& host, OpenTarget& target) {
  RpcClient client;
  identify(client);
  if (!connectToRunningHost(client, host.name)) return false;
  showWindow(client, host);
  target.instance = host.name;
  target.pid = host.pid;
  return true;
}

// One look at every place where `project` can go. nullopt: there is something to wait for,
// look again from the top, because what it turns into may be this very project.
class Search {
 public:
  Search(const std::filesystem::path& project, const std::string& preferredInstance)
      : project_(project), candidates_{preferredInstance} {
    if (project.empty()) return;
    const std::string own = instanceNameForProject(project);
    candidates_.push_back(own);
    // Its name is taken when a human opened another project in that window meanwhile.
    for (int n = 2; n <= kMaxInstancesPerProject; ++n) candidates_.push_back(own + "-" + std::to_string(n));
  }

  std::optional<OpenTarget> look() {
    const std::filesystem::path directory = instancesDirectory();
    OpenTarget target;
    if (!project_.empty()) {
      if (const auto host = hostWithProject(project_)) {
        // A host that was loading it can have failed to: then it does not have it now.
        if (showHost(*host, target) && hasProject(*host, project_)) return target;
        return std::nullopt;
      }
      if (instanceOpeningProject(project_, directory)) return std::nullopt;
    }
    for (const std::string& name : candidates_) {
      if ((target.lock = takeInstance(name)) != nullptr) {
        if (announcedMeanwhile(project_)) return std::nullopt;
        target.instance = name;
        return target;
      }
      if (const auto host = readInstanceFile(name, directory)) {
        if (project_.empty()) return showHost(*host, target) ? std::optional(std::move(target)) : std::nullopt;
        if (name == candidates_.front() && openInUnusedHost(name, project_, target)) return target;
        continue;
      }
      if (startingHost(name, directory)) {
        // One that has announced another project is not for us. Without a project it may turn
        // out to be unused.
        const std::filesystem::path announced = readInstanceProject(name, directory).directory;
        if (!project_.empty() && !announced.empty() && !samePath(announced, project_)) continue;
        return std::nullopt;
      }
      const auto since = silentSince_.try_emplace(name, Clock::now()).first->second;
      if (Clock::now() - since < kSilentHostGrace) return std::nullopt;
    }
    throw CommandError(errc::connection,
                       "MaxDaw is already running as instance '" + candidates_.front() + "', but it cannot be reached",
                       "Try again in a moment. If that does not help, end maxdaw-host.exe or MaxDaw-App.exe in the Task Manager.");
  }

 private:
  const std::filesystem::path project_;
  std::vector<std::string> candidates_;  // the instances to try, best first
  std::map<std::string, Clock::time_point> silentSince_;
};

}  // namespace

std::unique_ptr<juce::InterProcessLock> takeInstance(const std::string& instance) {
  const std::string name = instanceLockName(instance, instancesDirectory());
  auto lock = std::make_unique<juce::InterProcessLock>(juce::String::fromUTF8(name.c_str()));
  if (!lock->enter(0)) return nullptr;
  // Whoever writes MAXDAW_DATA_DIR in another way gets a lock of another name for the same
  // folder. The files in there tell of that host too, and must not be overwritten.
  const auto isOther = [](long long pid) { return pid != currentProcessId(); };
  if (const auto host = readInstanceFile(instance, instancesDirectory()); host && isOther(host->pid)) return nullptr;
  if (const auto starting = startingHost(instance, instancesDirectory()); starting && isOther(*starting)) return nullptr;
  return lock;
}

OpenTarget openForHuman(const std::filesystem::path& project, const std::string& preferredInstance) {
  std::unique_ptr<juce::InterProcessLock> projectLock;
  if (!project.empty())
    projectLock = std::make_unique<juce::InterProcessLock>(
        juce::String::fromUTF8(projectLockName(project, instancesDirectory()).c_str()));
  bool locked = projectLock == nullptr;
  Search search(project, preferredInstance);
  std::optional<Clock::time_point> brokenOffSince;
  const auto deadline = Clock::now() + kLoadingPatience;
  for (;; std::this_thread::sleep_for(kPoll)) {
    if (Clock::now() >= deadline)
      throw CommandError(errc::connection, "Another MaxDaw is still starting and does not get ready",
                         "End maxdaw-host.exe or MaxDaw-App.exe in the Task Manager and try again.");
    if (!locked) locked = projectLock->enter(0);
    if (!locked) continue;
    try {
      if (auto target = search.look()) {
        if (target->lock) target->projectLock = std::move(projectLock);
        return std::move(*target);
      }
      brokenOffSince.reset();
    } catch (const CommandError& e) {
      // Most likely that host was ending: soon there is none, and another place to go.
      if (e.code != errc::connection) throw;
      if (!brokenOffSince) brokenOffSince = Clock::now();
      if (Clock::now() - *brokenOffSince >= kSilentHostGrace) throw;
    }
  }
}

}  // namespace maxdaw
