// comment.wait: the long poll an agent sits in until someone else touches a comment.
// The waiter runs on its own thread like an RPC connection; the "main thread" is the
// test thread, serialised with the waiter's snapshots through one mutex.

#include <chrono>
#include <future>
#include <mutex>
#include <thread>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "TestSupport.h"
#include "core/model/ProjectJson.h"

using namespace maxdaw;
using namespace maxdaw::test;
using namespace std::chrono_literals;

namespace {

const CallerInfo kFelipe{"human", "Felipe"};
const CallerInfo kClaude{"agent", "claude-code"};

// A fixture whose session reaches "the main thread" through a mutex, as the host's
// dispatcher does, so a waiter thread can take snapshots while the test edits.
struct WaitFixture : CoreFixture {
  std::mutex mainThread;
  WaitFixture() {
    session.setMainThreadDispatcher([this](const std::function<void()>& job) {
      std::lock_guard lock(mainThread);
      job();
    });
  }

  // Runs a command as `who`: on "the main thread", except comment.wait, which (as a
  // Worker command) takes its snapshots through the dispatcher itself.
  json as(const CallerInfo& who, const std::string& name, const json& params = json::object()) {
    std::unique_lock lock(mainThread, std::defer_lock);
    if (name != "comment.wait") lock.lock();
    CommandContext callContext = context;
    callContext.setCaller(who);
    return registry.run(callContext, name, params);
  }

  // comment.wait on another thread, as `who`.
  std::future<json> waitAs(const CallerInfo& who, json params) {
    return std::async(std::launch::async, [this, who, params] {
      CommandContext callContext = context;
      callContext.setCaller(who);
      return registry.run(callContext, "comment.wait", params);
    });
  }
};

}  // namespace

TEST_CASE("comment.wait without a cursor returns the open comments for the caller", "[comments][wait]") {
  WaitFixture f;
  f.as(kFelipe, "track.add", {{"name", "Bateria"}});
  const json mine = f.as(kFelipe, "comment.add", {{"track", "t1"}, {"bars", "5-6"}, {"message", "fill"}})["id"];
  f.as(kClaude, "comment.add", {{"message", "Qual kit?"}});  // for the human

  const json state = f.as(kClaude, "comment.wait");
  CHECK(state["cursor"] == 2);
  CHECK(state["changes"].empty());
  REQUIRE(state["open"].size() == 1);
  CHECK(state["open"][0]["id"] == mine);
  CHECK(f.as(kFelipe, "comment.wait")["open"].size() == 1);  // the human's queue: the question
  CHECK(f.as(kClaude, "comment.wait", {{"assignee", "any"}})["open"].size() == 2);
}

TEST_CASE("comment.wait wakes on someone else's change and ignores the caller's own", "[comments][wait]") {
  WaitFixture f;
  f.as(kFelipe, "track.add", {{"name", "Bateria"}});
  const std::uint64_t cursor = f.as(kClaude, "comment.wait")["cursor"];

  auto waiting = f.waitAs(kClaude, {{"since", cursor}, {"timeoutSec", 20}});
  // The agent's own comment does not wake it...
  f.as(kClaude, "comment.add", {{"message", "Vou começar pelo baixo"}, {"assignee", "any"}});
  CHECK(waiting.wait_for(300ms) == std::future_status::timeout);
  // ...the human's does, promptly.
  const auto started = std::chrono::steady_clock::now();
  const json id = f.as(kFelipe, "comment.add", {{"track", "t1"}, {"bars", "1"}, {"message", "mais forte"}})["id"];
  REQUIRE(waiting.wait_for(5s) == std::future_status::ready);
  CHECK(std::chrono::steady_clock::now() - started < 2s);
  const json woke = waiting.get();
  CHECK(woke["cursor"] == cursor + 2);
  REQUIRE(woke["changes"].size() == 1);
  CHECK(woke["changes"][0] == json{{"id", id}, {"action", "added"}, {"by", "Felipe"}, {"byKind", "human"}});
  REQUIRE(woke["comments"].size() == 1);
  CHECK(woke["comments"][0]["where"] == "Bateria (t1) · bar 1");
  CHECK_FALSE(woke.contains("timedOut"));

  CHECK(woke["comments"][0]["authorKind"] == "human");
  CHECK_FALSE(woke.contains("hint"));

  // Changes made while nobody waited are returned at once from the cursor; what was
  // said (the reply, the reopen note) comes with the change.
  f.as(kFelipe, "comment.reply", {{"id", id}, {"message", "e no 2 também"}});
  f.as(kClaude, "comment.resolve", {{"id", id}, {"resolution", "Velocity 110 nos compassos 1-2"}});
  f.as(kFelipe, "comment.reopen", {{"id", id}});
  const json next = f.as(kClaude, "comment.wait", {{"since", woke["cursor"]}, {"timeoutSec", 0}});
  REQUIRE(next["changes"].size() == 2);
  CHECK(next["changes"][0] ==
        json{{"id", id}, {"action", "replied"}, {"by", "Felipe"}, {"byKind", "human"}, {"text", "e no 2 também"}});
  CHECK(next["changes"][1]["action"] == "reopened");
  CHECK_FALSE(next["changes"][1].contains("text"));  // reopened without a note
  CHECK(next["cursor"] == woke["cursor"].get<std::uint64_t>() + 3);

  // The human's resolution and reopen note, as the agent sees them.
  const std::uint64_t later = next["cursor"];
  f.as(kFelipe, "comment.resolve", {{"id", id}, {"status", "wontdo"}, {"resolution", "Deixa como está"}});
  f.as(kFelipe, "comment.reopen", {{"id", id}, {"message", "Mudei de ideia: mais forte no 1.1"}});
  const json said = f.as(kClaude, "comment.wait", {{"since", later}, {"timeoutSec", 0}});
  REQUIRE(said["changes"].size() == 2);
  CHECK(said["changes"][0]["text"] == "Deixa como está");
  CHECK(said["changes"][1]["text"] == "Mudei de ideia: mais forte no 1.1");
}

TEST_CASE("comment.wait under a shared default name wakes for every change and says so", "[comments][wait]") {
  // Two agents (or an agent and a human at a terminal) that both left the CLI's default
  // name: a filter on "my own changes" would hide each one's comments from the other.
  WaitFixture f;
  const CallerInfo cli{"agent", "cli"};
  const json start = f.as(cli, "comment.wait");
  CHECK_THAT(start["hint"].get<std::string>(), Catch::Matchers::ContainsSubstring("MAXDAW_AUTHOR"));
  const std::uint64_t cursor = start["cursor"];

  auto waiting = f.waitAs(cli, {{"since", cursor}, {"timeoutSec", 20}});
  CHECK(waiting.wait_for(200ms) == std::future_status::timeout);
  const json id = f.as(cli, "comment.add", {{"message", "segundo agente pede revisão"}})["id"];
  REQUIRE(waiting.wait_for(5s) == std::future_status::ready);
  const json woke = waiting.get();
  CHECK_FALSE(woke.contains("timedOut"));
  REQUIRE(woke["changes"].size() == 1);
  CHECK(woke["changes"][0]["id"] == id);
  CHECK(woke["changes"][0]["by"] == "cli");
  CHECK(woke.contains("hint"));
}

TEST_CASE("comment.wait filters by assignee and times out", "[comments][wait]") {
  WaitFixture f;
  const std::uint64_t cursor = f.as(kClaude, "comment.wait")["cursor"];

  auto waiting = f.waitAs(kClaude, {{"since", cursor}, {"timeoutSec", 0.4}, {"assignee", "agent"}});
  f.as(kFelipe, "comment.add", {{"message", "nota para mim mesmo"}, {"assignee", "human"}});
  const auto started = std::chrono::steady_clock::now();
  REQUIRE(waiting.wait_for(5s) == std::future_status::ready);
  const json result = waiting.get();
  CHECK(result["timedOut"] == true);
  CHECK(result["changes"].empty());
  CHECK(std::chrono::steady_clock::now() - started < 2s);
  // The cursor moved past the change it skipped.
  CHECK(result["cursor"] == cursor + 1);
}

TEST_CASE("comment.wait returns when the host shuts down", "[comments][wait]") {
  WaitFixture f;
  auto waiting = f.waitAs(kClaude, {{"since", 0}, {"timeoutSec", 600}});
  CHECK(waiting.wait_for(200ms) == std::future_status::timeout);
  f.session.commentFeed().shutdown();
  REQUIRE(waiting.wait_for(5s) == std::future_status::ready);
  const json result = waiting.get();
  CHECK(result["shutdown"] == true);
  CHECK(result["changes"].empty());
  // Later waits do not block at all.
  CHECK(f.as(kClaude, "comment.wait", {{"since", 0}, {"timeoutSec", 600}})["shutdown"] == true);
}

TEST_CASE("a cursor from an earlier host starts over", "[comments][wait]") {
  WaitFixture f;
  f.as(kFelipe, "comment.add", {{"message", "x"}});
  const json result = f.as(kClaude, "comment.wait", {{"since", 999}, {"timeoutSec", 600}});
  CHECK(result["reset"] == true);
  CHECK(result["cursor"] == 1);
  CHECK(result["open"].size() == 1);
}

TEST_CASE("a project opened, created or reloaded under a waiting agent wakes it with reset", "[comments][wait]") {
  WaitFixture f;
  TempDir temp;
  const std::string dir = temp.utf8() + "/proj2";
  f.as(kFelipe, "comment.add", {{"message", "Pode revisar o baixo?"}});
  f.as(kFelipe, "project.save", {{"dir", dir}});
  f.as(kFelipe, "project.new", {{"name", "Outro"}});

  std::uint64_t cursor = f.as(kClaude, "comment.wait")["cursor"];
  auto waiting = f.waitAs(kClaude, {{"since", cursor}, {"timeoutSec", 600}});
  CHECK(waiting.wait_for(200ms) == std::future_status::timeout);
  f.as(kFelipe, "project.open", {{"dir", dir}});
  REQUIRE(waiting.wait_for(5s) == std::future_status::ready);
  json result = waiting.get();
  CHECK(result["reset"] == true);
  CHECK(result["changes"].empty());
  CHECK_FALSE(result.contains("timedOut"));
  REQUIRE(result["open"].size() == 1);
  CHECK(result["open"][0]["text"] == "Pode revisar o baixo?");

  // A cursor taken before the switch, used after it, resets at once too.
  cursor = result["cursor"];
  f.as(kFelipe, "project.new", {{"name", "Terceiro"}});
  result = f.as(kClaude, "comment.wait", {{"since", cursor}, {"timeoutSec", 600}});
  CHECK(result["reset"] == true);
  CHECK(result["open"].empty());

  // Reloading a file whose comments were edited by hand is a reset; one that only
  // changed the music is not.
  f.as(kFelipe, "project.open", {{"dir", dir}, {"discard", true}});
  cursor = f.as(kClaude, "comment.wait")["cursor"];
  Project edited = parseProject(files::readText(temp.path() / "proj2" / "project.json"));
  edited.name = "Renomeado";
  files::writeTextAtomic(temp.path() / "proj2" / "project.json", serializeProject(edited));
  f.as(kFelipe, "project.reload");
  result = f.as(kClaude, "comment.wait", {{"since", cursor}, {"timeoutSec", 0.2}});
  CHECK(result["timedOut"] == true);
  cursor = result["cursor"];
  edited.comments[0].text = "Pode revisar o baixo e a bateria?";
  files::writeTextAtomic(temp.path() / "proj2" / "project.json", serializeProject(edited));
  f.as(kFelipe, "project.reload");
  result = f.as(kClaude, "comment.wait", {{"since", cursor}, {"timeoutSec", 600}});
  CHECK(result["reset"] == true);
  CHECK(result["open"][0]["text"] == "Pode revisar o baixo e a bateria?");
}
