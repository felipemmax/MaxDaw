// End-to-end: the real maxdaw.exe driving a real headless maxdaw-host.exe.
//
// Every test case gets its own instance name and its own MAXDAW_DATA_DIR, so the
// tests never touch the user's hosts or data and can run in parallel. The host is
// always stopped (and killed if it will not stop) when a test case ends, pass or fail.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <thread>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <juce_core/juce_core.h>

#include "core/Json.h"
#include "core/commands/CommandError.h"
#include "core/rpc/InstanceDiscovery.h"
#include "core/util/Files.h"

#if defined(_WIN32)
#include <windows.h>
#else
#include <signal.h>
#endif

using namespace maxdaw;
using Catch::Matchers::ContainsSubstring;

namespace {

#if defined(_WIN32)
constexpr const char* kExeSuffix = ".exe";
#else
constexpr const char* kExeSuffix = "";
#endif

struct CliResult {
  int exitCode = -1;
  std::string output;  // stdout, or stdout+stderr when requested
  json parsed() const { return json::parse(output); }
};

void setEnvironment(const std::string& name, const std::string& value) {
#if defined(_WIN32)
  _putenv_s(name.c_str(), value.c_str());
#else
  setenv(name.c_str(), value.c_str(), 1);
#endif
}

void killProcess(long long pid) {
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
// What the title bar's close button does: WM_CLOSE to the process's visible top-level
// windows. Returns how many got it.
int closeWindowsOf(long long pid) {
  struct Search {
    DWORD pid;
    int closed = 0;
  } search{static_cast<DWORD>(pid)};
  EnumWindows(
      [](HWND window, LPARAM param) -> BOOL {
        auto& found = *reinterpret_cast<Search*>(param);
        DWORD owner = 0;
        GetWindowThreadProcessId(window, &owner);
        if (owner == found.pid && IsWindowVisible(window) && GetWindow(window, GW_OWNER) == nullptr) {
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
std::string quoteArgument(const std::string& arg) {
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
    // Inherited by maxdaw.exe and, through it, by the host it starts.
    setEnvironment("MAXDAW_DATA_DIR", files::toUtf8(root_ / "data"));
    setEnvironment("MAXDAW_INSTANCE", "");
  }

  ~Sandbox() {
    // Polite first; then make sure, whatever state the test left behind.
    const auto before = readInstanceFile(instance_, instancesDir());
    if (before) {
      run({"host", "stop", "--discard"});
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
      while (isProcessAlive(before->pid) && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
      if (isProcessAlive(before->pid)) killProcess(before->pid);
    }
    std::error_code ec;
    std::filesystem::remove_all(root_, ec);
  }

  // "maxdaw.exe" --instance <ours> <args...>, quoted by us: juce::ChildProcess does
  // not escape quotes inside arguments, which would mangle --json values.
  std::string commandLine(const std::vector<std::string>& args) const {
    std::string line = quoteArgument(std::string(MAXDAW_BIN_DIR) + "/maxdaw" + kExeSuffix);
    line += " --instance " + quoteArgument(instance_);
    for (const auto& arg : args) line += " " + quoteArgument(arg);
    return line;
  }

  // Runs maxdaw.exe --instance <ours> <args...> and waits for it.
  CliResult run(const std::vector<std::string>& args, bool captureStderr = false) const {
    return runLine(commandLine(args), captureStderr);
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

  const std::string& instance() const { return instance_; }
  const std::filesystem::path& root() const { return root_; }
  std::filesystem::path instancesDir() const { return root_ / "data" / "instances"; }

 private:
  static CliResult runLine(const std::string& line, bool captureStderr) {
    const juce::String command = juce::String::fromUTF8(line.c_str());

    juce::ChildProcess process;
    const int streams = captureStderr ? (juce::ChildProcess::wantStdOut | juce::ChildProcess::wantStdErr)
                                      : juce::ChildProcess::wantStdOut;
    CliResult result;
    if (!process.start(command, streams)) return result;
    // Returns at end-of-file on the pipe: this also proves the detached host does
    // not hold the CLI's stdout open (the call would hang until the host exits).
    result.output = process.readAllProcessOutput().toStdString();
    process.waitForProcessToFinish(30000);
    result.exitCode = static_cast<int>(process.getExitCode());
    return result;
  }

  std::string instance_;
  std::filesystem::path root_;
};

}  // namespace

TEST_CASE("CLI drives a headless host end to end", "[e2e]") {
  Sandbox sandbox;

  // --- host start ----------------------------------------------------------
  CliResult result = sandbox.run({"host", "status"});
  REQUIRE(result.exitCode == 0);
  CHECK(result.parsed() == json{{"instance", sandbox.instance()}, {"running", false}});

  result = sandbox.run({"host", "start"});
  INFO(result.output);
  REQUIRE(result.exitCode == 0);
  const json started = result.parsed();
  CHECK(started["started"] == true);
  CHECK(started["headless"] == true);
  const long long hostPid = started["pid"].get<long long>();
  REQUIRE(isProcessAlive(hostPid));
  REQUIRE(std::filesystem::is_regular_file(sandbox.instancesDir() / (sandbox.instance() + ".json")));

  result = sandbox.run({"host", "start"});
  CHECK(result.exitCode == 0);
  CHECK(result.parsed()["started"] == false);
  CHECK(result.parsed()["pid"] == hostPid);

  // --- commands --------------------------------------------------------------
  result = sandbox.run({"project.new", "--name", "Demo"});
  CHECK(result.exitCode == 0);
  CHECK(result.output == "{\"name\":\"Demo\"}\n");

  result = sandbox.run({"track.add", "--name", "Piano"});
  CHECK(result.exitCode == 0);
  CHECK(result.parsed() == json{{"id", "t1"}, {"index", 0}, {"name", "Piano"}});

  result = sandbox.run({"track.add", "--name", "Baixo elétrico", "--volumeDb", "-6", "--mute"});
  CHECK(result.exitCode == 0);
  CHECK(result.parsed()["name"] == "Baixo elétrico");

  result = sandbox.run({"track.set", "--id", "t2", "--no-mute", "--pan=0.25"});
  CHECK(result.parsed() == json{{"id", "t2"}, {"mute", false}, {"pan", 0.25}});

  result = sandbox.run({"track.set", "--json", R"({"id":"t1","volumeDb":-3})", "--pretty"});
  CHECK(result.output == "{\n  \"id\": \"t1\",\n  \"volumeDb\": -3.0\n}\n");

  result = sandbox.run({"project.overview"});
  CHECK(result.exitCode == 0);
  CHECK_THAT(result.parsed()["text"].get<std::string>(), ContainsSubstring("t1 \"Piano\" [no instrument] vol -3 pan 0 -> master"));

  result = sandbox.run({"project.overview", "--text"});
  CHECK(result.exitCode == 0);
  CHECK_THAT(result.output, ContainsSubstring("\"Demo\" | 120 bpm | 4/4"));
  CHECK_THAT(result.output, ContainsSubstring("\nt1 \"Piano\" [no instrument] vol -3 pan 0 -> master\n"));
  CHECK_THAT(result.output, ContainsSubstring("\nt2 \"Baixo elétrico\" [no instrument] vol -6 pan 0.25 -> master\n"));

  // --- help ----------------------------------------------------------------------
  result = sandbox.run({"help", "track"});
  CHECK(result.exitCode == 0);
  CHECK(result.parsed()["commands"].contains("track.add"));
  result = sandbox.run({"help", "track.add"});
  CHECK(result.parsed()["params"]["properties"].contains("volumeDb"));
  CHECK(sandbox.run({"track.add", "--help"}).parsed()["name"] == "track.add");
  CHECK(sandbox.run({"track", "add", "-h"}).parsed()["name"] == "track.add");
  // "--help" as the value of a param is just a value.
  result = sandbox.run({"track.set", "--id", "t1", "--name", "--help"});
  CHECK(result.parsed() == json{{"id", "t1"}, {"name", "--help"}});
  REQUIRE(sandbox.run({"track.set", "--id", "t1", "--name", "Piano"}).exitCode == 0);
  result = sandbox.run({"help"});
  CHECK(result.parsed()["groups"]["host"] == json::array({"hideWindow", "quit", "showWindow", "status"}));
  // --text: the compact form, printed plainly.
  result = sandbox.run({"help", "track.set", "--text"});
  CHECK(result.exitCode == 0);
  CHECK_THAT(result.output, Catch::Matchers::StartsWith("track.set: "));
  CHECK_THAT(result.output, ContainsSubstring("  --id* (or --track) string"));

  // "group verb" is "group.verb"; a command's object kind names its id.
  result = sandbox.run({"track", "get", "--track", "t2"});
  INFO(result.output);
  CHECK(result.exitCode == 0);
  CHECK(result.parsed()["name"] == "Baixo elétrico");
  result = sandbox.run({"track", "fetch"}, true);
  CHECK(result.exitCode == 1);
  CHECK_THAT(result.parsed()["error"]["message"].get<std::string>(), ContainsSubstring("track.fetch"));

  // --- errors: JSON on stderr, meaningful exit codes --------------------------------
  result = sandbox.run({"track.set", "--id", "t9", "--mute"}, /*captureStderr=*/true);
  CHECK(result.exitCode == 1);
  json error = result.parsed()["error"];
  CHECK(error["code"] == "E_NOT_FOUND");
  // Just the list: every short id is one edit away from every other, so a
  // "did you mean" would only repeat part of it.
  CHECK(error["hint"] == "Valid track ids: t1, t2.");

  result = sandbox.run({"track.set", "--id", "t1", "--volme", "3"}, true);
  CHECK(result.exitCode == 1);
  CHECK_THAT(result.parsed()["error"]["hint"].get<std::string>(), ContainsSubstring("Did you mean 'volumeDb'?"));

  result = sandbox.run({"trak.add"}, true);
  CHECK(result.exitCode == 1);
  CHECK_THAT(result.parsed()["error"]["hint"].get<std::string>(), ContainsSubstring("Did you mean 'track.add'?"));

  result = sandbox.run({"track.set", "--id", "t1", "--volumeDb", "loud"}, true);
  CHECK(result.exitCode == 2);
  CHECK(result.parsed()["error"]["code"] == "E_USAGE");
  CHECK(sandbox.run({"track.add", "Piano"}, true).exitCode == 2);
  CHECK(sandbox.run({}, true).exitCode == 2);

  // --timeout: the client stops waiting (E_TIMEOUT, exit 1); the host goes on.
  const auto cursor = sandbox.run({"comment.wait"}).parsed()["cursor"].get<long long>();
  result = sandbox.run({"comment.wait", "--since", std::to_string(cursor), "--timeoutSec", "5", "--timeout", "0.3"}, true);
  CHECK(result.exitCode == 1);
  CHECK(result.parsed()["error"]["code"] == "E_TIMEOUT");
  CHECK(sandbox.run({"track.list"}).parsed()["tracks"].size() == 2);
  CHECK(sandbox.run({"host", "restart"}, true).exitCode == 2);

  // Errors leave stdout empty.
  result = sandbox.run({"track.remove", "--id", "t9"});
  CHECK(result.exitCode == 1);
  CHECK(result.output.empty());

  // --- batch ---------------------------------------------------------------------
  const auto batchFile = sandbox.root() / "cmds.jsonl";
  {
    std::ofstream out(batchFile, std::ios::binary);
    out << "# comments and blank lines are skipped\n\n"
        << "track.add --name \"Lead Synth\" --pan -0.3\n"
        << R"({"cmd":"track.add","params":{"name":"Pad"}})" << "\n"
        << "track.set --id t1 --solo\n";
  }
  result = sandbox.run({"batch", "--file", files::toUtf8(batchFile)});
  INFO(result.output);
  CHECK(result.exitCode == 0);
  json results = result.parsed();
  REQUIRE(results.size() == 3);
  CHECK(results[0]["name"] == "Lead Synth");
  CHECK(results[1]["id"] == "t4");
  CHECK(results[2] == json{{"id", "t1"}, {"solo", true}});

  // One undo step for the whole batch.
  result = sandbox.run({"project.undo"});
  CHECK(result.parsed()["undone"] == json::array({"batch: track.add +2"}));
  CHECK(sandbox.run({"track.list"}).parsed()["tracks"].size() == 2);

  // Atomic: the failing last line cancels the first.
  {
    std::ofstream out(batchFile, std::ios::binary);
    out << "track.add --name Ghost\ntrack.remove --id t77\n";
  }
  result = sandbox.run({"batch", "--file", files::toUtf8(batchFile)}, true);
  CHECK(result.exitCode == 1);
  CHECK_THAT(result.parsed()["error"]["message"].get<std::string>(), ContainsSubstring("batch command #2 failed"));
  CHECK(sandbox.run({"track.list"}).parsed()["tracks"].size() == 2);

  result = sandbox.run({"batch", "--file", files::toUtf8(batchFile), "--no-atomic"});
  CHECK(result.exitCode == 1);  // something failed...
  results = result.parsed();    // ...but stdout still carries every result
  CHECK(results[0]["name"] == "Ghost");
  CHECK(results[1]["error"]["code"] == "E_NOT_FOUND");
  CHECK(sandbox.run({"track.list"}).parsed()["tracks"].size() == 3);

  // --- save, then stop --------------------------------------------------------------
  const std::string projectDir = files::toUtf8(sandbox.root() / "Demo Song");
  result = sandbox.run({"project.save", "--dir", projectDir});
  CHECK(result.exitCode == 0);
  CHECK(std::filesystem::is_regular_file(sandbox.root() / "Demo Song" / "project.json"));

  result = sandbox.run({"host", "status"});
  json status = result.parsed();
  CHECK(status["running"] == true);
  CHECK(status["pid"] == hostPid);
  CHECK(status["headless"] == true);
  CHECK(status["project"]["name"] == "Demo");
  CHECK(status["project"]["dirty"] == false);

  result = sandbox.run({"host", "stop"});
  INFO(result.output);
  CHECK(result.exitCode == 0);
  CHECK(result.parsed()["stopped"] == true);
  CHECK_FALSE(isProcessAlive(hostPid));
  // A clean exit removes the discovery file.
  CHECK_FALSE(std::filesystem::exists(sandbox.instancesDir() / (sandbox.instance() + ".json")));

  CHECK(sandbox.run({"host", "stop"}).parsed()["stopped"] == false);
  result = sandbox.run({"--no-autostart", "project.info"}, true);
  CHECK(result.exitCode == 3);
  CHECK(result.parsed()["error"]["code"] == "E_CONNECTION");
  CHECK(sandbox.run({"project.info", "--noAutostart"}, true).exitCode == 3);  // either spelling, anywhere
}

TEST_CASE("CLI starts a host on demand and can open a project at startup", "[e2e]") {
  Sandbox sandbox;

  // No `host start`: the first command brings up a headless host by itself.
  CliResult result = sandbox.run({"project.new", "--name", "Auto", "--dir", files::toUtf8(sandbox.root() / "auto")});
  INFO(result.output);
  REQUIRE(result.exitCode == 0);
  CHECK(result.parsed()["name"] == "Auto");
  CHECK(sandbox.run({"track.add", "--name", "Keys"}).parsed()["id"] == "t1");
  CHECK(sandbox.run({"project.save"}).exitCode == 0);

  const json status = sandbox.run({"host", "status"}).parsed();
  REQUIRE(status["running"] == true);
  const long long firstPid = status["pid"].get<long long>();
  CHECK(sandbox.run({"host", "stop"}).parsed()["stopped"] == true);
  CHECK_FALSE(isProcessAlive(firstPid));

  // Start again with --project: the saved project is back.
  result = sandbox.run({"host", "start", "--project", files::toUtf8(sandbox.root() / "auto")});
  REQUIRE(result.exitCode == 0);
  CHECK(result.parsed()["pid"] != firstPid);
  const json tracks = sandbox.run({"track.list"}).parsed()["tracks"];
  REQUIRE(tracks.size() == 1);
  CHECK(tracks[0]["name"] == "Keys");
  CHECK(sandbox.run({"project.info"}).parsed()["name"] == "Auto");
  CHECK(sandbox.run({"host", "stop"}).exitCode == 0);

  // A host that cannot start reports why (the project directory does not exist).
  result = sandbox.run({"host", "start", "--project", files::toUtf8(sandbox.root() / "missing")}, true);
  CHECK(result.exitCode == 3);
  CHECK_THAT(result.parsed()["error"]["message"].get<std::string>(), ContainsSubstring("No project at"));
  CHECK(sandbox.run({"host", "status"}).parsed()["running"] == false);
}

TEST_CASE("CLI local options need no host", "[e2e]") {
  Sandbox sandbox;
  CliResult result = sandbox.run({"--version"});
  CHECK(result.exitCode == 0);
  CHECK(result.parsed().contains("version"));

  result = sandbox.run({"--help"});
  CHECK(result.exitCode == 0);
  CHECK_THAT(result.output, ContainsSubstring("maxdaw <command>"));
  CHECK_THAT(result.output, ContainsSubstring("Exit codes"));

  // The client's own commands explain themselves without a host.
  for (const std::vector<std::string>& args : std::vector<std::vector<std::string>>{
           {"host", "--help"}, {"host", "stop", "--help"}, {"host", "status", "-h"}, {"host", "start", "--gui", "--help"}}) {
    result = sandbox.run(args);
    CHECK(result.exitCode == 0);
    CHECK_THAT(result.output, ContainsSubstring("maxdaw host stop [--save|--discard]"));
  }
  result = sandbox.run({"mcp", "--help"});
  CHECK(result.exitCode == 0);
  CHECK_THAT(result.output, ContainsSubstring("Model Context Protocol"));
  result = sandbox.run({"batch", "-h"});
  CHECK(result.exitCode == 0);
  CHECK_THAT(result.output, ContainsSubstring("maxdaw batch [--file cmds.jsonl]"));

  // --timeout takes a plain, positive number of seconds.
  for (const char* bad : {"-1", "0", "5x", "nan", "1e999", "86401"}) {
    result = sandbox.run({"--timeout", bad, "track.list"}, true);
    INFO(bad);
    CHECK(result.exitCode == 2);
    CHECK(result.parsed()["error"]["code"] == "E_USAGE");
  }

  // Neither started a host.
  CHECK(sandbox.run({"host", "status"}).parsed()["running"] == false);
}

TEST_CASE("unsaved work is never dropped silently", "[e2e]") {
  Sandbox sandbox;
  REQUIRE(sandbox.run({"track.add", "--name", "Idea"}).exitCode == 0);

  // host.quit cannot hide inside a batch...
  const auto batchFile = sandbox.root() / "quit.jsonl";
  {
    std::ofstream out(batchFile, std::ios::binary);
    out << "track.add --name More\n" << R"({"cmd":"host.quit"})" << "\n";
  }
  CliResult result = sandbox.run({"batch", "--file", files::toUtf8(batchFile)}, true);
  CHECK(result.exitCode == 1);
  CHECK(result.parsed()["error"]["code"] == "E_STATE");
  CHECK_THAT(result.parsed()["error"]["message"].get<std::string>(), ContainsSubstring("host.quit cannot run inside a batch"));
  CHECK(sandbox.run({"track.list"}).parsed()["tracks"].size() == 1);

  // ...and stopping a host with a modified project needs a decision.
  result = sandbox.run({"host", "stop"}, true);
  CHECK(result.exitCode == 1);
  CHECK(result.parsed()["error"]["code"] == "E_STATE");
  CHECK_THAT(result.parsed()["error"]["hint"].get<std::string>(), ContainsSubstring("--discard"));
  json status = sandbox.run({"host", "status"}).parsed();
  REQUIRE(status["running"] == true);
  CHECK(status["project"]["dirty"] == true);

  // Undoing back to the last saved (here: initial) state makes it clean again.
  CHECK(sandbox.run({"project.undo"}).exitCode == 0);
  CHECK(sandbox.run({"host", "status"}).parsed()["project"]["dirty"] == false);
  CHECK(sandbox.run({"project.redo"}).exitCode == 0);

  result = sandbox.run({"host", "stop", "--discard"});
  CHECK(result.exitCode == 0);
  CHECK(result.parsed()["stopped"] == true);
  CHECK(result.parsed()["discardedUnsavedChanges"] == true);

  // --save writes the project first.
  const auto dir = sandbox.root() / "kept";
  REQUIRE(sandbox.run({"project.new", "--name", "Kept", "--dir", files::toUtf8(dir)}).exitCode == 0);
  REQUIRE(sandbox.run({"track.add", "--name", "Keys"}).exitCode == 0);
  result = sandbox.run({"host", "stop", "--save"});
  CHECK(result.exitCode == 0);
  CHECK_FALSE(result.parsed().contains("discardedUnsavedChanges"));
  CHECK_THAT(files::readText(dir / "project.json"), ContainsSubstring("\"Keys\""));
}

TEST_CASE("ids are not reused after undo, also across processes", "[e2e]") {
  Sandbox sandbox;
  CHECK(sandbox.run({"track.add", "--name", "B1"}).parsed()["id"] == "t1");
  CHECK(sandbox.run({"project.undo"}).exitCode == 0);
  // A different track must not get the id an agent may still be holding.
  const json added = sandbox.run({"track.add", "--name", "G 1"}).parsed();
  CHECK(added["id"] == "t2");
  CliResult stale = sandbox.run({"track.set", "--id", "t1", "--mute"}, true);
  CHECK(stale.exitCode == 1);
  CHECK(stale.parsed()["error"]["code"] == "E_NOT_FOUND");
}

TEST_CASE("relative paths mean the caller's directory, not the host's", "[e2e]") {
  Sandbox sandbox;
  const auto home = std::filesystem::current_path();
  const auto work = sandbox.root() / "work dir";
  std::filesystem::create_directories(work / "sub");

  // The host is started from inside `work` and outlives that CLI run.
  std::filesystem::current_path(work);
  CliResult result = sandbox.run({"project.new", "--name", "Rel", "--dir", "Song"});
  std::filesystem::current_path(work / "sub");
  const CliResult saved = sandbox.run({"project.save", "--dir", "../Copy"});
  const CliResult viaJson = sandbox.run({"project.save", "--json", R"({"dir":"Deep/Er"})"});
  const CliResult opened = sandbox.run({"project.open", "--dir", "../Song"});
  std::filesystem::current_path(home);

  INFO(result.output);
  REQUIRE(result.exitCode == 0);
  CHECK(std::filesystem::is_regular_file(work / "Song" / "project.json"));
  CHECK(saved.exitCode == 0);
  CHECK(std::filesystem::is_regular_file(work / "Copy" / "project.json"));
  CHECK(viaJson.exitCode == 0);
  CHECK(std::filesystem::is_regular_file(work / "sub" / "Deep" / "Er" / "project.json"));
  CHECK(opened.exitCode == 0);
  CHECK(opened.parsed()["name"] == "Rel");
  CHECK(opened.parsed()["dir"] == files::toUtf8(work / "Song"));

  // The host did not make the caller's directory its own (which on Windows would
  // also keep it locked for as long as the host lives).
  REQUIRE(sandbox.run({"host", "status"}).parsed()["running"] == true);
  std::error_code ec;
  std::filesystem::remove_all(work, ec);
  CHECK_FALSE(ec);
  CHECK_FALSE(std::filesystem::exists(work));
}

TEST_CASE("a stale discovery file does not block the instance", "[e2e]") {
  Sandbox sandbox;
  const auto file = sandbox.instancesDir() / (sandbox.instance() + ".json");
  // What a crashed host leaves behind once its pid has been given to another
  // program: a live pid (ours) with nothing of MaxDaw behind the port.
  const auto writeStale = [&](long long startedAt) {
    InstanceInfo stale;
    stale.name = sandbox.instance();
    stale.pid = currentProcessId();
    stale.port = 9;  // discard port: nothing listens
    stale.token = "left-over";
    stale.startedAt = startedAt;
    writeInstanceFile(stale, sandbox.instancesDir());
  };

  SECTION("recognised by the process start time without even connecting") {
    writeStale(processStartTime(currentProcessId()) - 1000);
    CHECK(sandbox.run({"host", "status"}).parsed() == json{{"instance", sandbox.instance()}, {"running", false}});
  }
  SECTION("an old-style file is found out by connecting, and cleaned up") {
    writeStale(0);
    CHECK(sandbox.run({"host", "status"}).parsed() == json{{"instance", sandbox.instance()}, {"running", false}});
    CHECK_FALSE(std::filesystem::exists(file));
    writeStale(0);
    CHECK(sandbox.run({"host", "stop"}).parsed()["stopped"] == false);
    writeStale(0);
    CliResult refused = sandbox.run({"--no-autostart", "track.list"}, true);
    CHECK(refused.exitCode == 3);
  }
  writeStale(0);

  // Any command recovers by starting a real host.
  CliResult result = sandbox.run({"track.add", "--name", "Alive"});
  INFO(result.output);
  REQUIRE(result.exitCode == 0);
  CHECK(result.parsed()["id"] == "t1");
  const json status = sandbox.run({"host", "status"}).parsed();
  CHECK(status["running"] == true);
  CHECK(status["pid"] != currentProcessId());
  CHECK(json::parse(files::readText(file))["startedAt"].get<long long>() == processStartTime(status["pid"].get<long long>()));

  // `host start` on a stale file starts one too, instead of claiming it runs.
  REQUIRE(sandbox.run({"host", "stop", "--discard"}).exitCode == 0);
  writeStale(0);
  result = sandbox.run({"host", "start"});
  REQUIRE(result.exitCode == 0);
  CHECK(result.parsed()["started"] == true);
}

TEST_CASE("a host that does not answer keeps its discovery file and gets no twin", "[e2e]") {
  Sandbox sandbox;
  // A live process that takes connections and never answers: a stuck host. The OS
  // completes the TCP handshake from the listen backlog without an accept.
  juce::StreamingSocket stuck;
  REQUIRE(stuck.createListener(0, "127.0.0.1"));
  InstanceInfo info;
  info.name = sandbox.instance();
  info.pid = currentProcessId();
  info.startedAt = processStartTime(info.pid);
  info.port = stuck.getBoundPort();
  info.token = "stuck";
  writeInstanceFile(info, sandbox.instancesDir());

  const auto before = std::chrono::steady_clock::now();
  const CliResult result = sandbox.run({"track.list"}, true);
  const auto elapsed = std::chrono::steady_clock::now() - before;
  INFO(result.output);
  CHECK(result.exitCode == 3);
  CHECK(result.parsed()["error"]["code"] == "E_CONNECTION");
  CHECK_THAT(result.parsed()["error"]["message"].get<std::string>(), ContainsSubstring("running but not responding"));
  CHECK(elapsed < std::chrono::seconds(15));
  // Its file is still there, and nothing else took the instance.
  const auto still = readInstanceFile(sandbox.instance(), sandbox.instancesDir());
  REQUIRE(still);
  CHECK(still->port == info.port);
  stuck.close();
  removeInstanceFile(sandbox.instance(), sandbox.instancesDir());
}

TEST_CASE("a host that cannot be found is reported quickly and accurately", "[e2e]") {
  Sandbox sandbox;
  const json started = sandbox.run({"host", "start"}).parsed();
  const long long pid = started["pid"].get<long long>();
  // The host is alive and holds the instance, but clients cannot see its discovery
  // file: what happens when host and client look at different data directories.
  std::filesystem::remove(sandbox.instancesDir() / (sandbox.instance() + ".json"));

  const auto before = std::chrono::steady_clock::now();
  const CliResult result = sandbox.run({"track.list"}, true);
  const auto elapsed = std::chrono::steady_clock::now() - before;
  killProcess(pid);  // the sandbox can no longer find it either

  INFO(result.output);
  CHECK(result.exitCode == 3);
  const json error = result.parsed()["error"];
  CHECK(error["code"] == "E_CONNECTION");
  CHECK_THAT(error["message"].get<std::string>(), ContainsSubstring("is already running, but it has no discovery file in"));
  CHECK_THAT(error["message"].get<std::string>(), ContainsSubstring(files::toUtf8(sandbox.instancesDir())));
  CHECK_THAT(error["hint"].get<std::string>(), ContainsSubstring("MAXDAW_DATA_DIR"));
  CHECK(elapsed < std::chrono::seconds(15));  // not the 30 s start timeout
  // The hosts that could not get the instance left no error file behind.
  CHECK_FALSE(std::filesystem::exists(sandbox.instancesDir() / (sandbox.instance() + ".error.txt")));
}

TEST_CASE("a client waits for a host that is still starting in another process", "[e2e]") {
  Sandbox sandbox;
  // What a host does while it loads a big project: it holds the instance lock and has
  // published only its starting marker. This test process plays that host.
  juce::InterProcessLock lock(juce::String::fromUTF8(instanceLockName(sandbox.instance(), instancesDirectory()).c_str()));
  REQUIRE(lock.enter(0));
  writeStartingMarker(sandbox.instance(), instancesDirectory());
  REQUIRE(startingHost(sandbox.instance(), instancesDirectory()) == currentProcessId());

  auto client = sandbox.launch({"track.add", "--name", "Paciente"});
  // Longer than the 5 s a client gives a lock holder that does not say it is starting.
  std::this_thread::sleep_for(std::chrono::seconds(7));
  CHECK(client->isRunning());

  // That start fails: marker gone, lock released. The client's next attempt gets the instance.
  removeStartingMarker(sandbox.instance(), instancesDirectory());
  lock.exit();
  CHECK_FALSE(startingHost(sandbox.instance(), instancesDirectory()));
  const std::string output = client->readAllProcessOutput().toStdString();
  client->waitForProcessToFinish(30000);
  INFO(output);
  CHECK(client->getExitCode() == 0);
  CHECK(json::parse(output)["name"] == "Paciente");
}

TEST_CASE("a relative MAXDAW_DATA_DIR means the same directory for the client and the host it starts", "[e2e]") {
  Sandbox sandbox;
  const auto home = std::filesystem::current_path();
  std::filesystem::current_path(sandbox.root());
  setEnvironment("MAXDAW_DATA_DIR", "relative-data");
  const CliResult result = sandbox.run({"track.add", "--name", "Aqui"});
  const bool published = std::filesystem::is_regular_file(sandbox.root() / "relative-data" / "instances" /
                                                          (sandbox.instance() + ".json"));
  const CliResult stopped = sandbox.run({"host", "stop", "--discard"});
  setEnvironment("MAXDAW_DATA_DIR", files::toUtf8(sandbox.root() / "data"));
  std::filesystem::current_path(home);
  INFO(result.output);
  CHECK(result.exitCode == 0);
  CHECK(published);
  CHECK(stopped.parsed()["stopped"] == true);
}

TEST_CASE("clients racing to start the same instance share one host and leave no litter", "[e2e]") {
  Sandbox sandbox;
  std::vector<std::unique_ptr<juce::ChildProcess>> clients;
  for (const char* name : {"A", "B", "C", "D"}) clients.push_back(sandbox.launch({"track.add", "--name", name}));
  for (auto& client : clients) {
    const std::string output = client->readAllProcessOutput().toStdString();
    client->waitForProcessToFinish(60000);
    INFO(output);
    CHECK(client->getExitCode() == 0);
  }
  CHECK(sandbox.run({"track.list"}).parsed()["tracks"].size() == 4);

  REQUIRE(sandbox.run({"host", "stop", "--discard"}).exitCode == 0);
  // No discovery file and no <instance>.error.txt from the hosts that lost the race.
  std::vector<std::string> left;
  for (const auto& entry : std::filesystem::directory_iterator(sandbox.instancesDir())) left.push_back(entry.path().filename().string());
  INFO(json(left).dump());
  CHECK(left.empty());
}

TEST_CASE("a human can open the window on the host an agent started", "[e2e]") {
  Sandbox sandbox;
  REQUIRE(sandbox.run({"track.add", "--name", "By the agent"}).exitCode == 0);  // auto-started, headless
  json status = sandbox.run({"host", "status"}).parsed();
  CHECK(status["headless"] == true);
  CHECK(status["window"] == false);
  const long long pid = status["pid"].get<long long>();

  CliResult result = sandbox.run({"host", "start", "--gui"});
  INFO(result.output);
  REQUIRE(result.exitCode == 0);
  CHECK(result.parsed()["started"] == false);  // same host, same project...
  CHECK(result.parsed()["pid"] == pid);
  CHECK(result.parsed()["window"] == true);    // ...now with its window open
  CHECK(sandbox.run({"host", "status"}).parsed()["window"] == true);
  CHECK(sandbox.run({"track.list"}).parsed()["tracks"].size() == 1);

  CHECK(sandbox.run({"host.hideWindow"}).parsed() == json{{"window", false}});
  status = sandbox.run({"host", "status"}).parsed();
  CHECK(status["window"] == false);
  CHECK(status["pid"] == pid);  // hiding is not quitting
  CHECK(sandbox.run({"host.showWindow"}).parsed() == json{{"window", true}});
  CHECK(sandbox.run({"host.hideWindow"}).exitCode == 0);
}

#if defined(_WIN32)
TEST_CASE("closing the window on an agent's host stops playback", "[e2e]") {
  Sandbox sandbox;
  REQUIRE(sandbox.run({"track.add", "--name", "Keys"}).exitCode == 0);  // auto-started, headless
  REQUIRE(sandbox.run({"host", "start", "--gui"}).exitCode == 0);
  const long long pid = sandbox.run({"host", "status"}).parsed()["pid"].get<long long>();
  REQUIRE(sandbox.run({"transport.play"}).exitCode == 0);
  REQUIRE(sandbox.run({"transport.status"}).parsed()["playing"] == true);

  REQUIRE(closeWindowsOf(pid) > 0);
  json status;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  do {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    status = sandbox.run({"host", "status"}).parsed();
  } while (status["window"] == true && std::chrono::steady_clock::now() < deadline);

  CHECK(status["window"] == false);
  CHECK(status["pid"] == pid);  // the agent's host keeps running...
  CHECK(sandbox.run({"transport.status"}).parsed()["playing"] == false);  // ...but silent
}
#endif

TEST_CASE("MCP server speaks JSON-RPC over stdio and drives the host", "[e2e][mcp]") {
  Sandbox sandbox;
  const auto input = sandbox.root() / "mcp-input.jsonl";
  const auto call = [](int id, const char* tool, const json& arguments) {
    return json{{"jsonrpc", "2.0"}, {"id", id}, {"method", "tools/call"}, {"params", {{"name", tool}, {"arguments", arguments}}}}.dump() + "\n";
  };
  {
    std::ofstream out(input, std::ios::binary);
    out << R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-03-26","capabilities":{},"clientInfo":{"name":"test","version":"1"}}})" << "\n"
        << R"({"jsonrpc":"2.0","method":"notifications/initialized"})" << "\r\n"
        << R"({"jsonrpc":"2.0","id":2,"method":"tools/list"})" << "\n"
        << call(3, "maxdaw_run", {{"command", "project.new"}, {"params", {{"name", "Via MCP"}}}})
        << call(4, "maxdaw_run", {{"commands", json::array({{{"cmd", "track.add"}, {"params", {{"name", "Piano"}}}},
                                                             {{"cmd", "track.add"}, {"params", {{"name", "Bass"}, {"volumeDb", -6}}}}})}})
        << call(5, "maxdaw_overview", json::object())
        << call(6, "maxdaw_help", {{"topic", "track.add"}})
        << call(7, "maxdaw_run", {{"command", "track.set"}, {"params", {{"id", "t9"}, {"mute", true}}}})
        << call(8, "maxdaw_run", {{"command", "project.save"}, {"params", {{"dir", "Saved by MCP"}}}})
        << call(9, "track_set", {{"id", "t1"}, {"pan", -0.5}})
        << call(10, "no_such_tool_x", json::object())
        << "this is not json\n"
        << R"({"jsonrpc":"2.0","id":11,"method":"resources/list"})" << "\n"
        << R"({"jsonrpc":"2.0","id":12,"method":"ping"})" << "\n"
        << call(13, "maxdaw_run", json::object())
        << call(14, "maxdaw_run", {{"commands", json::array({{{"cmd", "track.add"}}, {{"cmd", "track.remove"}, {"params", {{"id", "t77"}}}}})}})
        // Protocol 2025-03-26 has JSON-RPC batches: one array in, one array out (no
        // entry for the notification).
        << R"([{"jsonrpc":"2.0","id":15,"method":"ping"},{"jsonrpc":"2.0","method":"notifications/x"},)"
        << R"({"jsonrpc":"2.0","id":16,"method":"tools/call","params":{"name":"maxdaw_help","arguments":{"topic":"track.add","format":5}}}])" << "\n"
        << call(17, "maxdaw_run", {{"commands", json::array({{{"cmd", "track.add"}}})}, {"atomic", "yes"}})
        << R"({"jsonrpc":"2.0","id":18})" << "\n";
  }

  // Relative paths in tool arguments are relative to where the MCP server runs.
  const auto home = std::filesystem::current_path();
  std::filesystem::current_path(sandbox.root());
  const CliResult result = sandbox.runWithInput({"mcp"}, input);
  std::filesystem::current_path(home);
  INFO(result.output);
  REQUIRE(result.exitCode == 0);

  // stdout carries nothing but one JSON-RPC message per line.
  std::map<int, json> replies;
  json parseError;
  json batchReply;
  std::istringstream lines(result.output);
  std::string line;
  int count = 0;
  while (std::getline(lines, line)) {
    if (line.empty()) continue;
    const json parsed = json::parse(line);
    ++count;
    if (parsed.is_array()) batchReply = parsed;
    for (const json& message : parsed.is_array() ? parsed : json::array({parsed})) {
      REQUIRE(message["jsonrpc"] == "2.0");
      if (message["id"].is_null())
        parseError = message;
      else
        replies[message["id"].get<int>()] = message;
    }
  }
  CHECK(count == 18);  // 14 requests + the parse error + one batch + 2; notifications get no reply
  const auto text = [&](int id) { return replies.at(id)["result"]["content"][0]["text"].get<std::string>(); };
  const auto isError = [&](int id) { return replies.at(id)["result"]["isError"].get<bool>(); };

  CHECK(replies.at(1)["result"]["protocolVersion"] == "2025-03-26");
  CHECK(replies.at(1)["result"]["serverInfo"]["name"] == "maxdaw");
  CHECK(replies.at(1)["result"]["capabilities"].contains("tools"));
  CHECK_FALSE(replies.at(1)["result"]["instructions"].get<std::string>().empty());

  std::vector<std::string> tools;
  for (const auto& tool : replies.at(2)["result"]["tools"]) {
    tools.push_back(tool["name"].get<std::string>());
    CHECK(tool["inputSchema"]["type"] == "object");
    CHECK_FALSE(tool["description"].get<std::string>().empty());
  }
  CHECK(tools == std::vector<std::string>{"maxdaw_help", "maxdaw_run", "maxdaw_overview", "maxdaw_comments", "maxdaw_write_notes",
                                          "maxdaw_render"});

  CHECK_FALSE(isError(3));
  CHECK(json::parse(text(3)) == json{{"name", "Via MCP"}});
  const json batch = json::parse(text(4));
  REQUIRE(batch.size() == 2);
  CHECK(batch[0]["id"] == "t1");
  CHECK(batch[1]["name"] == "Bass");
  CHECK_THAT(text(5), ContainsSubstring("\"Via MCP\" | 120 bpm"));
  CHECK_THAT(text(5), ContainsSubstring("t2 \"Bass\" [no instrument] vol -6"));
  CHECK(json::parse(text(6))["params"]["properties"].contains("volumeDb"));

  // A failed command is a tool result with isError and the same error JSON as the CLI.
  CHECK(isError(7));
  CHECK(json::parse(text(7))["error"]["code"] == "E_NOT_FOUND");
  CHECK(json::parse(text(7))["error"]["hint"] == "Valid track ids: t1, t2.");

  CHECK_FALSE(isError(8));
  CHECK(std::filesystem::is_regular_file(sandbox.root() / "Saved by MCP" / "project.json"));
  CHECK(json::parse(text(9)) == json{{"id", "t1"}, {"pan", -0.5}});  // per-command tool name

  CHECK(replies.at(10)["error"]["code"] == -32602);
  CHECK(parseError["error"]["code"] == -32700);
  CHECK(replies.at(11)["error"]["code"] == -32601);
  CHECK(replies.at(12)["result"] == json::object());
  CHECK(isError(13));
  CHECK(json::parse(text(13))["error"]["code"] == "E_INVALID");
  CHECK(isError(14));
  CHECK_THAT(json::parse(text(14))["error"]["message"].get<std::string>(), ContainsSubstring("batch command #2 failed"));

  REQUIRE(batchReply.size() == 2);
  CHECK(replies.at(15)["result"] == json::object());
  CHECK(isError(16));  // a wrongly typed argument is the tool's error, not an internal one
  CHECK(isError(17));
  CHECK(json::parse(text(17))["error"]["code"] == "E_INVALID");
  CHECK_THAT(json::parse(text(17))["error"]["message"].get<std::string>(), ContainsSubstring("'atomic' must be true or false"));
  CHECK(replies.at(18)["error"]["code"] == -32600);  // no method: answered with its own id

  // The MCP server and the CLI talk to the same host and project.
  const json tracks = sandbox.run({"track.list"}).parsed()["tracks"];
  REQUIRE(tracks.size() == 2);
  CHECK(tracks[0]["pan"] == -0.5);
}

TEST_CASE("long commands report progress: CLI stderr with --progress, MCP notifications/progress", "[e2e][progress]") {
  Sandbox sandbox;
  REQUIRE(sandbox.run({"project.new", "--name", "Progresso"}).exitCode == 0);
  REQUIRE(sandbox.run({"track.add", "--name", "Piano"}).exitCode == 0);
  REQUIRE(sandbox.run({"track.setInstrument", "--track", "t1", "--plugin", "builtin:synth"}).exitCode == 0);
  REQUIRE(sandbox.run({"clip.write", "--track", "t1", "--notes", "C4:q E4 G4 C5"}).exitCode == 0);

  // Without --progress and without a terminal, stderr stays quiet and stdout is the result.
  CliResult quiet = sandbox.run({"render", "--file", files::toUtf8(sandbox.root() / "quiet.wav")}, true);
  INFO(quiet.output);
  REQUIRE(quiet.exitCode == 0);
  CHECK(quiet.parsed()["silent"] == false);

  // --progress: JSON lines on stderr, the result alone on stdout.
  CliResult stdoutOnly = sandbox.run({"--progress", "render", "--file", files::toUtf8(sandbox.root() / "a.wav")});
  REQUIRE(stdoutOnly.exitCode == 0);
  CHECK(stdoutOnly.parsed()["waitedSec"] == 0.0);
  CliResult both = sandbox.run({"--progress", "render", "--file", files::toUtf8(sandbox.root() / "b.wav")}, true);
  INFO(both.output);
  REQUIRE(both.exitCode == 0);
  std::vector<json> progress;
  json last;
  std::istringstream lines(both.output);
  for (std::string line; std::getline(lines, line);) {
    if (line.empty()) continue;
    const json message = json::parse(line);
    if (message.contains("progress")) progress.push_back(message);
    else last = message;
  }
  REQUIRE(progress.size() >= 2);
  CHECK(progress.front()["progress"] == 0.0);
  CHECK(progress.front()["message"] == "preparing plugins");
  CHECK(progress.back()["progress"] == 1.0);
  CHECK(last["file"].is_string());

  // MCP: a tools/call with a progressToken gets notifications/progress for it.
  const auto input = sandbox.root() / "mcp-progress.jsonl";
  {
    const json withToken = {{"jsonrpc", "2.0"},
                            {"id", 2},
                            {"method", "tools/call"},
                            {"params",
                             {{"name", "maxdaw_render"},
                              {"arguments", {{"file", files::toUtf8(sandbox.root() / "mcp.wav")}}},
                              {"_meta", {{"progressToken", "render-1"}}}}}};
    const json withoutToken = {{"jsonrpc", "2.0"},
                               {"id", 3},
                               {"method", "tools/call"},
                               {"params", {{"name", "maxdaw_render"}, {"arguments", {{"file", files::toUtf8(sandbox.root() / "mcp2.wav")}}}}}};
    std::ofstream out(input, std::ios::binary);
    out << R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18"}})" << "\n"
        << withToken.dump() << "\n"
        << withoutToken.dump() << "\n";
  }
  const CliResult mcp = sandbox.runWithInput({"mcp"}, input);
  INFO(mcp.output);
  REQUIRE(mcp.exitCode == 0);
  std::vector<json> notifications;
  std::vector<int> replyOrder;
  std::istringstream mcpLines(mcp.output);
  for (std::string line; std::getline(mcpLines, line);) {
    if (line.empty()) continue;
    const json message = json::parse(line);
    if (message.contains("id")) {
      replyOrder.push_back(message["id"].get<int>());
      if (message["id"] == 2) CHECK(notifications.size() >= 2);  // all of them came before the result
    } else {
      notifications.push_back(message);
    }
  }
  CHECK(replyOrder == std::vector<int>{1, 2, 3});
  REQUIRE(notifications.size() >= 2);
  double previous = -1.0;
  for (const auto& notification : notifications) {
    CHECK(notification["method"] == "notifications/progress");
    CHECK(notification["params"]["progressToken"] == "render-1");
    CHECK(notification["params"]["total"] == 1.0);
    CHECK(notification["params"]["progress"].get<double>() > previous);  // MCP: always increasing
    previous = notification["params"]["progress"].get<double>();
  }
  CHECK(previous == 1.0);
}

TEST_CASE("MAXDAW_MCP_TOOLS=all lists every command as a tool", "[e2e][mcp]") {
  Sandbox sandbox;
  const auto input = sandbox.root() / "mcp-all.jsonl";
  {
    std::ofstream out(input, std::ios::binary);
    out << R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"1999-01-01"}})" << "\n"
        << R"({"jsonrpc":"2.0","id":2,"method":"tools/list"})" << "\n"
        // 2025-06-18 has no batches; wrongly typed fields are invalid params.
        << R"([{"jsonrpc":"2.0","id":3,"method":"ping"}])" << "\n"
        << R"({"jsonrpc":"2.0","id":4,"method":"initialize","params":{"protocolVersion":7,"clientInfo":{"name":5}}})" << "\n"
        << R"({"jsonrpc":"2.0","id":{"deep":[1]},"method":"ping"})" << "\n";
  }
  setEnvironment("MAXDAW_MCP_TOOLS", "all");
  const CliResult result = sandbox.runWithInput({"mcp"}, input);
  setEnvironment("MAXDAW_MCP_TOOLS", "");
  INFO(result.output);
  REQUIRE(result.exitCode == 0);

  std::istringstream lines(result.output);
  std::string first, second;
  std::getline(lines, first);
  std::getline(lines, second);
  // An unknown protocol version is answered with the newest one we speak.
  CHECK(json::parse(first)["result"]["protocolVersion"] == "2025-06-18");
  std::map<std::string, json> tools;
  const json listed = json::parse(second);
  for (const auto& tool : listed["result"]["tools"]) tools[tool["name"].get<std::string>()] = tool;
  REQUIRE(tools.count("maxdaw_run") == 1);
  REQUIRE(tools.count("track_add") == 1);
  CHECK(tools["track_add"]["inputSchema"]["properties"].contains("volumeDb"));
  CHECK(tools.count("project_overview") == 1);
  CHECK(tools.count("host_status") == 1);

  std::string third, fourth, fifth;
  std::getline(lines, third);
  std::getline(lines, fourth);
  std::getline(lines, fifth);
  const json refusedBatch = json::parse(third);
  CHECK(refusedBatch["error"]["code"] == -32600);
  CHECK_THAT(refusedBatch["error"]["message"].get<std::string>(), ContainsSubstring("2025-06-18"));
  CHECK(json::parse(fourth)["id"] == 4);
  CHECK(json::parse(fourth)["error"]["code"] == -32602);
  CHECK(json::parse(fifth)["id"].is_null());  // an object id is never echoed
  CHECK(json::parse(fifth)["error"]["code"] == -32600);
}

TEST_CASE("docs/COMMANDS.md is up to date", "[e2e][docs]") {
  Sandbox sandbox;
  const CliResult generated = sandbox.run({"help", "--markdown", "--text"});
  REQUIRE(generated.exitCode == 0);

  const auto normalise = [](std::string text) {
    text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
    return text;
  };
  std::string checkedIn;
  try {
    checkedIn = files::readText(files::fromUtf8(std::string(MAXDAW_SOURCE_DIR) + "/docs/COMMANDS.md"));
  } catch (const CommandError&) {
    FAIL("docs/COMMANDS.md is missing. Generate it with scripts/gen-docs.ps1.");
  }
  // A command was added or changed: run scripts/gen-docs.ps1 and commit the result.
  CHECK(normalise(checkedIn) == normalise(generated.output));
}
