#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

#include <catch2/catch_approx.hpp>

#include <catch2/matchers/catch_matchers_string.hpp>
#include <juce_core/juce_core.h>

#include "LiveTestSupport.h"
#include "TestSupport.h"
#include "core/Version.h"
#include "core/commands/Schema.h"
#include "core/rpc/InstanceDiscovery.h"
#include "core/rpc/Protocol.h"
#include "core/rpc/RpcClient.h"
#include "core/rpc/RpcServer.h"
#include "core/util/AppPaths.h"

using namespace maxdaw;
using namespace maxdaw::test;
using Catch::Matchers::ContainsSubstring;

namespace {

const char* const kToken = "test-token-0123456789";

// Core commands + an echo command, served over a real socket. Commands run on the
// server's connection thread (null dispatcher) while the test thread only waits.
struct RpcFixture : CoreFixture {
  std::atomic<int> dispatched{0};
  std::unique_ptr<RpcServer> server;
  ProgressSink keptSink;  // test.progress with keep=true leaves its sink here

  explicit RpcFixture(bool countingDispatcher = false) {
    CommandSpec echo;
    echo.name = "test.echo";
    echo.summary = "Return the payload";
    echo.params = schema::object({schema::any("payload", "Anything")});
    registry.add(std::move(echo), [](CommandContext&, const json& params) { return params; });

    CommandSpec worker;
    worker.name = "test.worker";
    worker.summary = "A worker-thread command";
    worker.thread = CommandThread::Worker;
    registry.add(std::move(worker), [](CommandContext&, const json&) { return json{{"ok", true}}; });

    // Reports steps+1 progress values (0, 1/steps, ..., 1), pausing between them.
    CommandSpec progress;
    progress.name = "test.progress";
    progress.summary = "A worker command that reports progress";
    progress.thread = CommandThread::Worker;
    progress.params = schema::object({schema::integer("steps", "Steps").min(1).def(3),
                                      schema::integer("pauseMs", "Pause between steps").min(0).def(0),
                                      schema::boolean("keep", "Keep the progress sink after returning").def(false)});
    registry.add(std::move(progress), [this](CommandContext& call, const json& params) {
      const int steps = params.at("steps").get<int>();
      call.progress(-1.0, "step 0");  // clamped to 0
      for (int i = 1; i <= steps; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(params.at("pauseMs").get<int>()));
        call.progress(static_cast<double>(i) / steps, "step " + std::to_string(i) + " ção");
      }
      if (params.at("keep").get<bool>()) keptSink = call.progressSink();
      return json{{"steps", steps}};
    });

    Session::MainThreadDispatcher dispatch;
    if (countingDispatcher)
      dispatch = [this](const std::function<void()>& job) {
        ++dispatched;
        job();
      };
    server = std::make_unique<RpcServer>(kToken, makeCommandHandler(registry, context, dispatch));
    server->start();
  }
};

}  // namespace

TEST_CASE("RPC round-trip: commands, errors, batch", "[rpc]") {
  RpcFixture f;
  REQUIRE(f.server->isRunning());
  REQUIRE(f.server->port() > 0);

  RpcClient client;
  CHECK_FALSE(client.isConnected());
  client.connect(f.server->port(), kToken);
  REQUIRE(client.isConnected());

  CHECK(client.call("version") == json{{"version", kVersion}, {"projectFormat", 1}});
  CHECK(client.call("track.add", {{"name", "Piano"}}) == json{{"id", "t1"}, {"index", 0}, {"name", "Piano"}});
  CHECK(f.project().tracks.size() == 1);

  SECTION("command errors arrive with code, message and hint intact") {
    const auto error = expectError([&] { client.call("track.set", {{"id", "t9"}, {"mute", true}}); });
    CHECK(error.code == errc::notFound);
    CHECK_THAT(error.what(), ContainsSubstring("No track with id 't9'"));
    CHECK_THAT(error.hint, ContainsSubstring("Valid track ids: t1"));

    const auto unknown = expectError([&] { client.call("trak.add"); });
    CHECK(unknown.code == errc::notFound);
    CHECK_THAT(unknown.hint, ContainsSubstring("Did you mean 'track.add'?"));

    // The connection survives errors.
    CHECK(client.call("track.list")["tracks"].size() == 1);
  }
  SECTION("batch over RPC is atomic and one undo step") {
    const json results = client.call("batch", {{"commands", json::array({{{"cmd", "track.add"}, {"params", {{"name", "A"}}}},
                                                                         {{"cmd", "track.add"}, {"params", {{"name", "B"}}}}})}});
    CHECK(results.size() == 2);
    CHECK(f.project().tracks.size() == 3);
    CHECK(f.session.undoLabels().size() == 2);

    const auto error = expectError([&] {
      client.call("batch", {{"commands", json::array({{{"cmd", "track.add"}}, {{"cmd", "track.remove"}, {"params", {{"id", "t99"}}}}})}});
    });
    CHECK(error.code == errc::notFound);
    CHECK_THAT(error.what(), ContainsSubstring("batch command #2 failed"));
    CHECK(f.project().tracks.size() == 3);

    const json partial = client.call(
        "batch", {{"atomic", false}, {"commands", json::array({{{"cmd", "track.add"}}, {{"cmd", "track.remove"}, {"params", {{"id", "t99"}}}}})}});
    CHECK(partial[1]["error"]["code"] == errc::notFound);
    CHECK(f.project().tracks.size() == 4);
  }
  SECTION("messages of several megabytes pass through unharmed") {
    std::string big(5 * 1024 * 1024, 'x');
    for (std::size_t i = 0; i < big.size(); i += 997) big[i] = static_cast<char>('a' + (i % 26));
    const json reply = client.call("test.echo", {{"payload", big}});
    REQUIRE(reply["payload"].is_string());
    CHECK(reply["payload"].get_ref<const std::string&>() == big);
    CHECK(client.call("test.echo", {{"payload", {{"näme", "ção ♪"}, {"n", {1, 2.5, nullptr}}}}})["payload"]["näme"] == "ção ♪");
  }
  SECTION("several clients at once") {
    RpcClient second;
    second.connect(f.server->port(), kToken);
    CHECK(second.call("track.list")["tracks"].size() == 1);
    CHECK(client.call("track.list")["tracks"].size() == 1);
    second.close();
    CHECK(client.call("version")["version"] == kVersion);
  }
  SECTION("a call that outlives its timeout is E_TIMEOUT, not a lost host") {
    const auto error = expectError([&] { client.call("test.progress", {{"steps", 2}, {"pauseMs", 300}}, 100); });
    CHECK(error.code == errc::timeout);
    CHECK_THAT(error.hint, ContainsSubstring("may still finish"));
    CHECK_FALSE(client.isConnected());  // a late reply must not be taken for the next call's
    client.connect(f.server->port(), kToken);
    CHECK(client.call("version")["version"] == kVersion);
  }
  SECTION("stopping the server drops clients cleanly") {
    f.server->stop();
    CHECK_FALSE(f.server->isRunning());
    const auto error = expectError([&] { client.call("version"); });
    CHECK(error.code == errc::connection);
    CHECK_FALSE(client.isConnected());
    f.server->stop();  // idempotent
  }
}

TEST_CASE("RPC refuses clients without the right token", "[rpc]") {
  RpcFixture f;

  SECTION("wrong token") {
    RpcClient client;
    const auto error = expectError([&] { client.connect(f.server->port(), "wrong-token"); });
    CHECK(error.code == errc::unauthorized);
    CHECK_FALSE(client.connectRefused());
    CHECK_FALSE(client.isConnected());
  }
  SECTION("a command before auth is rejected and the connection is closed") {
    juce::StreamingSocket socket;
    REQUIRE(socket.connect("127.0.0.1", f.server->port(), 2000));
    const std::string request = rpc::encode(rpc::makeRequest(1, "track.add", json::object())) + "\n";
    REQUIRE(socket.write(request.data(), static_cast<int>(request.size())) == static_cast<int>(request.size()));

    std::string received;
    char chunk[4096];
    while (socket.waitUntilReady(true, 2000) == 1) {
      const int n = socket.read(chunk, sizeof(chunk), false);
      if (n <= 0) break;  // server closed the connection
      received.append(chunk, static_cast<std::size_t>(n));
    }
    const json response = json::parse(received);
    CHECK(response["id"] == 1);
    CHECK(response["error"]["code"] == rpc::kUnauthorized);
    CHECK(response["error"]["data"]["code"] == errc::unauthorized);
    CHECK(f.project().tracks.empty());
  }
  SECTION("nothing listening") {
    const int port = f.server->port();
    f.server->stop();
    RpcClient client;
    CHECK(expectError([&] { client.connect(port, kToken, 500); }).code == errc::connection);
    CHECK(client.connectRefused());
    CHECK(expectError([&] { client.call("version"); }).code == errc::connection);
  }
}

TEST_CASE("RPC protocol edge cases", "[rpc]") {
  RpcFixture f;
  juce::StreamingSocket socket;
  REQUIRE(socket.connect("127.0.0.1", f.server->port(), 2000));

  const auto send = [&](const std::string& line) {
    const std::string data = line + "\n";
    REQUIRE(socket.write(data.data(), static_cast<int>(data.size())) == static_cast<int>(data.size()));
  };
  std::string buffer;
  const auto receive = [&]() -> json {
    char chunk[4096];
    for (;;) {
      const auto newline = buffer.find('\n');
      if (newline != std::string::npos) {
        const std::string line = buffer.substr(0, newline);
        buffer.erase(0, newline + 1);
        return json::parse(line);
      }
      REQUIRE(socket.waitUntilReady(true, 5000) == 1);
      const int n = socket.read(chunk, sizeof(chunk), false);
      REQUIRE(n > 0);
      buffer.append(chunk, static_cast<std::size_t>(n));
    }
  };

  send(R"({"jsonrpc":"2.0","id":0,"method":"auth","params":{"token":"test-token-0123456789"}})");
  CHECK(receive()["result"]["ok"] == true);

  // Two requests in one packet, string ids, CRLF line ends.
  const std::string two = "{\"jsonrpc\":\"2.0\",\"id\":\"a\",\"method\":\"track.add\"}\r\n"
                          "{\"jsonrpc\":\"2.0\",\"id\":\"b\",\"method\":\"track.list\",\"params\":null}";
  send(two);
  CHECK(receive() == json{{"jsonrpc", "2.0"}, {"id", "a"}, {"result", {{"id", "t1"}, {"index", 0}, {"name", "Track 1"}}}});
  const json listed = receive();
  CHECK(listed["id"] == "b");
  CHECK(listed["result"]["tracks"].size() == 1);

  // A notification (no id) runs but gets no response.
  send(R"({"jsonrpc":"2.0","method":"track.add","params":{"name":"Silent"}})");
  send(R"({"jsonrpc":"2.0","id":7,"method":"track.list"})");
  const json afterNotification = receive();
  CHECK(afterNotification["id"] == 7);
  CHECK(afterNotification["result"]["tracks"].size() == 2);

  send("this is not json");
  const json parseError = receive();
  CHECK(parseError["error"]["code"] == rpc::kParseError);
  CHECK(parseError["id"].is_null());

  send(R"({"jsonrpc":"2.0","id":8})");
  CHECK(receive()["error"]["code"] == rpc::kInvalidRequest);

  send(R"({"jsonrpc":"2.0","id":9,"method":"track.set","params":{"id":"t1","pan":9}})");
  const json failed = receive();
  CHECK(failed["error"]["code"] == rpc::kCommandFailed);
  CHECK(failed["error"]["data"]["code"] == errc::invalid);
  CHECK_FALSE(failed["error"]["data"]["hint"].get<std::string>().empty());
}

namespace {

// A raw connection for the hostile-client tests: writes bytes, then reads until the
// server closes the connection or `waitMs` passes without data.
struct RawConnection {
  juce::StreamingSocket socket;
  explicit RawConnection(int port) { REQUIRE(socket.connect("127.0.0.1", port, 2000)); }

  bool write(const std::string& data) {
    std::size_t sent = 0;
    while (sent < data.size()) {
      const int n = socket.write(data.data() + sent, static_cast<int>(std::min<std::size_t>(data.size() - sent, 65536)));
      if (n <= 0) return false;
      sent += static_cast<std::size_t>(n);
    }
    return true;
  }
  // {what arrived, whether the server closed the connection}
  std::pair<std::string, bool> readUntilClosed(int waitMs = 3000) {
    std::string received;
    char chunk[4096];
    for (;;) {
      const int ready = socket.waitUntilReady(true, waitMs);
      if (ready != 1) return {received, ready < 0};
      const int n = socket.read(chunk, sizeof(chunk), false);
      if (n <= 0) return {received, true};
      received.append(chunk, static_cast<std::size_t>(n));
    }
  }
};

}  // namespace

TEST_CASE("RPC survives hostile clients", "[rpc][security]") {
  RpcFixture f;
  RpcServer::Limits limits;
  limits.authTimeout = std::chrono::milliseconds(400);
  limits.maxConnections = 3;
  f.server = std::make_unique<RpcServer>(kToken, makeCommandHandler(f.registry, f.context, {}));
  f.server->setLimits(limits);
  f.server->start();
  const int port = f.server->port();
  const auto healthy = [&] {
    RpcClient client;
    client.connect(port, kToken);
    return client.call("version")["version"] == kVersion;
  };

  SECTION("a deeply nested id before auth is refused without echoing it") {
    RawConnection raw(port);
    // 30000 levels: within the pre-auth line limit, and deep enough that copying or
    // printing it recursively would overflow a connection thread's stack.
    const std::string id = std::string(30000, '[') + std::string(30000, ']');
    REQUIRE(raw.write("{\"jsonrpc\":\"2.0\",\"id\":" + id + ",\"method\":\"auth\",\"params\":{\"token\":\"x\"}}\n"));
    const auto [received, closed] = raw.readUntilClosed();
    CHECK(closed);
    const json response = json::parse(received.substr(0, received.find('\n')));
    CHECK(response["id"].is_null());
    CHECK(response["error"]["code"] == rpc::kInvalidRequest);
    CHECK(healthy());
  }
  SECTION("an id that is not a string, number or null is not echoed") {
    RawConnection raw(port);
    REQUIRE(raw.write("{\"jsonrpc\":\"2.0\",\"id\":{\"a\":[1]},\"method\":\"auth\",\"params\":{\"token\":\"" +
                      std::string(kToken) + "\"}}\n"));
    const auto [received, closed] = raw.readUntilClosed();
    CHECK(closed);
    const json response = json::parse(received.substr(0, received.find('\n')));
    CHECK(response["id"].is_null());
    CHECK(response["error"]["code"] == rpc::kInvalidRequest);
  }
  SECTION("deep params after auth are refused and the connection stays usable") {
    RawConnection raw(port);
    REQUIRE(raw.write("{\"jsonrpc\":\"2.0\",\"id\":0,\"method\":\"auth\",\"params\":{\"token\":\"" + std::string(kToken) +
                      "\"}}\n"));
    REQUIRE(raw.write("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"test.echo\",\"params\":{\"payload\":" +
                      std::string(5000, '[') + std::string(5000, ']') + "}}\n"));
    REQUIRE(raw.write("{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"version\"}\n"));
    const auto [received, closed] = raw.readUntilClosed(500);
    CHECK_FALSE(closed);
    CHECK_THAT(received, ContainsSubstring("nested more than 64 levels"));
    CHECK_THAT(received, ContainsSubstring("\"id\":2"));
  }
  SECTION("a long line before auth closes the connection instead of filling memory") {
    RawConnection raw(port);
    raw.write(std::string(200 * 1024, ' '));
    const auto [received, closed] = raw.readUntilClosed();
    CHECK(closed);
    CHECK(received.empty());
    CHECK(healthy());
  }
  SECTION("a connection that never authenticates is closed after the deadline") {
    RawConnection raw(port);
    const auto started = std::chrono::steady_clock::now();
    const auto [received, closed] = raw.readUntilClosed(5000);
    CHECK(closed);
    CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds(3));
  }
  SECTION("connections beyond the cap are closed at once; freed places are reused") {
    std::vector<std::unique_ptr<RpcClient>> clients;
    for (int i = 0; i < 3; ++i) {
      clients.push_back(std::make_unique<RpcClient>());
      clients.back()->connect(port, kToken);
    }
    RawConnection extra(port);
    CHECK(extra.readUntilClosed(1000).second);
    clients.pop_back();
    std::this_thread::sleep_for(std::chrono::milliseconds(400));  // the server notices and frees the place
    CHECK(healthy());
    CHECK(clients.front()->call("version")["version"] == kVersion);
  }
}

TEST_CASE("long-running commands report progress on the caller's connection", "[rpc][progress]") {
  RpcFixture f;
  RpcClient client;
  client.connect(f.server->port(), kToken);

  SECTION("the client hands each notification to its callback, in order, before the result") {
    std::vector<std::pair<double, std::string>> seen;
    const json result = client.call("test.progress", {{"steps", 3}, {"pauseMs", 120}}, 0,
                                    [&](double fraction, const std::string& message) { seen.emplace_back(fraction, message); });
    CHECK(result["steps"] == 3);
    REQUIRE(seen.size() == 4);
    CHECK(seen.front().first == 0.0);
    CHECK(seen.front().second == "step 0");
    CHECK(seen[1].first == Catch::Approx(0.333));
    CHECK(seen.back().first == 1.0);
    CHECK(seen.back().second == "step 3 ção");  // UTF-8 intact
    for (std::size_t i = 1; i < seen.size(); ++i) CHECK(seen[i].first >= seen[i - 1].first);
  }
  SECTION("a flood of reports is thinned out, but the first and the final one always arrive") {
    std::vector<double> seen;
    client.call("test.progress", {{"steps", 2000}}, 0, [&](double fraction, const std::string&) { seen.push_back(fraction); });
    REQUIRE(seen.size() >= 2);
    CHECK(seen.size() < 50);
    CHECK(seen.front() == 0.0);
    CHECK(seen.back() == 1.0);
  }
  SECTION("a client that does not listen gets just the result") {
    CHECK(client.call("test.progress", {{"steps", 3}, {"pauseMs", 110}})["steps"] == 3);
    CHECK(client.call("version")["version"] == kVersion);
  }
  SECTION("a callback that throws does not lose the result") {
    const json result = client.call("test.progress", {{"steps", 2}, {"pauseMs", 110}}, 0,
                                    [](double, const std::string&) { throw std::runtime_error("display broke"); });
    CHECK(result["steps"] == 2);
  }
}

TEST_CASE("a client can give up while it waits for an answer", "[rpc]") {
  RpcFixture f;
  RpcClient client;
  std::atomic<bool> unwanted = false;
  client.giveUpWhen([&] { return unwanted.load(); });
  client.connect(f.server->port(), kToken);
  CHECK(client.call("track.list").contains("tracks"));

  std::thread later([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    unwanted = true;
  });
  const auto began = std::chrono::steady_clock::now();
  const auto error = expectError([&] { client.call("test.progress", {{"steps", 2}, {"pauseMs", 1500}}); });
  later.join();
  CHECK(error.code == errc::connection);
  CHECK(std::chrono::steady_clock::now() - began < std::chrono::seconds(2));
  CHECK_FALSE(client.isConnected());
  // The next connection is as good as new.
  unwanted = false;
  client.connect(f.server->port(), kToken);
  CHECK(client.call("track.list").contains("tracks"));
}

TEST_CASE("progress notifications on the wire", "[rpc][progress]") {
  RpcFixture f;
  juce::StreamingSocket socket;
  REQUIRE(socket.connect("127.0.0.1", f.server->port(), 2000));
  const auto send = [&](const std::string& line) {
    const std::string data = line + "\n";
    REQUIRE(socket.write(data.data(), static_cast<int>(data.size())) == static_cast<int>(data.size()));
  };
  std::string buffer;
  const auto receive = [&]() -> json {
    char chunk[4096];
    for (;;) {
      const auto newline = buffer.find('\n');
      if (newline != std::string::npos) {
        const std::string line = buffer.substr(0, newline);
        buffer.erase(0, newline + 1);
        return json::parse(line);
      }
      REQUIRE(socket.waitUntilReady(true, 5000) == 1);
      const int n = socket.read(chunk, sizeof(chunk), false);
      REQUIRE(n > 0);
      buffer.append(chunk, static_cast<std::size_t>(n));
    }
  };
  send(R"({"jsonrpc":"2.0","id":0,"method":"auth","params":{"token":"test-token-0123456789"}})");
  CHECK(receive()["result"]["ok"] == true);

  // Notifications carry the request id in params and no id of their own.
  send(R"({"jsonrpc":"2.0","id":"r1","method":"test.progress","params":{"steps":2,"pauseMs":120}})");
  std::vector<json> notifications;
  json line = receive();
  while (!line.contains("id")) {
    notifications.push_back(line);
    line = receive();
  }
  CHECK(line["id"] == "r1");
  CHECK(line["result"]["steps"] == 2);
  REQUIRE(notifications.size() == 3);
  for (const auto& notification : notifications) {
    CHECK(notification["jsonrpc"] == "2.0");
    CHECK(notification["method"] == rpc::kProgressMethod);
    CHECK(notification["params"]["id"] == "r1");
    CHECK(notification["params"]["message"].is_string());
  }
  CHECK(notifications[1]["params"]["fraction"] == 0.5);
  CHECK(notifications[2]["params"]["fraction"] == 1.0);

  // A request without an id (a notification) has nobody to report to.
  send(R"({"jsonrpc":"2.0","method":"test.progress","params":{"steps":2,"pauseMs":120}})");
  send(R"({"jsonrpc":"2.0","id":5,"method":"version"})");
  const json afterNotification = receive();
  CHECK(afterNotification["id"] == 5);

  // A sink kept beyond its request sends nothing once the response is out.
  send(R"({"jsonrpc":"2.0","id":6,"method":"test.progress","params":{"steps":1,"keep":true}})");
  line = receive();
  while (!line.contains("id")) line = receive();
  CHECK(line["id"] == 6);
  REQUIRE(f.keptSink);
  f.keptSink(0.5, "late");
  send(R"({"jsonrpc":"2.0","id":7,"method":"version"})");
  CHECK(receive()["id"] == 7);
}

TEST_CASE("the command handler marshals through the dispatcher, except worker commands", "[rpc]") {
  RpcFixture f(/*countingDispatcher=*/true);
  RpcClient client;
  client.connect(f.server->port(), kToken);

  client.call("track.add");
  client.call("track.list");
  CHECK(f.dispatched == 2);
  client.call("test.worker");
  CHECK(f.dispatched == 2);
  // Errors cross the dispatcher boundary as CommandError.
  CHECK(expectError([&] { client.call("track.remove", {{"id", "t5"}}); }).code == errc::notFound);
  CHECK(f.dispatched == 3);
  CHECK(expectError([&] { client.call("no.such"); }).code == errc::notFound);
}

TEST_CASE("tokens are random", "[rpc]") {
  const std::string a = RpcServer::generateToken();
  const std::string b = RpcServer::generateToken();
  CHECK(a.size() == 32);
  CHECK(a != b);
  CHECK(a.find_first_not_of("0123456789abcdef") == std::string::npos);
}

TEST_CASE("a relative MAXDAW_DATA_DIR is pinned to an absolute path for child processes", "[rpc][discovery]") {
  const auto setData = [](const std::string& value) {
#if defined(_WIN32)
    _putenv_s("MAXDAW_DATA_DIR", value.c_str());
#else
    setenv("MAXDAW_DATA_DIR", value.c_str(), 1);
#endif
  };
  const std::string before = environmentVariable("MAXDAW_DATA_DIR");
  setData("relative-dados");
  const auto expected = (std::filesystem::current_path() / "relative-dados").lexically_normal();
  CHECK(appDataDirectory() == expected);
  CHECK(instancesDirectory() == expected / "instances");
  exportAbsoluteDirectories();
  CHECK(files::fromUtf8(environmentVariable("MAXDAW_DATA_DIR")) == expected);
  setData(before);

  // The live folder too: a host works in its data directory, not where its client was.
  const ScopedVariable live("MAXDAW_LIVE_DIR", "ao-vivo");
  exportAbsoluteDirectories();
  CHECK(files::fromUtf8(environmentVariable("MAXDAW_LIVE_DIR")) == (std::filesystem::current_path() / "ao-vivo").lexically_normal());
}

TEST_CASE("instance discovery files", "[rpc][discovery]") {
  TempDir temp;
  const auto dir = temp.path() / "instances";

  CHECK_FALSE(readInstanceFile("default", dir));
  CHECK(listInstances(dir).empty());

  InstanceInfo info;
  info.name = "default";
  info.pid = currentProcessId();
  info.port = 54321;
  info.token = "secret";
  info.version = kVersion;
  writeInstanceFile(info, dir);

  const json onDisk = json::parse(files::readText(dir / "default.json"));
  CHECK(onDisk == json{{"pid", info.pid}, {"port", 54321}, {"token", "secret"}, {"version", kVersion}});

  const auto read = readInstanceFile("default", dir);
  REQUIRE(read);
  CHECK(read->name == "default");
  CHECK(read->pid == info.pid);
  CHECK(read->port == 54321);
  CHECK(read->token == "secret");
  CHECK(read->version == kVersion);

  SECTION("a dead pid means not running; readers never delete the file") {
    info.name = "crashed";
    info.pid = 0x7FFFFFF0;  // no such process
    writeInstanceFile(info, dir);
    CHECK_FALSE(readInstanceFile("crashed", dir));
    // A new host may be replacing the file at this very moment: reading must not remove it.
    CHECK(std::filesystem::exists(dir / "crashed.json"));
  }
  SECTION("a recycled pid is told apart by the process start time") {
    const long long started = processStartTime(currentProcessId());
    REQUIRE(started != 0);
    CHECK(processStartTime(0x7FFFFFF0) == 0);
    CHECK(isSameProcess(currentProcessId(), started));
    CHECK(isSameProcess(currentProcessId(), 0));  // unknown start time: the pid check alone
    CHECK_FALSE(isSameProcess(currentProcessId(), started - 12345));
    CHECK_FALSE(isSameProcess(0x7FFFFFF0, started));

    info.name = "mine";
    info.startedAt = started;
    writeInstanceFile(info, dir);
    CHECK(json::parse(files::readText(dir / "mine.json"))["startedAt"] == started);
    REQUIRE(readInstanceFile("mine", dir));
    CHECK(readInstanceFile("mine", dir)->startedAt == started);

    // Same pid, alive, but started at another time: some other program now has the
    // pid the crashed host used to have.
    info.name = "recycled";
    info.startedAt = started - 12345;
    writeInstanceFile(info, dir);
    CHECK_FALSE(readInstanceFile("recycled", dir));
    const auto instances = listInstances(dir);
    CHECK(std::none_of(instances.begin(), instances.end(), [](const InstanceInfo& i) { return i.name == "recycled"; }));
  }
  SECTION("a host that is still starting says so; a dead one does not count") {
    CHECK_FALSE(startingHost("default", dir));
    writeStartingMarker("default", dir);
    CHECK(startingHost("default", dir) == currentProcessId());
    const auto instances = listInstances(dir);  // the marker is not an instance
    CHECK(instances.size() == 1);
    removeStartingMarker("default", dir);
    CHECK_FALSE(startingHost("default", dir));
    CHECK_FALSE(std::filesystem::exists(dir / "default.starting"));

    files::writeTextAtomic(dir / "gone.starting", R"({"pid":2147483632,"startedAt":1})");
    CHECK_FALSE(startingHost("gone", dir));
    CHECK(instanceLockName("a", dir) != instanceLockName("b", dir));
    CHECK(instanceLockName("a", dir) != instanceLockName("a", temp.path()));
  }
  SECTION("the marker goes also when a client is just reading it") {
    writeStartingMarker("default", dir);
    auto reader = std::make_unique<std::ifstream>(dir / "default.starting");
    REQUIRE(reader->is_open());
    std::thread client([&] {
      std::this_thread::sleep_for(std::chrono::milliseconds(40));
      reader.reset();
    });
    removeStartingMarker("default", dir);
    client.join();
    CHECK_FALSE(std::filesystem::exists(dir / "default.starting"));
  }
  SECTION("a client removes a stale file only if it is still the one it saw") {
    InstanceInfo seen = info;
    seen.name = "stale";
    seen.token = "old-token";
    writeInstanceFile(seen, dir);

    // Meanwhile a new host took over and rewrote the file.
    InstanceInfo fresh = seen;
    fresh.token = "new-token";
    writeInstanceFile(fresh, dir);
    removeInstanceFileIfMatches(seen, dir);
    REQUIRE(readInstanceFile("stale", dir));
    CHECK(readInstanceFile("stale", dir)->token == "new-token");

    removeInstanceFileIfMatches(fresh, dir);
    CHECK_FALSE(std::filesystem::exists(dir / "stale.json"));
    removeInstanceFileIfMatches(fresh, dir);  // already gone: no error
  }
  SECTION("listing skips stale and foreign files") {
    info.name = "second";
    writeInstanceFile(info, dir);
    info.name = "dead";
    info.pid = 0x7FFFFFF0;
    writeInstanceFile(info, dir);
    files::writeTextAtomic(dir / "garbage.json", "not json");
    files::writeTextAtomic(dir / "default.error.txt", "ignored");
    const auto instances = listInstances(dir);
    REQUIRE(instances.size() == 2);
    CHECK(instances[0].name == "default");
    CHECK(instances[1].name == "second");
  }
  SECTION("remove") {
    removeInstanceFile("default", dir);
    CHECK_FALSE(readInstanceFile("default", dir));
    removeInstanceFile("default", dir);  // no error when already gone
  }
  SECTION("names are validated") {
    CHECK(isValidInstanceName("default"));
    CHECK(isValidInstanceName("e2e-123_a.b"));
    CHECK_FALSE(isValidInstanceName(""));
    CHECK_FALSE(isValidInstanceName("../evil"));
    CHECK_FALSE(isValidInstanceName(".hidden"));
    CHECK_FALSE(isValidInstanceName("has space"));
    CHECK_FALSE(isValidInstanceName(std::string(65, 'a')));
    info.name = "bad/name";
    CHECK(expectError([&] { writeInstanceFile(info, dir); }).code == errc::invalid);
    CHECK_FALSE(readInstanceFile("bad/name", dir));
  }

  CHECK(isProcessAlive(currentProcessId()));
  CHECK_FALSE(isProcessAlive(0));
  CHECK_FALSE(isProcessAlive(0x7FFFFFF0));
  CHECK(resolveInstanceName("mine") == "mine");
}
