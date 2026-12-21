// End-to-end comments: two CLI identities against one headless host (one waits in
// comment.wait while the other comments), identity from flags and environment, host
// shutdown releasing a waiter, and the MCP maxdaw_comments tool over stdio.
//
// Like CliEndToEndTests.cpp, every test case gets a private MAXDAW_DATA_DIR and its
// own instance name, and always stops (or kills) the host it started.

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

void setEnv(const std::string& name, const std::string& value) {
#if defined(_WIN32)
  _putenv_s(name.c_str(), value.c_str());
#else
  setenv(name.c_str(), value.c_str(), 1);
#endif
}

void killPid(long long pid) {
#if defined(_WIN32)
  if (const HANDLE process = OpenProcess(PROCESS_TERMINATE, FALSE, static_cast<DWORD>(pid))) {
    TerminateProcess(process, 1);
    CloseHandle(process);
  }
#else
  kill(static_cast<pid_t>(pid), SIGKILL);
#endif
}

// Quotes an argument so the C runtime's argv parser gives it back unchanged.
std::string quoted(const std::string& arg) {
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

struct Output {
  int exitCode = -1;
  std::string text;
  json parsed() const { return json::parse(text); }
};

Output finish(juce::ChildProcess& process) {
  Output out;
  out.text = process.readAllProcessOutput().toStdString();
  process.waitForProcessToFinish(30000);
  out.exitCode = static_cast<int>(process.getExitCode());
  return out;
}

class CommentSandbox {
 public:
  CommentSandbox() {
    static std::atomic<int> counter{0};
    const std::string unique = std::to_string(currentProcessId()) + "-c" + std::to_string(counter++);
    instance_ = "e2e-" + unique;
    root_ = std::filesystem::temp_directory_path() / ("maxdaw-e2e-" + unique);
    std::filesystem::create_directories(root_);
    setEnv("MAXDAW_DATA_DIR", files::toUtf8(root_ / "data"));
    setEnv("MAXDAW_INSTANCE", "");
    setEnv("MAXDAW_AUTHOR", "");
    setEnv("MAXDAW_AUTHOR_KIND", "");
  }

  ~CommentSandbox() {
    setEnv("MAXDAW_AUTHOR", "");
    setEnv("MAXDAW_AUTHOR_KIND", "");
    if (const auto info = readInstanceFile(instance_, root_ / "data" / "instances")) {
      run({"host", "stop", "--discard"});
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
      while (isProcessAlive(info->pid) && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
      if (isProcessAlive(info->pid)) killPid(info->pid);
    }
    std::error_code ec;
    std::filesystem::remove_all(root_, ec);
  }

  std::string commandLine(const std::vector<std::string>& args) const {
    std::string line = quoted(std::string(MAXDAW_BIN_DIR) + "/maxdaw" + kExeSuffix) + " --instance " + quoted(instance_);
    for (const auto& arg : args) line += " " + quoted(arg);
    return line;
  }

  Output run(const std::vector<std::string>& args) const {
    juce::ChildProcess process;
    if (!process.start(juce::String::fromUTF8(commandLine(args).c_str()), juce::ChildProcess::wantStdOut)) return {};
    return finish(process);
  }

  json ok(const std::vector<std::string>& args) const {
    const Output out = run(args);
    INFO(out.text);
    REQUIRE(out.exitCode == 0);
    return out.parsed();
  }

  std::unique_ptr<juce::ChildProcess> launch(const std::vector<std::string>& args) const {
    auto process = std::make_unique<juce::ChildProcess>();
    process->start(juce::String::fromUTF8(commandLine(args).c_str()), juce::ChildProcess::wantStdOut);
    return process;
  }

  // `maxdaw mcp` with the content of `inputFile` on its standard input.
  Output mcp(const std::filesystem::path& inputFile) const {
    const std::string redirected = commandLine({"mcp"}) + " < " + quoted(files::toUtf8(inputFile));
#if defined(_WIN32)
    const std::string line = "cmd.exe /d /s /c \"" + redirected + "\"";
#else
    const std::string line = "/bin/sh -c " + quoted(redirected);
#endif
    juce::ChildProcess process;
    if (!process.start(juce::String::fromUTF8(line.c_str()), juce::ChildProcess::wantStdOut)) return {};
    return finish(process);
  }

  const std::filesystem::path& root() const { return root_; }

 private:
  std::string instance_;
  std::filesystem::path root_;
};

const std::vector<std::string> kHuman = {"--author", "Felipe", "--as", "human"};
const std::vector<std::string> kAgent = {"--author", "claude"};

std::vector<std::string> with(const std::vector<std::string>& identity, std::vector<std::string> args) {
  args.insert(args.begin(), identity.begin(), identity.end());
  return args;
}

}  // namespace

TEST_CASE("two CLI identities: an agent waits while the human comments", "[e2e][comments]") {
  CommentSandbox s;
  s.ok({"project.new", "--name", "Canção"});
  s.ok({"track.add", "--name", "Bateria"});

  const json request = s.ok(with(kHuman, {"comment.add", "--track", "t1", "--bars", "5-6", "--message", "fill mais agressivo — ação"}));
  CHECK(request["label"] == "Bateria (t1) · bars 5-6");
  CHECK(request["assignee"] == "agent");
  const std::string id = request["id"];

  // The agent's queue, UTF-8 intact.
  const json rows = s.ok(with(kAgent, {"comment.list", "--assignee", "agent"}))["comments"];
  REQUIRE(rows.size() == 1);
  CHECK(rows[0]["text"] == "fill mais agressivo — ação");
  CHECK(rows[0]["author"] == "Felipe");
  const json start = s.ok(with(kAgent, {"comment.wait"}));
  CHECK(start["open"].size() == 1);
  const std::string cursor = std::to_string(start["cursor"].get<long long>());

  // The agent waits; its own comment does not wake it, the human's reply does.
  auto waiter = s.launch(with(kAgent, {"comment.wait", "--since", cursor, "--timeoutSec", "60"}));
  std::this_thread::sleep_for(std::chrono::milliseconds(500));
  s.ok(with(kAgent, {"comment.reply", "--id", id, "--message", "Até o compasso 7?"}));
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  CHECK(waiter->isRunning());
  s.ok(with(kHuman, {"comment.reply", "--id", id, "--message", "Sim, até o 7.1"}));
  const Output woke = finish(*waiter);
  INFO(woke.text);
  REQUIRE(woke.exitCode == 0);
  const json changes = woke.parsed()["changes"];
  REQUIRE(changes.size() == 1);
  CHECK(changes[0] == json{{"id", id}, {"action", "replied"}, {"by", "Felipe"}, {"byKind", "human"}, {"text", "Sim, até o 7.1"}});
  CHECK(woke.parsed()["comments"][0]["replies"] == 2);

  // The agent resolves; the thread records who said what.
  s.ok(with(kAgent, {"comment.resolve", "--id", id, "--resolution", "Fill com tons em semicolcheias até 7.1"}));
  const json got = s.ok({"comment.get", "--id", id, "--no-context"});
  CHECK(got["status"] == "done");
  CHECK(got["resolvedBy"] == "claude");
  CHECK(got["replies"][0]["author"] == "claude");
  CHECK(got["replies"][1]["authorKind"] == "human");

  // Undo steps say who made them.
  s.ok(with(kHuman, {"track.set", "--id", "t1", "--mute"}));
  CHECK(s.ok({"project.history", "--limit", "1"})["undo"][0] == json{{"label", "track.set"}, {"by", "Felipe"}});

  // Identity from the environment; the default is "cli", an agent.
  setEnv("MAXDAW_AUTHOR", "Ana");
  setEnv("MAXDAW_AUTHOR_KIND", "human");
  const json fromEnv = s.ok({"comment.add", "--message", "Gostei da introdução"});
  setEnv("MAXDAW_AUTHOR", "");
  setEnv("MAXDAW_AUTHOR_KIND", "");
  CHECK(fromEnv["assignee"] == "agent");
  CHECK(s.ok({"comment.get", "--id", fromEnv["id"].get<std::string>(), "--no-context"})["author"] == "Ana");
  const json plain = s.ok({"comment.add", "--message", "nota"});
  CHECK(plain["assignee"] == "human");
  CHECK(s.ok({"comment.get", "--id", plain["id"].get<std::string>(), "--no-context"})["author"] == "cli");
  CHECK(s.run({"--as", "robot", "comment.list"}).exitCode != 0);

  // The overview shows the open requests where they apply.
  const std::string overview = s.ok({"project.overview"})["text"];
  CHECK_THAT(overview, ContainsSubstring("comments: 2 open (1 for agent, 1 for human), 1 resolved"));
  CHECK_THAT(overview, ContainsSubstring("! n3 project → agent: Gostei da introdução (human:Ana)"));

  // Two callers that both kept the default name "cli": the waiting one still wakes for
  // the other's comment (and is told to pick a name of its own).
  const std::string now = std::to_string(s.ok({"comment.wait"})["cursor"].get<long long>());
  auto plainWaiter = s.launch({"comment.wait", "--since", now, "--timeoutSec", "60"});
  std::this_thread::sleep_for(std::chrono::milliseconds(500));
  s.ok({"comment.add", "--track", "t1", "--bars", "3", "--message", "segundo agente pede revisão"});
  const Output plainWoke = finish(*plainWaiter);
  INFO(plainWoke.text);
  REQUIRE(plainWoke.exitCode == 0);
  REQUIRE(plainWoke.parsed()["changes"].size() == 1);
  CHECK(plainWoke.parsed()["changes"][0]["by"] == "cli");
  CHECK_FALSE(plainWoke.parsed().contains("timedOut"));
  CHECK(plainWoke.parsed().contains("hint"));
}

TEST_CASE("stopping the host releases a pending comment.wait", "[e2e][comments]") {
  CommentSandbox s;
  s.ok({"project.new"});
  const std::string cursor = std::to_string(s.ok({"comment.wait"})["cursor"].get<long long>());
  auto waiter = s.launch(with(kAgent, {"comment.wait", "--since", cursor, "--timeoutSec", "600"}));
  std::this_thread::sleep_for(std::chrono::milliseconds(800));
  REQUIRE(waiter->isRunning());

  const auto started = std::chrono::steady_clock::now();
  s.ok({"host", "stop", "--discard"});
  CHECK(waiter->waitForProcessToFinish(15000));
  CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds(15));
  if (waiter->isRunning()) waiter->kill();
}

TEST_CASE("MCP maxdaw_comments: the agent's queue over stdio", "[e2e][mcp][comments]") {
  CommentSandbox s;
  s.ok({"project.new", "--name", "Via MCP"});
  s.ok({"track.add", "--name", "Piano"});
  s.ok({"clip.add", "--track", "t1", "--length", "8", "--notes", "C4:q E4 G4 C5 D5 E5 F5 G5"});
  const std::string id = s.ok(with(kHuman, {"comment.add", "--clip", "c2", "--bars", "2", "--message", "mais suave aqui"}))["id"];

  const auto input = s.root() / "mcp-comments.jsonl";
  const auto call = [](int requestId, const json& arguments) {
    return json{{"jsonrpc", "2.0"},
                {"id", requestId},
                {"method", "tools/call"},
                {"params", {{"name", "maxdaw_comments"}, {"arguments", arguments}}}}
               .dump() +
           "\n";
  };
  {
    std::ofstream out(input, std::ios::binary);
    out << json{{"jsonrpc", "2.0"},
                {"id", 1},
                {"method", "initialize"},
                {"params", {{"protocolVersion", "2025-06-18"}, {"clientInfo", {{"name", "test-agent"}, {"version", "1"}}}}}}
               .dump()
        << "\n"
        << json{{"jsonrpc", "2.0"}, {"id", 2}, {"method", "tools/list"}}.dump() << "\n"
        << call(3, json::object())
        << call(4, {{"action", "get"}, {"id", id}})
        << call(5, {{"action", "add"}, {"text", "Piano ou Rhodes?"}, {"track", "t1"}, {"assignee", "human"}, {"tags", {"question"}}})
        << call(6, {{"action", "resolve"}, {"id", id}, {"resolution", "Velocity 70 no compasso 2"}})
        << call(7, {{"action", "wait"}, {"assignee", "agent"}})
        << call(8, {{"action", "frobnicate"}})
        << call(9, {{"action", "list"}, {"status", "all"}, {"assignee", "any"}, {"at", 2.1}});
  }
  const Output result = s.mcp(input);
  INFO(result.text);
  REQUIRE(result.exitCode == 0);

  std::map<int, json> replies;
  std::istringstream lines(result.text);
  std::string line;
  while (std::getline(lines, line))
    if (!line.empty()) {
      const json message = json::parse(line);
      replies[message["id"].get<int>()] = message;
    }
  const auto text = [&](int requestId) { return json::parse(replies.at(requestId)["result"]["content"][0]["text"].get<std::string>()); };
  const auto isError = [&](int requestId) { return replies.at(requestId)["result"]["isError"].get<bool>(); };

  CHECK_THAT(replies.at(1)["result"]["instructions"].get<std::string>(), ContainsSubstring("maxdaw_comments"));
  bool listed = false;
  for (const auto& tool : replies.at(2)["result"]["tools"])
    if (tool["name"] == "maxdaw_comments") {
      listed = true;
      CHECK(tool["inputSchema"]["properties"].contains("action"));
    }
  CHECK(listed);

  // Default action: the open comments for agents.
  REQUIRE_FALSE(isError(3));
  const json queue = text(3)["comments"];
  REQUIRE(queue.size() == 1);
  CHECK(queue[0]["id"] == id);
  CHECK(queue[0]["where"] == "Piano (t1) · clip Piano (c2) · bar 2");

  const json got = text(4);
  CHECK(got["text"] == "mais suave aqui");
  CHECK(got["context"]["midi"][0]["indices"] == json::array({4, 5, 6, 7}));

  // Signed with the MCP client's name; 'text' is accepted for 'message'.
  REQUIRE_FALSE(isError(5));
  CHECK(text(5)["assignee"] == "human");
  REQUIRE_FALSE(isError(6));
  CHECK(text(7)["open"].empty());  // nothing left for agents
  CHECK(isError(8));
  CHECK(text(8)["error"]["code"] == "E_INVALID");
  CHECK(text(9)["comments"].size() == 2);  // the resolved one at bar 2, and the question (no time matches any)

  const std::string question = text(5)["id"];
  const json asked = s.ok({"comment.get", "--id", question, "--no-context"});
  CHECK(asked["author"] == "test-agent");
  CHECK(asked["authorKind"] == "agent");
  CHECK(asked["tags"] == json::array({"question"}));
  CHECK(s.ok({"comment.get", "--id", id, "--no-context"})["resolvedBy"] == "test-agent");
}
