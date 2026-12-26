// End-to-end: `maxdaw mcp` that goes from one MaxDaw to another. Its client has no shell and
// cannot start it anew, so `instance` of maxdaw_run is its only way to where the human works.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "Sandbox.h"

#if defined(_WIN32)

#include "McpSession.h"

using namespace maxdaw;
using namespace maxdaw::test;
using Catch::Matchers::ContainsSubstring;

TEST_CASE("an MCP client goes to the MaxDaw that has the project", "[e2e][mcp]") {
  const Sandbox sandbox;
  setEnvironment("MAXDAW_AUDIO", "off");
  const std::string song = files::toUtf8(sandbox.root() / "Song");
  REQUIRE(sandbox.runOn("humans", {"project.new", "--name", "Song", "--dir", song}).exitCode == 0);
  REQUIRE(sandbox.runOn("humans", {"--as", "human", "host.showWindow"}).exitCode == 0);
  REQUIRE(sandbox.runOn("humans", {"--as", "human", "track.add", "--name", "Voz"}).exitCode == 0);
  const auto textOf = [](const std::optional<json>& message) {
    REQUIRE(message.has_value());
    return (*message)["result"]["content"][0]["text"].get<std::string>();
  };

  McpSession agent(sandbox, "composer");
  agent.run(10, "project.open", {{"dir", song}});
  const json refused = agent.result(10).at("error");
  CHECK(refused.at("code") == "E_STATE");
  CHECK_THAT(refused.at("message").get<std::string>(),
             ContainsSubstring("is open in the MaxDaw humans"));
  CHECK_THAT(refused.at("hint").get<std::string>(), ContainsSubstring("`instance` of maxdaw_run"));

  // There it finds what they have not saved, and every tool stays there.
  agent.runIn(11, "humans", "project.open", {{"dir", song}});
  CHECK(agent.result(11).at("alreadyOpen") == true);
  CHECK(agent.result(11).at("tracks") == 1);
  CHECK_THAT(agent.note(11), ContainsSubstring("Now working in the MaxDaw humans") &&
                                 ContainsSubstring(sandbox.instance()));
  agent.call(12, "maxdaw_overview", json::object());
  CHECK_THAT(textOf(agent.answer(12)), ContainsSubstring("Voz"));
  agent.run(13, "track.add", {{"name", "Baixo"}});
  CHECK(agent.result(13).contains("id"));
  CHECK(agent.note(13).empty());
  agent.runIn(14, "humans", "track.list");
  CHECK(agent.note(14).empty());  // it is there already
  CHECK(sandbox.runOn("humans", {"track.list"}).parsed().dump().find("Baixo") != std::string::npos);

  // For something else, a MaxDaw of its own. The answer says so also when the command fails.
  agent.run(15, "project.new", {{"name", "Agent song"}});
  CHECK_THAT(agent.result(15).at("error").at("hint").get<std::string>(),
             ContainsSubstring("`instance` of maxdaw_run"));
  agent.runIn(16, "agents-own", "track.remove", {{"track", "t9"}});
  CHECK(agent.result(16).at("error").at("code") == "E_NOT_FOUND");
  CHECK_THAT(agent.note(16), ContainsSubstring("agents-own, which was not running") && ContainsSubstring("host.quit"));
  agent.run(17, "project.new", {{"name", "Agent song"}});
  CHECK(agent.result(17).at("name") == "Agent song");
  CHECK(sandbox.runOn("agents-own", {"host", "status"}).parsed()["project"]["name"] ==
        "Agent song");
  CHECK(sandbox.runOn("humans", {"host", "status"}).parsed()["project"]["name"] == "Song");

  // What is no name, or no call, leaves it where it is.
  agent.runIn(18, "../default", "track.list");
  CHECK(agent.result(18).at("error").at("code") == "E_INVALID");
  agent.call(19, "maxdaw_run", {{"instance", "humans"}});
  CHECK(agent.result(19).at("error").at("code") == "E_INVALID");
  agent.call(20, "maxdaw_run", json::array({"instance", "humans"}));
  agent.send({{"id", 21}, {"method", "tools/call"}, {"params", json::array({1})}});
  CHECK(agent.answer(21).has_value());
  agent.run(22, "project.overview");
  CHECK_THAT(agent.result(22).dump(), ContainsSubstring("Agent song"));
}

TEST_CASE("an MCP client is told when the project it works in is gone", "[e2e][mcp]") {
  const Sandbox sandbox;
  setEnvironment("MAXDAW_AUDIO", "off");
  const auto folder = [&](const char* name) { return files::toUtf8(sandbox.root() / name); };
  sandbox.ok({"project.new", "--name", "Song", "--dir", folder("Song")});
  const auto tracksOf = [&](const char* name) { return json::parse(files::readText(sandbox.root() / name / "project.json"))["tracks"].size(); };

  McpSession agent(sandbox, "composer");
  agent.run(10, "track.add", {{"name", "Baixo"}});
  agent.run(11, "version.save", {{"message", "Baixo"}});
  CHECK(agent.result(11).contains("commit"));
  // Restoring a version opens the project again, which is the client's own doing.
  agent.run(35, "track.add", {{"name", "Guia"}});
  agent.run(36, "version.restore", {{"commit", agent.result(11).at("commit")}});
  CHECK(agent.result(36).contains("restored"));
  agent.run(37, "track.list");
  CHECK_FALSE(agent.result(37).contains("error"));

  // Another song in the same window.
  sandbox.ok({"--as", "human", "project.new", "--name", "Other", "--dir", folder("Other")});
  agent.run(12, "host.list");
  CHECK(agent.result(12).dump().find("Other") != std::string::npos);
  agent.run(13, "track.add", {{"name", "Pad"}});
  const json refused = agent.result(13).at("error");
  CHECK(refused.at("code") == "E_STATE");
  CHECK_THAT(refused.at("message").get<std::string>(), ContainsSubstring("Song is no longer open") && ContainsSubstring("Other open"));
  CHECK_THAT(refused.at("hint").get<std::string>(), ContainsSubstring("project.open"));
  // It may have sent more at once, and may look at another MaxDaw first.
  agent.run(30, "project.save");
  CHECK(agent.result(30).at("error").at("code") == "E_STATE");
  agent.runIn(31, "agents-own", "track.list");
  CHECK_FALSE(agent.result(31).contains("error"));
  agent.runIn(32, sandbox.instance(), "track.add", {{"name", "Pad"}});
  CHECK(agent.result(32).at("error").at("code") == "E_STATE");
  // An overview says what is open, and from then on the client works in it.
  agent.call(33, "maxdaw_overview", json::object());
  CHECK_THAT(agent.note(33), ContainsSubstring("Song is no longer open") && ContainsSubstring("Other open"));
  agent.run(14, "project.save");
  CHECK(agent.result(14).contains("dir"));
  CHECK(tracksOf("Other") == 0);
  agent.call(34, "maxdaw_overview", json::object());
  CHECK(agent.note(34).empty());

  // Its own changes of project are no surprise.
  agent.run(15, "project.open", {{"dir", folder("Song")}});
  agent.run(16, "track.add", {{"name", "Pad"}});
  CHECK(agent.result(16).contains("id"));
  agent.run(17, "project.save", {{"dir", folder("Copy")}});
  agent.run(18, "track.add", {{"name", "Voz"}});
  CHECK(agent.result(18).contains("id"));

  // The MaxDaw has ended, as it does with its window: no empty one takes its place unnoticed.
  REQUIRE(sandbox.run({"--as", "human", "host", "stop", "--save"}).exitCode == 0);
  agent.call(19, "maxdaw_comments", json::object());
  CHECK_THAT(agent.result(19).at("error").at("message").get<std::string>(),
             ContainsSubstring("Copy is no longer open") && ContainsSubstring("has ended"));
  agent.run(20, "project.open", {{"dir", folder("Copy")}});
  CHECK(agent.result(20).at("tracks") == 3);

  // The human opens another one while the client waits for them.
  agent.run(21, "comment.wait");
  const json since = agent.result(21).at("cursor");
  agent.run(22, "comment.wait", {{"since", since}, {"timeoutSec", 60}});
  CHECK_FALSE(agent.answer(22, 0.5).has_value());
  sandbox.ok({"--as", "human", "project.open", "--dir", folder("Other")});
  CHECK(agent.answer(22).has_value());
  agent.run(23, "track.add", {{"name", "Pad"}});
  CHECK_THAT(agent.result(23).at("error").at("message").get<std::string>(), ContainsSubstring("Copy is no longer open"));
}

TEST_CASE("calls sent together with a project.new that fails do not go into the open project", "[e2e][mcp]") {
  const Sandbox sandbox;
  setEnvironment("MAXDAW_AUDIO", "off");
  const auto folder = [&](const char* name) { return files::toUtf8(sandbox.root() / name); };
  sandbox.ok({"project.new", "--name", "Song", "--dir", folder("Song")});
  McpSession agent(sandbox, "composer");
  agent.run(10, "track.add", {{"name", "Voz"}});
  REQUIRE(agent.result(10).contains("id"));

  // (Song has unsaved changes, so it is not replaced.)
  agent.run(11, "project.new", {{"name", "Mine"}});
  CHECK(agent.result(11).at("error").at("code") == "E_STATE");
  agent.run(12, "track.remove", {{"track", agent.result(10).at("id")}});  // now the client knows
  CHECK_FALSE(agent.result(12).contains("error"));
  agent.run(13, "track.add", {{"name", "Voz"}});
  REQUIRE(agent.result(13).contains("id"));

  // The reading thread has them all before a project that is slow to answer is given up.
  agent.run(14, "comment.wait", {{"timeoutSec", 1}, {"since", 0}});
  agent.run(15, "project.new", {{"name", "Mine"}});
  agent.run(16, "track.add", {{"name", "Drums"}});
  agent.run(17, "project.save");
  agent.run(18, "help");
  CHECK(agent.result(15).at("error").at("code") == "E_STATE");
  CHECK_THAT(agent.result(16).at("error").at("message").get<std::string>(), ContainsSubstring("project.new failed"));
  CHECK(agent.result(17).at("error").at("code") == "E_STATE");
  CHECK_FALSE(agent.result(18).contains("error"));
  agent.run(19, "track.list");
  CHECK(agent.result(19).dump().find("Drums") == std::string::npos);

  // One that works instead takes the calls after it along.
  agent.run(20, "comment.wait", {{"timeoutSec", 1}, {"since", 0}});
  agent.run(21, "project.new", {{"name", "Mine"}});
  agent.run(22, "project.new", {{"name", "Mine"}, {"discard", true}});
  agent.run(23, "track.add", {{"name", "Drums"}});
  CHECK(agent.result(21).contains("error"));
  CHECK(agent.result(22).at("name") == "Mine");
  CHECK(agent.result(23).contains("id"));
}

TEST_CASE("an MCP client is told when a project that was never saved is gone", "[e2e][mcp]") {
  const Sandbox sandbox;
  setEnvironment("MAXDAW_AUDIO", "off");
  McpSession agent(sandbox, "composer");
  agent.run(10, "track.add", {{"name", "Baixo"}});
  CHECK(agent.result(10).contains("id"));

  // Another one that was never saved either, over it.
  sandbox.ok({"--as", "human", "project.new", "--name", "Other", "--discard"});
  agent.run(11, "track.add", {{"name", "Pad"}});
  CHECK_THAT(agent.result(11).at("error").at("message").get<std::string>(),
             ContainsSubstring("had not been saved") && ContainsSubstring("has a new project open"));
  agent.run(12, "project.new", {{"name", "Mine"}, {"discard", true}});
  CHECK(agent.result(12).at("name") == "Mine");

  // Saved by the human, it is still the same one.
  sandbox.ok({"--as", "human", "project.save", "--dir", files::toUtf8(sandbox.root() / "Mine")});
  agent.run(13, "track.add", {{"name", "Pad"}});
  CHECK(agent.result(13).contains("id"));
  agent.run(14, "project.new", {{"name", "Next"}, {"discard", true}});
  agent.run(15, "track.add", {{"name", "Pad"}});
  CHECK(agent.result(15).contains("id"));

  // Saved by the human and closed since the last call: it is told where.
  sandbox.ok({"--as", "human", "project.save", "--dir", files::toUtf8(sandbox.root() / "Next")});
  sandbox.ok({"--as", "human", "track.add", "--name", "Refrão"});
  REQUIRE(sandbox.run({"--as", "human", "host", "stop", "--save"}).exitCode == 0);
  agent.run(40, "track.add", {{"name", "Pad"}});
  const json next = agent.result(40).at("error");
  CHECK_THAT(next.at("message").get<std::string>(), ContainsSubstring("/Next is no longer open") && ContainsSubstring("has ended"));
  CHECK_THAT(next.at("hint").get<std::string>(), ContainsSubstring("project.open") && ContainsSubstring("/Next"));
  agent.run(41, "project.open", {{"dir", files::toUtf8(sandbox.root() / "Next")}});
  CHECK(agent.result(41).at("tracks") == 2);

  // Opened again, without what was not saved: ids may mean other things.
  agent.run(42, "track.add", {{"name", "Pad"}});
  sandbox.ok({"--as", "human", "project.open", "--dir", files::toUtf8(sandbox.root() / "Next"), "--discard"});
  agent.run(43, "track.remove", {{"track", agent.result(42).at("id")}});
  CHECK_THAT(agent.result(43).at("error").at("message").get<std::string>(), ContainsSubstring("opened again"));
  agent.run(44, "project.overview");
  CHECK_THAT(agent.note(44), ContainsSubstring("opened again"));
  agent.run(45, "track.add", {{"name", "Pad"}});
  CHECK(agent.result(45).contains("id"));
  agent.run(46, "project.new", {{"name", "Last"}, {"discard", true}});
  agent.run(47, "track.add", {{"name", "Pad"}});
  CHECK(agent.result(47).contains("id"));

  // Its host dies.
  killProcess(sandbox.ok({"host", "status"}).at("pid").get<long long>());
  REQUIRE(waitUntil([&] { return !readInstanceFile(sandbox.instance(), sandbox.instancesDir()); }));
  agent.run(16, "track.add", {{"name", "Pad"}});
  CHECK_THAT(agent.result(16).at("error").at("message").get<std::string>(), ContainsSubstring("has ended"));
  CHECK_FALSE(readInstanceFile(sandbox.instance(), sandbox.instancesDir()).has_value());  // nor was one started
  agent.run(17, "project.new", {{"name", "Again"}});
  CHECK(agent.result(17).at("name") == "Again");

  // One that it has ended itself is no news.
  agent.run(18, "host.quit", {{"discard", true}});
  CHECK(agent.result(18).is_object());
  REQUIRE(waitUntil([&] { return !readInstanceFile(sandbox.instance(), sandbox.instancesDir()); }));
  agent.run(19, "track.add", {{"name", "Pad"}});
  CHECK(agent.result(19).contains("id"));
}

TEST_CASE("songs of one repository are saved as versions at the same time", "[e2e]") {
  const Sandbox sandbox;
  setEnvironment("MAXDAW_AUDIO", "off");
  const std::vector<std::string> songs = {"one", "two", "three"};
  for (const auto& song : songs)
    REQUIRE(sandbox.runOn(song, {"project.new", "--name", song, "--dir", files::toUtf8(sandbox.root() / "songs" / song)}).exitCode == 0);
  const std::filesystem::path repository = sandbox.root() / "songs";
  juce::ChildProcess git;
  if (!git.start(juce::String::fromUTF8(("git init --quiet \"" + files::toUtf8(repository) + "\"").c_str())) || !git.waitForProcessToFinish(20000))
    SKIP("git is not installed");

  std::vector<CliResult> saved(songs.size());
  std::vector<std::thread> agents;
  for (std::size_t i = 0; i < songs.size(); ++i)
    agents.emplace_back([&, i] { saved[i] = sandbox.runOn(songs[i], {"version.save", "--message", songs[i]}); });
  for (auto& agent : agents) agent.join();
  for (std::size_t i = 0; i < songs.size(); ++i) {
    INFO(songs[i] << ": " << saved[i].output);
    REQUIRE(saved[i].exitCode == 0);
    const json versions = sandbox.runOn(songs[i], {"version.list"}).parsed()["versions"];
    REQUIRE(versions.size() == 1);
    CHECK(versions[0]["commit"] == saved[i].parsed()["commit"]);
  }
}

TEST_CASE("an MCP client that goes to another MaxDaw during a render waits for it", "[e2e][mcp]") {
  const Sandbox sandbox;
  writeLongSong(sandbox);
  REQUIRE(sandbox.runOn("other", {"project.new", "--name", "Other"}).exitCode == 0);
  const auto isRendering = [&] { return sandbox.ok({"render.status"}).at("active").get<bool>(); };

  McpSession client(sandbox, "composer");
  client.call(10, "maxdaw_render", {{"file", files::toUtf8(sandbox.root() / "a.wav")}});
  REQUIRE(waitUntil(isRendering));
  client.runIn(11, sandbox.instance(), "render.status");
  CHECK(client.result(11).at("active") == true);
  client.runIn(12, "other", "track.add", {{"name", "There"}});
  client.run(13, "render.status");  // of the other one, so in its turn
  CHECK_FALSE(client.answer(12, 0.5).has_value());
  CHECK_FALSE(client.answer(13, 0.1).has_value());
  CHECK(isRendering());

  // Its own render is still the one it can take back.
  client.run(14, "render.cancel");
  CHECK(client.result(14).at("cancelling") == true);
  CHECK(client.result(10).at("error").at("code") == "E_CANCELLED");
  CHECK_THAT(client.note(12), ContainsSubstring("Now working in the MaxDaw other"));
  CHECK(client.result(13).at("active") == false);
  CHECK(sandbox.runOn("other", {"track.list"}).parsed().dump().find("There") != std::string::npos);

  // The next one is followed and stopped where it runs.
  client.run(15, "comment.wait", {{"timeoutSec", 1}, {"since", 0}});
  client.runIn(16, sandbox.instance(), "render",
               {{"file", files::toUtf8(sandbox.root() / "b.wav")}});
  REQUIRE(waitUntil(isRendering));
  client.run(17, "render.status");
  CHECK(client.result(17).at("active") == true);
  client.run(18, "render.cancel");
  CHECK(client.result(16).at("error").at("code") == "E_CANCELLED");
}

TEST_CASE("a host ends while it analyses", "[e2e]") {
  const Sandbox sandbox;
  writeLongSong(sandbox);
  McpSession client(sandbox, "composer");
  client.send({{"id", 10},
               {"method", "tools/call"},
               {"params",
                {{"name", "maxdaw_run"},
                 {"arguments", {{"command", "analyze"}, {"params", {{"track", "t1"}}}}},
                 {"_meta", {{"progressToken", "p"}}}}}});
  REQUIRE(client.progress(0.01));
  const auto asked = std::chrono::steady_clock::now();
  const CliResult stopped = sandbox.run({"host", "stop", "--discard"}, true);
  INFO(stopped.output);
  CHECK(stopped.exitCode == 0);
  CHECK(std::chrono::duration<double>(std::chrono::steady_clock::now() - asked).count() < 5.0);
  CHECK(client.result(10).at("error").at("code") == "E_CANCELLED");
}

#endif
