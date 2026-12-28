#include "ui/live/NowRenderer.h"

#include <algorithm>
#include <chrono>
#include <system_error>
#include <utility>

#if defined(_WIN32)
#include <windows.h>
// after windows.h
#include <psapi.h>
#endif

#include "core/commands/CommandError.h"
#include "core/live/Language.h"
#include "core/model/TempoMap.h"
#include "core/rpc/InstanceDiscovery.h"
#include "core/rpc/RpcClient.h"
#include "core/util/DetachedProcess.h"
#include "core/util/Files.h"
#include "ui/util/UiText.h"

namespace maxdaw::ui {

namespace {

constexpr const char* kInstance = "live-listen";
constexpr const char* kPrefix = "now-";  // of everything this makes in live/listen
constexpr auto kPoll = std::chrono::milliseconds(200);
constexpr auto kRetry = std::chrono::milliseconds(1500);
constexpr auto kStartWithin = std::chrono::minutes(5);  // sample players load before a host answers
constexpr int kConnectMs = 1000;  // cannot be cancelled
constexpr int kAuthMs = 5000;
constexpr double kSpareGb = 4.0;  // that has to stay free besides what the instruments take
constexpr double kSpareForTracksGb = 2.0;
constexpr double kSpareOnDiskGb = 10.0;
constexpr double kGb = 1024.0 * 1024.0 * 1024.0;
constexpr double kFrameGb = 2 * 4 / kGb;

struct Cancelled {};

std::filesystem::path listenDirectory() { return live::directory() / "listen"; }

juce::String speak(const char* english, const char* portuguese) { return toJuce(live::say(english, portuguese)); }

// One that has just ended, or plays, may hold a file for a moment.
void removeSoon(const std::filesystem::path& file) {
  std::error_code ec;
  for (int tries = 0; std::filesystem::exists(file, ec) && !std::filesystem::remove(file, ec) && tries < 10; ++tries)
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
}

// How much the plugins of a project take, by the host that has them loaded.
double usedByHost(const live::HostSeen& host) {
  double used = 0;
#if defined(_WIN32)
  if (const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, FALSE, static_cast<DWORD>(host.pid)); process != nullptr) {
    PROCESS_MEMORY_COUNTERS counters{};
    if (GetProcessMemoryInfo(process, &counters, sizeof(counters)) != 0) used = static_cast<double>(counters.WorkingSetSize);
    CloseHandle(process);
  }
#else
  juce::ignoreUnused(host);
#endif
  return used / kGb;
}

// The versions of before: each is as large as a mix. One that plays goes with the next. The tracks
// of a version are called like it.
void removeAllBut(const std::filesystem::path& file) {
  std::error_code ec;
  for (std::filesystem::directory_iterator it(listenDirectory(), ec), end; !ec && it != end; it.increment(ec)) {
    std::error_code ignored;
    const std::string name = files::toUtf8(it->path().filename());
    if (name.starts_with(kPrefix) && !name.starts_with(files::toUtf8(file.stem()))) std::filesystem::remove_all(it->path(), ignored);
  }
}

juce::String reason(const CommandError& error) {
  if (error.code == errc::connection) return speak("that MaxDaw does not answer any more", "aquele MaxDaw não responde mais");
  return toJuce(error.what());
}

}  // namespace

// The MaxDaw that renders. It never outlives this object, nor this process.
struct NowRenderer::Child {
  SpawnedProcess process;
#if defined(_WIN32)
  HANDLE job = nullptr;

  explicit Child(SpawnedProcess started) : process(std::move(started)) {
    job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_PRIORITY_CLASS;
    limits.BasicLimitInformation.PriorityClass = BELOW_NORMAL_PRIORITY_CLASS;
    if (job != nullptr) SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
    const HANDLE handle = OpenProcess(PROCESS_SET_QUOTA | PROCESS_TERMINATE, FALSE, static_cast<DWORD>(process.pid()));
    if (handle == nullptr) return;
    if (job != nullptr) AssignProcessToJobObject(job, handle);
    CloseHandle(handle);
  }
  ~Child() {
    if (job == nullptr) return;
    TerminateJobObject(job, 1);
    CloseHandle(job);
  }
#else
  explicit Child(SpawnedProcess started) : process(std::move(started)) {}
#endif
};

NowRenderer::NowRenderer(juce::File program) : program_(std::move(program)) {}

NowRenderer::~NowRenderer() {
  cancel();
  if (thread_.joinable()) thread_.join();
}

bool NowRenderer::usesPlugins(const Project& project) {
  bool found = false;
  project.forEachSlot([&](const PluginSlot& slot) { found = found || slot.plugin.rfind("builtin:", 0) != 0; });
  return found;
}

juce::String NowRenderer::memoryProblem(const live::HostSeen& host, const Project& project) {
#if defined(_WIN32)
  if (!usesPlugins(project)) return {};
  MEMORYSTATUSEX memory{};
  memory.dwLength = sizeof(memory);
  if (GlobalMemoryStatusEx(&memory) == 0) return {};
  const double needed = usedByHost(host) + kSpareGb;
  const double free = static_cast<double>(memory.ullAvailPhys) / kGb;
  if (free >= needed) return {};
  return speak("Not enough memory to load the instruments a second time: ", "Falta memória para carregar os instrumentos outra vez: ") + juce::String(free, 1) +
         speak(" GB are free, about ", " GB livres, seriam precisos uns ") + juce::String(needed, 1) + speak(" GB are needed.", " GB.");
#else
  juce::ignoreUnused(host, project);
  return {};
#endif
}

bool NowRenderer::canHaveTracks(const live::HostSeen& host, const Project& project) {
  std::size_t tracks = 0;
  double seconds = 0;
  for (const Track& track : project.tracks) {
    if (!track.clips.empty()) ++tracks;
    for (const Clip& clip : track.clips) seconds = std::max(seconds, beatsToSeconds(project, clip.end()));
  }
  if (tracks < 2) return false;
  // All of them are in memory until they are written.
  const double needed = static_cast<double>(project.tracks.size()) * seconds * project.sampleRate * kFrameGb;
#if defined(_WIN32)
  MEMORYSTATUSEX memory{};
  memory.dwLength = sizeof(memory);
  // Besides the instruments, which are still there then.
  const double instruments = usesPlugins(project) ? usedByHost(host) : 0.0;
  if (GlobalMemoryStatusEx(&memory) == 0 || static_cast<double>(memory.ullAvailPhys) / kGb < 1.3 * needed + instruments + kSpareForTracksGb) return false;
#else
  juce::ignoreUnused(host);
#endif
  std::error_code ec;
  const auto space = std::filesystem::space(live::directory(), ec);
  return !ec && static_cast<double>(space.available) / kGb >= needed + kSpareOnDiskGb;
}

void NowRenderer::removeOld() {
  std::error_code ec;
  for (std::filesystem::directory_iterator it(listenDirectory(), ec), end; !ec && it != end; it.increment(ec)) {
    std::error_code ignored;
    // data/ stays: it has the list of plugins. What is being played cannot be removed, and stays too.
    if (it->path().filename() != "data") std::filesystem::remove_all(it->path(), ignored);
  }
}

void NowRenderer::start(const live::HostSeen& host, const juce::String& title, bool tracks) {
  if (isAtWork()) return;
  if (thread_.joinable()) thread_.join();
  cancelled_ = false;
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    status_ = {};
    status_.running = true;
    status_.text = speak("Copying the project", "Copiando o projeto");
  }
  thread_ = std::thread([this, host, title, tracks] { run(host, title, tracks); });
}

void NowRenderer::cancel() {
  cancelled_ = true;
  const std::lock_guard<std::mutex> lock(mutex_);
  child_.reset();  // the call to it then fails
}

NowRenderer::Status NowRenderer::status() const {
  const std::lock_guard<std::mutex> lock(mutex_);
  return status_;
}

void NowRenderer::taken() {
  const std::lock_guard<std::mutex> lock(mutex_);
  status_.error.clear();
  status_.take.reset();
  status_.tracks.clear();
}

void NowRenderer::say(const juce::String& text, double fraction) {
  const std::lock_guard<std::mutex> lock(mutex_);
  status_.text = text;
  status_.fraction = fraction;
}

void NowRenderer::run(live::HostSeen host, juce::String title, bool tracks) {
  const auto pause = [&](std::chrono::milliseconds time) {
    for (auto left = time; left > std::chrono::milliseconds(0) && !cancelled(); left -= kPoll) std::this_thread::sleep_for(std::min(left, std::chrono::milliseconds(kPoll)));
    if (cancelled()) throw Cancelled{};
  };
  const std::filesystem::path folder = listenDirectory() / files::fromUtf8(kPrefix + live::newId());
  const std::filesystem::path file = listenDirectory() / files::fromUtf8(files::toUtf8(folder.filename()) + ".wav");
  const std::filesystem::path data = listenDirectory() / "data";
  std::optional<live::Take> take;
  std::map<std::string, live::Take> parts;
  juce::String error;
  try {
    // --- the copy ---
    std::int64_t at = 0;
    for (;;) {
      const auto info = readInstanceFile(host.instance, host.instances);
      if (!info || info->pid != host.pid) throw CommandError(errc::connection, "The host has ended", {});
      RpcClient agent;
      agent.setIdentity("MaxDaw Live", "human");
      agent.giveUpWhen([this] { return cancelled(); });  // it may be loading an instrument for a minute
      agent.connect(info->port, info->token, kConnectMs, kAuthMs);
      at = live::nowMs();
      try {
        agent.call("project.snapshot", {{"dir", files::toUtf8(folder)}});
        break;
      } catch (const CommandError& busy) {
        if (busy.code != errc::state) throw;
      }
      say(speak("Waiting for a moment in which the agent's instruments are free", "Esperando uma brecha entre as gravações do agente"));
      pause(kRetry);
    }

    // --- a MaxDaw for it ---
    say(speak("Loading the copy", "Carregando a cópia"));
    std::error_code ec;
    files::createDirectories(data);
    for (const char* name : {"plugin-cache.json", "instruments"})
      if (std::filesystem::exists(host.data / name, ec))
        std::filesystem::copy(host.data / name, data / name, std::filesystem::copy_options::recursive | std::filesystem::copy_options::overwrite_existing, ec);
    const std::filesystem::path instances = data / "instances";
    std::filesystem::remove(startupErrorFile(kInstance, instances), ec);
    EnvironmentChanges environment = {{"MAXDAW_DATA_DIR", files::toUtf8(data)}, {"MAXDAW_LIVE", "off"}, {"MAXDAW_AUDIO", "off"}};
    for (const char* variable : {"MAXDAW_INSTANCE", "MAXDAW_MEDIA_DIR", "MAXDAW_AUTHOR", "MAXDAW_AUTHOR_KIND", "MAXDAW_SONG"})
      environment.push_back({variable, std::nullopt});
    SpawnedProcess started = spawnDetached(files::fromUtf8(toStd(program_.getFullPathName())), {"--headless", "--instance", kInstance, "--project", files::toUtf8(folder)}, data, environment);
    if (!started) throw CommandError(errc::io, "A second MaxDaw could not be started", {});
    {
      const std::lock_guard<std::mutex> lock(mutex_);
      child_ = std::make_unique<Child>(started);
      if (cancelled()) throw Cancelled{};  // and it ends with it, below
    }
    std::optional<InstanceInfo> info;
    const auto until = std::chrono::steady_clock::now() + kStartWithin;
    while (!(info = readInstanceFile(kInstance, instances)) || info->pid != started.pid()) {
      pause(kPoll);
      if (started.exitCode() || std::chrono::steady_clock::now() > until) {
        std::string why;
        try {
          why = files::readText(startupErrorFile(kInstance, instances));
        } catch (const CommandError&) {
        }
        throw CommandError(errc::state, why.empty() ? live::say("the copy could not be opened", "a cópia não pôde ser aberta") : why, {});
      }
    }

    // --- the file ---
    RpcClient renderer;
    renderer.giveUpWhen([this] { return cancelled(); });
    renderer.connect(info->port, info->token, kConnectMs, kAuthMs);
    say(speak("Rendering", "Renderizando"), 0);
    json request = {{"file", files::toUtf8(file)}, {"analyze", false}, {"bitDepth", 32}};
    if (tracks) request["tracks"] = json::array({"*"});
    const json result = renderer.call("render", request, 0,
                                      [&](double fraction, const std::string&) { say(speak("Rendering", "Renderizando"), fraction); });
    live::Take done;
    done.kind = live::Take::Kind::Mix;
    done.id = files::toUtf8(folder.filename());
    done.what = toStd(title);
    done.at = at;
    done.file = file;
    done.seconds = live::valueOr(result, "durationSec", 0.0);
    for (const auto& [track, path] : live::valueOr(result, "stems", std::map<std::string, std::string>())) {
      live::Take part = done;
      part.kind = live::Take::Kind::Part;
      part.id = done.id + ":" + track;
      part.file = files::fromUtf8(path);
      part.alone = true;
      parts[track] = std::move(part);
    }
    take = std::move(done);
  } catch (const Cancelled&) {
  } catch (const CommandError& failure) {
    if (!cancelled()) error = speak("The song as it is now cannot be played: ", "Não deu para tocar a versão de agora: ") + reason(failure);
  } catch (const std::exception& failure) {
    if (!cancelled()) error = speak("The song as it is now cannot be played: ", "Não deu para tocar a versão de agora: ") + toJuce(failure.what());
  }
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    child_.reset();
  }
  std::error_code ec;
  if (take && !cancelled()) {
    removeAllBut(file);  // the copy of the project too
  } else {
    // What a MaxDaw had begun that was ended in the middle of it: the file and those of its tracks.
    std::vector<std::filesystem::path> begun;
    for (std::filesystem::directory_iterator it(listenDirectory(), ec), end; !ec && it != end; it.increment(ec))
      if (it->path() != folder && files::toUtf8(it->path().filename()).starts_with(files::toUtf8(folder.filename()))) begun.push_back(it->path());
    for (const std::filesystem::path& each : begun) removeSoon(each);
  }
  std::filesystem::remove_all(folder, ec);
  const std::lock_guard<std::mutex> lock(mutex_);
  status_ = {};
  if (cancelled()) return;
  status_.error = error;
  status_.take = std::move(take);
  status_.tracks = std::move(parts);
}

}  // namespace maxdaw::ui
