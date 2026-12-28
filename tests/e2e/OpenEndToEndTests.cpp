// End-to-end: a human opens a project from outside MaxDaw. The real "Open in MaxDaw.exe"
// (maxdaw-open.exe), a project given to maxdaw-host.exe, and `maxdaw open`; which window
// each of them ends in is specified in src/host/OpenRequest.h.
//
// The windows are real, on the private desktop of these tests (Main.cpp). What they start
// through the launcher runs in a job object: it cannot outlive the test.

#if defined(_WIN32)

#include <atomic>
#include <chrono>
#include <thread>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "Sandbox.h"
#include "core/commands/CommandError.h"
#include "core/rpc/RpcServer.h"
#include "core/session/OpenInfo.h"
#include "core/session/ProjectFolder.h"

#include <winioctl.h>  // needs windows.h, which Sandbox.h includes

using namespace maxdaw;
using namespace maxdaw::test;
using Catch::Matchers::ContainsSubstring;

namespace {

namespace fs = std::filesystem;

// The human at the desktop: starts programs the way Explorer does. Everything they start is
// ended with this object.
class Desktop {
 public:
  Desktop() : job_(CreateJobObjectW(nullptr, nullptr)) {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &limits, sizeof limits);
  }
  ~Desktop() {
    for (const HANDLE process : started_) CloseHandle(process);
    CloseHandle(job_);
  }
  Desktop(const Desktop&) = delete;
  Desktop& operator=(const Desktop&) = delete;

  // Returns a number for exitCode().
  std::size_t start(const fs::path& program, const fs::path& argument = {}) {
    std::wstring line = L"\"" + program.wstring() + L"\"";
    if (!argument.empty()) line += L" \"" + argument.wstring() + L"\"";
    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    PROCESS_INFORMATION process{};
    REQUIRE(CreateProcessW(program.c_str(), line.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr,
                           program.parent_path().c_str(), &startup, &process) != 0);
    AssignProcessToJobObject(job_, process.hProcess);
    ResumeThread(process.hThread);
    CloseHandle(process.hThread);
    started_.push_back(process.hProcess);
    return started_.size() - 1;
  }

  // -1: still running after 30 s.
  int exitCode(std::size_t index) const {
    DWORD code = 0;
    if (WaitForSingleObject(started_[index], 30000) != WAIT_OBJECT_0 || GetExitCodeProcess(started_[index], &code) == 0) return -1;
    return static_cast<int>(code);
  }

  // How many of the processes started here, and by those, are running.
  int running() const {
    JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info{};
    QueryInformationJobObject(job_, JobObjectBasicAccountingInformation, &info, sizeof info, nullptr);
    return static_cast<int>(info.ActiveProcesses);
  }

  // Waits for a message box of these processes, closes it and returns its text.
  std::string dismissMessageBox() const {
    struct Search {
      HANDLE job;
      HWND box = nullptr;
      std::wstring text;
    } search{job_};
    waitUntil([&] {
      EnumWindows(
          [](HWND window, LPARAM param) -> BOOL {
            auto& found = *reinterpret_cast<Search*>(param);
            wchar_t name[16] = {};
            GetClassNameW(window, name, 16);
            DWORD pid = 0;
            GetWindowThreadProcessId(window, &pid);
            BOOL ours = FALSE;
            if (const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
              IsProcessInJob(process, found.job, &ours);
              CloseHandle(process);
            }
            if (ours == FALSE || std::wstring(name) != L"#32770" || !IsWindowVisible(window)) return TRUE;
            found.box = window;
            return FALSE;
          },
          reinterpret_cast<LPARAM>(&search));
      return search.box != nullptr;
    });
    if (search.box == nullptr) return "(no message box)";
    EnumChildWindows(
        search.box,
        [](HWND child, LPARAM param) -> BOOL {
          wchar_t text[2048] = {};
          GetWindowTextW(child, text, 2048);
          reinterpret_cast<Search*>(param)->text += std::wstring(text) + L"\n";
          return TRUE;
        },
        reinterpret_cast<LPARAM>(&search));
    PostMessageW(search.box, WM_CLOSE, 0, 0);
    return juce::String(search.text.c_str()).toStdString();
  }

 private:
  HANDLE job_;
  std::vector<HANDLE> started_;
};

// Keeps whoever opens `file` waiting until release(), as a project that takes long to load
// does: the system asks the holder of an oplock first.
class SlowFile {
 public:
  explicit SlowFile(const fs::path& file)
      : file_(CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                          FILE_FLAG_OVERLAPPED, nullptr)) {
    REQUIRE(file_ != INVALID_HANDLE_VALUE);
    DeviceIoControl(file_, FSCTL_REQUEST_BATCH_OPLOCK, nullptr, 0, nullptr, 0, nullptr, &request_);
    REQUIRE(GetLastError() == ERROR_IO_PENDING);  // granted
  }
  ~SlowFile() { release(); }
  SlowFile(const SlowFile&) = delete;
  SlowFile& operator=(const SlowFile&) = delete;

  void release() {
    if (file_ == INVALID_HANDLE_VALUE) return;
    CancelIo(file_);
    CloseHandle(file_);
    file_ = INVALID_HANDLE_VALUE;
  }

 private:
  HANDLE file_;
  OVERLAPPED request_{};
};

// Windows wants to log off: asks every window of the process, as it does. Returns whether
// one of them objects; a process that agrees ends (and its last windows then answer nothing).
bool objectsToLogOff(long long pid) {
  struct Search {
    DWORD pid;
    bool objects = false;
  } search{static_cast<DWORD>(pid)};
  EnumWindows(
      [](HWND window, LPARAM param) -> BOOL {
        auto& asked = *reinterpret_cast<Search*>(param);
        DWORD owner = 0;
        GetWindowThreadProcessId(window, &owner);
        DWORD_PTR answer = 1;
        if (owner == asked.pid && SendMessageTimeoutW(window, WM_QUERYENDSESSION, 0, 0, SMTO_BLOCK, 20000, &answer) != 0 && answer == 0)
          asked.objects = true;
        return TRUE;
      },
      reinterpret_cast<LPARAM>(&search));
  return search.objects;
}

// A sandbox where double-clicks can happen.
struct OpenSandbox : Sandbox {
  OpenSandbox() { setEnvironment("MAXDAW_AUDIO", "off"); }
  ~OpenSandbox() { setEnvironment("MAXDAW_AUDIO", ""); }

  // A saved project with one track, in a folder a musician would make. No host is left running.
  fs::path makeProject(const std::string& name) const {
    const fs::path directory = root() / files::fromUtf8("Músicas novas") / files::fromUtf8(name);
    REQUIRE(run({"project.new", "--name", name, "--dir", files::toUtf8(directory)}).exitCode == 0);
    REQUIRE(run({"track.add", "--name", "Violão"}).exitCode == 0);
    REQUIRE(run({"project.save"}).exitCode == 0);
    REQUIRE(run({"host", "stop"}).exitCode == 0);
    return directory;
  }

  // The host that has `project` open, once there is one.
  std::string instanceWith(const fs::path& project) const {
    waitUntil([&] { return !instancesWithProject(project, instancesDir()).empty(); });
    const auto found = instancesWithProject(project, instancesDir());
    return found.size() == 1 ? found.front().name : std::to_string(found.size()) + " instances";
  }

  json status(const std::string& instance) const { return runOn(instance, {"host", "status"}).parsed(); }

  // Without <instance>.project, which stays to say where a project was saved last.
  std::vector<std::string> instanceFiles() const {
    std::vector<std::string> names;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(instancesDir(), ec))
      if (entry.path().extension() != ".project") names.push_back(files::toUtf8(entry.path().filename()));
    return names;
  }
};

const fs::path kBin = files::fromUtf8(MAXDAW_BIN_DIR);

}  // namespace

TEST_CASE("a double-click in a project folder opens its window, once", "[e2e][open]") {
  OpenSandbox sandbox;
  const fs::path project = sandbox.makeProject("Canção nº 1 (demo)");
  const fs::path launcher = project / kLauncherFileName;
  REQUIRE(fs::is_regular_file(launcher));

  // An impatient double double-click: both end in the same window. While somebody else is
  // looking for the MaxDaw of this project, they do not start one.
  juce::InterProcessLock opening(juce::String::fromUTF8(projectLockName(project, instancesDirectory()).c_str()));
  REQUIRE(opening.enter(0));
  Desktop desktop;
  const auto first = desktop.start(launcher);
  const auto second = desktop.start(launcher);
  CHECK(desktop.exitCode(first) == 0);
  CHECK(desktop.exitCode(second) == 0);
  std::this_thread::sleep_for(std::chrono::milliseconds(700));
  CHECK(desktop.running() == 2);
  CHECK(sandbox.instanceFiles().empty());
  opening.exit();
  CHECK(sandbox.instanceWith(project) == "default");
  CHECK(waitUntil([&] { return desktop.running() == 1; }));

  const json status = sandbox.status("default");
  INFO(status.dump());
  CHECK(status["window"] == true);
  CHECK(status["headless"] == false);
  CHECK(status["project"]["name"] == "Canção nº 1 (demo)");
  CHECK(status["project"]["tracks"] == 1);

  // Later, with the window open: the same host again, also for an agent.
  CHECK(desktop.exitCode(desktop.start(launcher)) == 0);
  CHECK(waitUntil([&] { return desktop.running() == 1; }));
  const CliResult shown = sandbox.run({"open", files::toUtf8(project / "project.json")});
  INFO(shown.output);
  REQUIRE(shown.exitCode == 0);
  CHECK(shown.parsed() == json{{"instance", "default"},
                               {"pid", status["pid"]},
                               {"project", files::toUtf8(project)},
                               {"window", true},
                               {"started", false}});

  const json hosts = sandbox.run({"host", "list"}).parsed();
  REQUIRE(hosts.size() == 1);
  CHECK(hosts[0]["pid"] == status["pid"]);
  CHECK(hosts[0]["dir"] == files::toUtf8(project));

  // Closing leaves nothing behind.
  CHECK(sandbox.runOn("default", {"--as", "human", "host", "stop"}).exitCode == 0);
  CHECK(sandbox.instanceFiles().empty());
}

TEST_CASE("opening a project replaces nobody's work", "[e2e][open]") {
  OpenSandbox sandbox;
  const fs::path song = sandbox.makeProject("Song");
  const fs::path other = sandbox.makeProject("Outra música");
  const std::string songInstance = instanceNameForProject(song);

  // An agent is at work in "default" and has not saved yet.
  REQUIRE(sandbox.runOn("default", {"track.add", "--name", "Work"}).exitCode == 0);
  const json before = sandbox.status("default");

  // `maxdaw-host.exe <project.json>` is what "Open with" and a dropped file give.
  Desktop desktop;
  desktop.start(kBin / "maxdaw-host.exe", song / "project.json");
  CHECK(sandbox.instanceWith(song) == songInstance);
  json status = sandbox.status("default");
  CHECK(status["pid"] == before["pid"]);
  CHECK(status["window"] == false);
  CHECK(status["project"] == before["project"]);

  // A saved project is just as much in use.
  REQUIRE(sandbox.runOn("default", {"project.open", "--dir", files::toUtf8(other), "--discard"}).exitCode == 0);
  CHECK(sandbox.run({"open", files::toUtf8(song)}).parsed()["instance"] == songInstance);
  CHECK(sandbox.status("default")["project"]["dir"] == files::toUtf8(other));
  REQUIRE(sandbox.runOn(songInstance, {"--as", "human", "host", "stop"}).exitCode == 0);

  // A host nobody has used yet takes the project over instead of leaving a second window.
  REQUIRE(sandbox.runOn("default", {"host", "stop"}).exitCode == 0);
  const json unused = sandbox.runOn("default", {"host", "start"}).parsed();
  const CliResult opened = sandbox.runOn("default", {"open", files::toUtf8(song) + "/"});
  INFO(opened.output);
  REQUIRE(opened.exitCode == 0);
  CHECK(opened.parsed()["instance"] == "default");
  CHECK(opened.parsed()["pid"] == unused["pid"]);
  CHECK(opened.parsed()["started"] == false);
  status = sandbox.status("default");
  CHECK(status["window"] == true);
  CHECK(status["project"]["name"] == "Song");

  // It is the human's now: the agent that started the host works on it, but does not put
  // another project in its place.
  const CliResult taken = sandbox.runOn("default", {"project.new", "--name", "Agent song"}, true);
  CHECK(taken.exitCode == 1);
  CHECK_THAT(taken.output, ContainsSubstring("E_STATE") && ContainsSubstring("--instance"));
  REQUIRE(sandbox.runOn("default", {"track.add", "--name", "Work"}).exitCode == 0);

  // Windows shuts down after they closed the window: their unsaved work is asked about.
  REQUIRE(sandbox.runOn("default", {"--as", "human", "host.hideWindow"}).exitCode == 0);
  const long long pid = status["pid"];
  CHECK(objectsToLogOff(pid));
  CHECK(objectsToLogOff(pid));  // it tries again
  status = sandbox.status("default");
  CHECK(status["window"] == true);
  CHECK(status["project"]["dirty"] == true);

  // Saved and closed, the host is the agent's again, and nothing holds the shutdown.
  REQUIRE(sandbox.runOn("default", {"project.save"}).exitCode == 0);
  REQUIRE(sandbox.runOn("default", {"--as", "human", "host.hideWindow"}).exitCode == 0);
  CHECK(sandbox.runOn("default", {"project.new", "--name", "Agent song"}).exitCode == 0);
  objectsToLogOff(pid);
  CHECK(waitUntil([&] { return !isProcessAlive(pid); }));
}

TEST_CASE("a project an agent works on is the human's from their double-click on", "[e2e][open]") {
  OpenSandbox sandbox;
  const fs::path song = sandbox.makeProject("Song");
  const fs::path other = sandbox.makeProject("Outra música");
  REQUIRE(sandbox.runOn("default", {"project.open", "--dir", files::toUtf8(song)}).exitCode == 0);
  const auto opens = [&](const fs::path& project) {
    return sandbox.runOn("default", {"project.open", "--dir", files::toUtf8(project)}, true);
  };

  // An agent that shows its window does not bind itself.
  REQUIRE(sandbox.runOn("default", {"host.showWindow"}).exitCode == 0);
  REQUIRE(opens(other).exitCode == 0);
  REQUIRE(opens(song).exitCode == 0);

  Desktop desktop;
  CHECK(desktop.exitCode(desktop.start(song / kLauncherFileName)) == 0);
  CHECK(waitUntil([&] { return desktop.running() == 0; }));
  const CliResult taken = opens(other);
  CHECK(taken.exitCode == 1);
  CHECK_THAT(taken.output, ContainsSubstring("E_STATE") && ContainsSubstring("The human has"));
  CHECK(sandbox.runOn("default", {"project.new"}, true).exitCode == 1);
  CHECK(sandbox.status("default")["project"]["name"] == "Song");
  CHECK(sandbox.runOn("default", {"track.add"}).exitCode == 0);  // both work on it
  CHECK(sandbox.runOn("default", {"project.save"}).exitCode == 0);

  // Until they close it, which nobody does for them.
  const CliResult hidden = sandbox.runOn("default", {"host.hideWindow"}, true);
  CHECK(hidden.exitCode == 1);
  CHECK_THAT(hidden.output, ContainsSubstring("E_STATE") && ContainsSubstring("The human has"));
  CHECK(opens(other).exitCode == 1);
  CHECK(sandbox.status("default")["window"] == true);
  closeWindowsOf(sandbox.status("default")["pid"]);
  REQUIRE(waitUntil([&] { return sandbox.status("default")["window"] == false; }));
  CHECK(opens(other).exitCode == 0);
}

TEST_CASE("the project in the window is the human's once they did something with it", "[e2e][open]") {
  OpenSandbox sandbox;
  const fs::path mine = sandbox.root() / "songs" / files::fromUtf8("Minha Idéia");
  const fs::path elsewhere = sandbox.root() / "songs" / "Agent song";
  const auto agent = [&](std::vector<std::string> args) { return sandbox.runOn("default", args, true); };
  const auto human = [&](std::vector<std::string> args) {
    args.insert(args.begin(), {"--as", "human", "--author", "Ana"});
    return sandbox.runOn("default", args, true);
  };
  const auto refused = [&](const std::vector<std::string>& args) {
    const CliResult result = agent(args);
    INFO(args.front() << ": " << result.output);
    CHECK(result.exitCode == 1);
    CHECK_THAT(result.output, ContainsSubstring("E_STATE") && ContainsSubstring("The human has"));
  };

  // They start MaxDaw. Nothing is in it: an agent that is there first may use it.
  Desktop desktop;
  desktop.start(kBin / "maxdaw-host.exe");
  REQUIRE(waitUntil([&] { return readInstanceFile("default", sandbox.instancesDir()).has_value(); }));
  CHECK(agent({"project.new", "--name", "Empty"}).exitCode == 0);
  CHECK(agent({"project.new"}).exitCode == 0);

  // What it puts there is in front of the human who started this window.
  const fs::path sketch = sandbox.root() / "songs" / "Sketch";
  CHECK(agent({"project.new", "--name", "Sketch", "--dir", files::toUtf8(sketch)}).exitCode == 0);
  refused({"host", "stop", "--save"});
  refused({"project.new"});
  CHECK(human({"project.new"}).exitCode == 0);

  // They begin a song in it, without a folder.
  REQUIRE(human({"track.add", "--name", "Violão"}).exitCode == 0);
  refused({"project.new", "--name", "Mine"});
  refused({"host", "stop"});
  REQUIRE(human({"project.save", "--dir", files::toUtf8(mine)}).exitCode == 0);
  CHECK(sandbox.status("default")["project"]["name"] == "Minha Idéia");
  CHECK(waitUntil([&] { return sandbox.run({"host", "list"}).parsed()[0]["project"] == "Minha Idéia"; }));

  // An agent joins, finds what is not saved yet, and works in it.
  REQUIRE(human({"track.add", "--name", "Voz"}).exitCode == 0);
  const CliResult joined = sandbox.runOn("default", {"project.open", "--dir", files::toUtf8(mine)});
  INFO(joined.output);
  REQUIRE(joined.exitCode == 0);
  CHECK(joined.parsed()["alreadyOpen"] == true);
  CHECK(joined.parsed()["tracks"] == 2);
  CHECK(agent({"track.add", "--name", "Baixo"}).exitCode == 0);
  refused({"project.new", "--name", "Mine"});
  refused({"project.save", "--dir", files::toUtf8(elsewhere)});
  // It finishes the way it always does. Nothing is saved behind the refusal.
  refused({"host", "stop", "--save"});
  CHECK(sandbox.status("default")["project"]["dirty"] == true);
  CHECK(agent({"project.save"}).exitCode == 0);
  refused({"host", "stop"});
  CHECK(sandbox.status("default")["window"] == true);
  CHECK_FALSE(fs::exists(elsewhere));

  // Only when the human said so.
  CHECK(agent({"host", "stop", "--discard"}).exitCode == 0);
  CHECK(waitUntil([&] { return desktop.running() == 0; }));
}

TEST_CASE("what a human saves in a window that an agent opened is theirs", "[e2e][open]") {
  OpenSandbox sandbox;
  const fs::path song = sandbox.makeProject("Song");
  const auto agent = [&](std::vector<std::string> args) { return sandbox.runOn("default", args, true); };
  REQUIRE(agent({"project.open", "--dir", files::toUtf8(song)}).exitCode == 0);
  REQUIRE(agent({"host.showWindow"}).exitCode == 0);
  CHECK_FALSE(agent({"project.open", "--dir", files::toUtf8(song)}).output.find("alreadyOpen") != std::string::npos);

  // Nothing in it changes with a save.
  REQUIRE(sandbox.runOn("default", {"--as", "human", "project.save"}).exitCode == 0);
  const fs::path copy = sandbox.root() / "songs" / "Copy";
  const CliResult moved = agent({"project.save", "--dir", files::toUtf8(copy)});
  CHECK(moved.exitCode == 1);
  CHECK_THAT(moved.output, ContainsSubstring("The human has") && ContainsSubstring("version.save"));
  CHECK_FALSE(fs::exists(copy));

  // A version that an agent restores does not take it from them, and closing the window ends it.
  const CliResult kept = agent({"version.save", "--message", "one"});
  if (kept.exitCode == 0) {
    REQUIRE(agent({"track.add"}).exitCode == 0);
    REQUIRE(agent({"version.restore", "--commit", sandbox.runOn("default", {"version.list"}).parsed()["versions"][0]["commit"]}).exitCode == 0);
    CHECK(agent({"project.new"}).exitCode == 1);
  }
  closeWindowsOf(sandbox.status("default")["pid"]);
  REQUIRE(waitUntil([&] { return sandbox.status("default")["window"] == false; }));
  CHECK(agent({"project.save", "--dir", files::toUtf8(copy)}).exitCode == 0);
  CHECK(agent({"host", "stop"}).exitCode == 0);
}

TEST_CASE("the project a human listens to in the window is theirs", "[e2e][open]") {
  OpenSandbox sandbox;
  const fs::path song = sandbox.makeProject("Song");
  const auto agent = [&](std::vector<std::string> args) { return sandbox.runOn("default", args, true); };
  REQUIRE(agent({"project.open", "--dir", files::toUtf8(song)}).exitCode == 0);
  REQUIRE(agent({"host.showWindow"}).exitCode == 0);
  // An agent that plays it for them has not begun anything of theirs.
  REQUIRE(agent({"transport.play"}).exitCode == 0);
  REQUIRE(agent({"project.open", "--dir", files::toUtf8(song)}).exitCode == 0);

  // The command behind the window's Play button (tests/ui covers the button).
  REQUIRE(sandbox.runOn("default", {"--as", "human", "transport.play"}).exitCode == 0);
  const CliResult taken = agent({"project.new", "--name", "Agent song"});
  CHECK(taken.exitCode == 1);
  CHECK_THAT(taken.output, ContainsSubstring("The human has"));
  CHECK(sandbox.status("default")["project"]["name"] == "Song");
}

TEST_CASE("a project that is open in one MaxDaw is not opened by an agent in another", "[e2e][open]") {
  OpenSandbox sandbox;
  const fs::path song = sandbox.makeProject("Song");
  const std::string dir = files::toUtf8(song);
  const json shown = sandbox.ok({"open", dir});
  const std::string humans = shown.at("instance");
  const auto agent = [&](std::vector<std::string> args) { return sandbox.runOn("mine", args, true); };

  const CliResult refused = agent({"project.open", "--dir", dir});
  INFO(refused.output);
  CHECK(refused.exitCode == 1);
  CHECK_THAT(refused.output, ContainsSubstring("E_STATE") && ContainsSubstring("is open in the MaxDaw " + humans) &&
                                 ContainsSubstring("--instance " + humans));
  CHECK(sandbox.runOn(humans, {"project.open", "--dir", dir}).parsed()["alreadyOpen"] == true);

  // Two on purpose.
  const CliResult both = agent({"project.open", "--dir", dir, "--discard"});
  INFO(both.output);
  REQUIRE(both.exitCode == 0);
  CHECK(both.parsed()["alsoOpenIn"] == json{humans});
  REQUIRE(agent({"project.new"}).exitCode == 0);

  // A host that is gone without a word is in nobody's way.
  const long long pid = shown.at("pid");
  killProcess(pid);
  REQUIRE(waitUntil([&] { return !isProcessAlive(pid); }));
  CHECK_FALSE(agent({"project.open", "--dir", dir}).parsed().contains("alsoOpenIn"));
}

TEST_CASE("a host says which project it opens before it has loaded it", "[e2e][open]") {
  OpenSandbox sandbox;
  const fs::path song = sandbox.makeProject("Song");
  const fs::path heavy = sandbox.root() / "Heavy";
  files::createDirectories(heavy);
  files::writeTextAtomic(heavy / "project.json", "{ damaged");
  sandbox.ok({"project.open", "--dir", files::toUtf8(song)});
  const auto announced = [&] { return readInstanceProject(sandbox.instance(), sandbox.instancesDir()).directory; };
  CHECK(announced() == song);

  // Nobody opens Heavy a second time meanwhile, and Song is not said to be gone when it fails.
  SlowFile slow(heavy / "project.json");
  const auto opening = sandbox.launch({"project.open", "--dir", files::toUtf8(heavy)});
  CHECK(waitUntil([&] { return announced() == heavy; }, 10));
  CHECK(opening->isRunning());
  slow.release();
  CHECK(Sandbox::finish(*opening).exitCode == 1);
  CHECK(waitUntil([&] { return announced() == song; }, 5));
}

TEST_CASE("MaxDaw started without a project shows the window there is", "[e2e][open]") {
  OpenSandbox sandbox;
  // Nothing runs: a new, empty MaxDaw.
  Desktop desktop;
  desktop.start(kBin / "maxdaw-host.exe");
  REQUIRE(waitUntil([&] { return readInstanceFile("default", sandbox.instancesDir()).has_value(); }));
  json status = sandbox.status("default");
  CHECK(status["window"] == true);
  CHECK(status["project"]["dir"] == nullptr);
  REQUIRE(sandbox.runOn("default", {"host", "stop"}).exitCode == 0);

  // An agent's host runs without a window: the human gets to see its project.
  REQUIRE(sandbox.runOn("default", {"track.add", "--name", "Work"}).exitCode == 0);
  const json before = sandbox.status("default");
  CHECK(before["window"] == false);
  CHECK(desktop.exitCode(desktop.start(kBin / "maxdaw-host.exe")) == 0);
  status = sandbox.status("default");
  CHECK(status["pid"] == before["pid"]);
  CHECK(status["window"] == true);
  CHECK(status["project"] == before["project"]);
  CHECK(sandbox.run({"host", "list"}).parsed().size() == 1);
}

TEST_CASE("a double-click leaves a host alone that writes the data directory in another way", "[e2e][open]") {
  OpenSandbox sandbox;
  const fs::path song = sandbox.makeProject("Canção");
  REQUIRE(sandbox.runOn("default", {"track.add", "--name", "Work"}).exitCode == 0);
  const json before = sandbox.status("default");

  Desktop desktop;
  setEnvironment("MAXDAW_DATA_DIR", files::toUtf8(sandbox.root() / "DATA"));
  desktop.start(kBin / "maxdaw-host.exe", song / "project.json");
  const std::string instance = sandbox.instanceWith(song);
  setEnvironment("MAXDAW_DATA_DIR", files::toUtf8(sandbox.root() / "data"));
  CHECK(instance == instanceNameForProject(song));
  const json after = sandbox.status("default");
  CHECK(after["pid"] == before["pid"]);
  CHECK(after["project"] == before["project"]);
}

TEST_CASE("the launcher trusts the user's MaxDaw, not the project folder", "[e2e][open]") {
  OpenSandbox sandbox;
  const fs::path project = sandbox.makeProject("Clone");
  const fs::path launcher = project / kLauncherFileName;
  const fs::path info = project / kLocalDir / kOpenInfoFileName;
  const fs::path apps = sandbox.root() / "data" / kAppListFileName;
  const std::string realApps = files::readText(apps);
  REQUIRE(realApps == files::toUtf8(kBin / "maxdaw-host.exe") + "\n");

  // A program with the right name that must never run. If it did, the message box expected
  // below would not come.
  const fs::path evil = sandbox.root() / "evil" / "maxdaw-host.exe";
  files::createDirectories(evil.parent_path());
  wchar_t system[MAX_PATH] = {};
  GetSystemDirectoryW(system, MAX_PATH);
  fs::copy_file(fs::path(system) / "whoami.exe", evil);
  fs::copy_file(evil, project / "maxdaw-host.exe");
  // Nor may a DLL next to the launcher be loaded: these would stop it from starting at all.
  for (const char* dll : {"crypt32.dll", "dpapi.dll", "msasn1.dll", "cryptbase.dll", "uxtheme.dll", "version.dll", "dwmapi.dll"})
    files::writeTextAtomic(project / dll, "not a library");

  fs::remove(apps);
  Desktop desktop;
  const auto refuses = [&](const std::string& why, const std::string& content) {
    INFO(why);
    files::writeTextAtomic(info, content);
    const auto run = desktop.start(launcher);
    CHECK_THAT(desktop.dismissMessageBox(), ContainsSubstring("MaxDaw was not found on this computer"));
    CHECK(desktop.exitCode(run) == 1);
  };
  refuses("no seal", "app=" + files::toUtf8(evil) + "\n");
  const std::string sealed = openinfo::sealed("app=" + files::toUtf8(kBin / "maxdaw-host.exe") + "\n");
  refuses("a seal for something else", "app=" + files::toUtf8(evil) + "\n" + sealed.substr(sealed.find("seal=")));
  refuses("inside the project", openinfo::sealed("app=" + files::toUtf8(project / "maxdaw-host.exe") + "\n"));
  // Taken out of its project folder, the launcher says what it is for.
  files::createDirectories(sandbox.root() / "alone");
  fs::copy_file(launcher, sandbox.root() / "alone" / kLauncherFileName);
  const auto alone = desktop.start(sandbox.root() / "alone" / kLauncherFileName);
  CHECK_THAT(desktop.dismissMessageBox(), ContainsSubstring("There is no MaxDaw project in this folder"));
  CHECK(desktop.exitCode(alone) == 1);
  CHECK(desktop.running() == 0);

  // A MaxDaw this user has run opens it, also when another one saved the project last: that
  // is the old one after an update.
  files::writeTextAtomic(apps, "C:/gone/maxdaw-host.exe\r\n" + realApps);
  files::writeTextAtomic(info, openinfo::sealed("app=" + files::toUtf8(evil) + "\n"));
  CHECK(desktop.exitCode(desktop.start(launcher)) == 0);
  CHECK(sandbox.instanceWith(project) == "default");
  CHECK(sandbox.status("default")["window"] == true);
}

TEST_CASE("the launcher finds the data directory the project was saved with", "[e2e][open]") {
  OpenSandbox sandbox;
  const fs::path project = sandbox.makeProject("Dados");
  // Explorer knows nothing of an agent's MAXDAW_DATA_DIR. If the launcher got this wrong, the
  // host would use the real user's data: so a second launcher stands in for the host. It
  // starts the real one only when apps.txt in *its* data directory lists it (it passes over
  // itself: a program in the project folder).
  const fs::path stage = sandbox.root() / "stage";
  files::createDirectories(stage);
  fs::copy_file(project / kLauncherFileName, stage / "maxdaw-host.exe");
  fs::copy_file(project / "project.json", stage / "project.json");
  const fs::path apps = sandbox.root() / "data" / kAppListFileName;
  files::writeTextAtomic(apps, files::toUtf8(stage / "maxdaw-host.exe") + "\n" + files::readText(apps));
  files::writeTextAtomic(project / kLocalDir / kOpenInfoFileName,
                         openinfo::sealed("data=" + files::toUtf8(sandbox.root() / "data") + "\n"));

  Desktop desktop;
  const std::string home = juce::SystemStats::getEnvironmentVariable("USERPROFILE", {}).toStdString();
  setEnvironment("MAXDAW_DATA_DIR", "");
  setEnvironment("USERPROFILE", files::toUtf8(sandbox.root() / "home"));
  const auto run = desktop.start(project / kLauncherFileName);
  setEnvironment("USERPROFILE", home);
  setEnvironment("MAXDAW_DATA_DIR", files::toUtf8(sandbox.root() / "data"));
  CHECK(desktop.exitCode(run) == 0);
  CHECK(sandbox.instanceWith(stage) == "default");
}

TEST_CASE("a project that cannot be opened says why", "[e2e][open]") {
  OpenSandbox sandbox;
  const fs::path broken = sandbox.root() / files::fromUtf8("Música quebrada");
  files::createDirectories(broken);

  // For an agent: errors as JSON, no window, no host, no message box.
  CliResult result = sandbox.run({"open", files::toUtf8(broken)}, true);
  CHECK(result.exitCode == 1);
  CHECK(result.parsed()["error"]["code"] == "E_NOT_FOUND");
  CHECK(sandbox.run({"open"}, true).exitCode == 2);
  CHECK(sandbox.run({"open", "a", "b"}, true).exitCode == 2);

  files::writeTextAtomic(broken / "project.json", "{ not json");
  result = sandbox.run({"open", files::toUtf8(broken), "--no-autostart"}, true);
  CHECK(result.exitCode == 3);
  result = sandbox.run({"open", files::toUtf8(broken)}, true);
  INFO(result.output);
  CHECK(result.exitCode == 1);
  CHECK(result.parsed()["error"]["code"] == "E_INVALID");
  CHECK(sandbox.instanceFiles().empty());

  // For a human: a message box, and the instance is free again while it is open.
  Desktop desktop;
  const auto run = desktop.start(kBin / "maxdaw-host.exe", broken);
  CHECK_THAT(desktop.dismissMessageBox(), ContainsSubstring("The project cannot be read") && ContainsSubstring("Música quebrada"));
  CHECK(desktop.exitCode(run) == 1);
  CHECK(sandbox.instanceFiles().empty());
}

TEST_CASE("a project open in a host that does not publish it is found too", "[e2e][open]") {
  OpenSandbox sandbox;
  const fs::path project = sandbox.makeProject("Antigo");
  // This test plays a host of 0.3.0: it answers host.status, and nothing in the instances
  // directory says what it has open. The first time it answers like one that is ending: that
  // is no failure either.
  std::atomic<int> windows{0};
  RpcServer old("secret", [&](const std::string& method, const json&) -> json {
    if (method == "host.status") return {{"project", {{"name", "Antigo"}, {"dirty", true}, {"dir", files::toUtf8(project)}}}};
    if (method == "host.showWindow" && ++windows == 1) throw CommandError(errc::connection, "The host is shutting down");
    return {{"window", true}};
  });
  old.start();
  InstanceInfo info;
  info.name = "agente";
  info.pid = currentProcessId();
  info.startedAt = processStartTime(info.pid);
  info.port = old.port();
  info.token = "secret";
  info.version = "0.3.0";
  writeInstanceFile(info, sandbox.instancesDir());

  // The client reads the host's report again and again while it waits. Here somebody does so
  // without a pause until it is written.
  std::atomic<bool> done{false};
  std::thread reader([&] {
    HANDLE report = INVALID_HANDLE_VALUE;
    waitUntil([&] {
      std::error_code ec;
      for (const auto& entry : fs::directory_iterator(sandbox.instancesDir(), ec))
        if (entry.path().extension() == ".report")
          report = CreateFileW(entry.path().c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
      return done || report != INVALID_HANDLE_VALUE;
    });
    if (report == INVALID_HANDLE_VALUE) return;
    waitUntil([&] { return done || GetFileSize(report, nullptr) > 0; });
    CloseHandle(report);
  });
  const CliResult result = sandbox.run({"open", files::toUtf8(project), "--timeout", "20"}, true);
  done = true;
  reader.join();
  INFO(result.output);
  CHECK(result.exitCode == 0);
  CHECK(result.parsed()["instance"] == "agente");
  CHECK(result.parsed()["started"] == false);
  CHECK(windows == 2);
  removeInstanceFile("agente", sandbox.instancesDir());
  CHECK(sandbox.instanceFiles().empty());
}

TEST_CASE("a MaxDaw without its launcher says so", "[e2e][open]") {
  OpenSandbox sandbox;
  const fs::path project = sandbox.makeProject("Sem atalho");
  fs::remove(project / kLauncherFileName);
  // maxdaw-host.exe alone in a folder, as after a partial copy.
  const fs::path partial = sandbox.root() / "partial" / "maxdaw-host.exe";
  files::createDirectories(partial.parent_path());
  fs::copy_file(kBin / "maxdaw-host.exe", partial);
  setEnvironment("MAXDAW_INSTANCE", sandbox.instance());
  Desktop desktop;
  desktop.start(partial, "--headless");
  setEnvironment("MAXDAW_INSTANCE", "");
  REQUIRE(waitUntil([&] { return readInstanceFile(sandbox.instance(), sandbox.instancesDir()).has_value(); }));
  const json prepared = sandbox.ok({"project.prepare", "--dir", files::toUtf8(project)});
  INFO(prepared.dump());
  REQUIRE(prepared.contains("problems"));
  CHECK_THAT(prepared["problems"].dump(), ContainsSubstring("maxdaw-open.exe"));
}

#endif
