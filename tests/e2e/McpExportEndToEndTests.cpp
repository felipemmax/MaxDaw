// End-to-end: `maxdaw mcp` while one of its tool calls takes long. A render can take
// minutes, and the project is locked meanwhile, so its client must be able to ask how far
// it is and to stop it: that one, and nobody else's.

#include <catch2/catch_test_macros.hpp>

#include "Sandbox.h"

#if defined(_WIN32)

#include "McpSession.h"

using namespace maxdaw;
using namespace maxdaw::test;

TEST_CASE("an MCP client can follow and cancel its own render while it runs", "[e2e][mcp]") {
  const Sandbox sandbox;
  writeLongSong(sandbox);
  const auto file = [&](const char* name) { return files::toUtf8(sandbox.root() / name); };
  const auto status = [&] { return sandbox.ok({"render.status"}); };
  const auto isRunning = [&] { return status().at("active").get<bool>(); };

  McpSession client(sandbox, "composer");
  client.call(10, "maxdaw_render", {{"file", file("a.wav")}});
  REQUIRE(waitUntil(isRunning));

  // Answered while the render runs, which keeps its own answer back.
  client.send({{"id", 11}, {"method", "ping"}});
  client.run(12, "render.status");
  client.run(13, "track.list");
  REQUIRE(client.answer(11).has_value());
  CHECK(client.result(12).at("active") == true);
  CHECK(client.result(12).at("by") == "composer");
  CHECK_FALSE(client.answer(13, 0.3).has_value());  // everything else keeps its turn
  client.run(14, "render.cancel");
  CHECK(client.result(14).at("cancelling") == true);
  CHECK(client.result(10).at("error").at("code") == "E_CANCELLED");
  CHECK(client.answer(13).has_value());

  // A client that has given up on the call says so. No answer is due then.
  client.call(20, "maxdaw_run", {{"command", "render"}, {"params", {{"file", file("b.wav")}}}});
  REQUIRE(waitUntil(isRunning));
  client.cancel(20);
  REQUIRE(waitUntil([&] { return !isRunning(); }));
  CHECK(status().at("outcome") == "cancelled");
  client.run(21, "track.list");
  CHECK(client.answer(21).has_value());
  CHECK_FALSE(client.answer(20, 0.1).has_value());

  // Given up on before the host has even heard of it.
  const auto last = status().at("id");
  client.call(30, "maxdaw_render", {{"file", file("c.wav")}});
  client.cancel(30);
  client.run(31, "render.status");
  REQUIRE(client.answer(31).has_value());
  REQUIRE(waitUntil([&] { return !isRunning(); }));
  client.run(32, "track.list");
  REQUIRE(client.answer(32).has_value());
  CHECK((status().at("id") == last || status().at("outcome") == "cancelled"));
  CHECK_FALSE(client.answer(30, 0.1).has_value());

  for (const char* name : {"a.wav", "b.wav", "c.wav"})
    CHECK_FALSE(std::filesystem::exists(sandbox.root() / name));
}

TEST_CASE("an MCP client that gives up leaves the export of another one alone", "[e2e][mcp]") {
  const Sandbox sandbox;
  writeLongSong(sandbox);
  const auto file = [&](const char* name) { return files::toUtf8(sandbox.root() / name); };
  const auto status = [&] { return sandbox.ok({"render.status"}); };

  // Two of the same name, as two sessions of one agent are.
  McpSession first(sandbox, "claude-code");
  McpSession second(sandbox, "claude-code");
  first.call(10, "maxdaw_render", {{"file", file("a.wav")}});
  REQUIRE(waitUntil([&] { return status().at("active").get<bool>(); }));
  second.call(10, "maxdaw_render", {{"file", file("b.wav")}});
  REQUIRE(waitUntil([&] { return status().contains("waiting"); }));

  SECTION("by a notification") {
    second.cancel(10);
  }
  SECTION("by render.cancel without saying which") {
    second.run(11, "render.cancel");
    CHECK(second.result(11).at("id") == 2);
    CHECK(second.result(10).at("error").at("code") == "E_CANCELLED");
  }
  REQUIRE(waitUntil([&] { return !status().contains("waiting"); }));
  const json running = status();
  CHECK(running.at("active") == true);
  CHECK(running.at("id") == 1);
  CHECK(running.at("message") != "cancelling");
  first.cancel(10);
  CHECK(waitUntil([&] { return !status().at("active").get<bool>(); }));
}

TEST_CASE("an MCP client can take a render back before the host has heard of it", "[e2e][mcp]") {
  const Sandbox sandbox;
  writeLongSong(sandbox);
  const auto file = [&](const char* name) { return files::toUtf8(sandbox.root() / name); };
  const auto status = [&] { return sandbox.ok({"render.status"}); };

  McpSession composer(sandbox, "composer");
  composer.call(10, "maxdaw_render", {{"file", file("composer.wav")}});
  REQUIRE(waitUntil([&] { return status().at("active").get<bool>(); }));

  McpSession other(sandbox, "claude-code");
  SECTION("with the first messages of the session") {
    other.call(10, "maxdaw_render", {{"file", file("other.wav")}});
    other.run(11, "render.cancel");
  }
  SECTION("while the server is busy with something else") {
    other.run(9, "comment.wait",
              {{"since", sandbox.ok({"comment.wait"}).at("cursor")}, {"timeoutSec", 2}});
    other.run(10, "render", {{"file", file("other.wav")}, {"ref", "mine"}});
    other.run(11, "render.cancel", {{"ref", "mine"}});
  }
  CHECK(other.result(11).at("cancelling") == true);
  CHECK(other.result(11).value("by", "claude-code") == "claude-code");
  CHECK(other.result(10).at("error").at("code") == "E_CANCELLED");
  const json running = status();
  CHECK(running.at("active") == true);
  CHECK(running.at("by") == "composer");
  CHECK(running.at("message") != "cancelling");
  CHECK_FALSE(running.contains("waiting"));

  // The next one is not taken back with it.
  other.call(12, "maxdaw_render", {{"file", file("other.wav")}});
  REQUIRE(waitUntil([&] { return status().contains("waiting"); }));
  other.run(13, "render.cancel");
  CHECK(other.result(12).at("error").at("code") == "E_CANCELLED");
  composer.run(11, "render.cancel");
  CHECK(composer.result(10).at("error").at("code") == "E_CANCELLED");
}

#endif
