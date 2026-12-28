#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>
#include <catch2/catch_approx.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "LiveTestSupport.h"
#include "core/commands/Schema.h"
#include "core/commands/Services.h"
#include "core/live/HostLink.h"
#include "core/live/LiveShortcut.h"
#include "core/live/LiveView.h"
#include "core/live/Messages.h"
#include "core/live/RecordingWriter.h"
#include "core/live/Said.h"
#include "core/model/ProjectJson.h"
#include "core/rpc/Protocol.h"
#include "core/rpc/RpcClient.h"
#include "core/rpc/RpcServer.h"

// A host's side of MaxDaw Live: what it writes for the window, how the human's words get to the
// agents, the live.* commands, the copies of recordings and the copy of the project to listen to.

using namespace maxdaw;
using namespace maxdaw::test;
using Catch::Approx;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::StartsWith;

namespace fs = std::filesystem;

namespace {

constexpr const char* kToken = "test-token-0123456789";
const std::vector<std::string> kSamuel = {"song:samuel"};

// Serves the timers of this thread, as the message loop of a host does, until `done`.
bool waitFor(const std::function<bool()>& done, bool timers = true) {
  const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
  while (!done()) {
    if (std::chrono::steady_clock::now() > until) return false;
    if (timers) juce::Timer::callPendingTimersSynchronously();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return true;
}

// An engine whose exports last until they are let go or cancelled, and which can be busy or
// still loading an instrument.
class HeldEngine final : public EngineServices, public PluginService, public RenderService {
 public:
  PluginService* plugins() override { return this; }
  TransportService* transport() override { return nullptr; }
  RenderService* renderer() override { return this; }
  DeviceService* devices() override { return nullptr; }

  bool isKnownPlugin(std::string_view) const override { return true; }
  std::vector<std::string> knownPluginIds() const override { return {}; }
  json describePlugin(std::string_view) const override { return json::object(); }
  std::string programName(std::string_view) const override { return {}; }
  double settlingSec() const override { return settling; }

  json render(const json& options) override { return exportFor({}, options); }
  json exportFor(const CallerInfo& caller, const json& options) {
    const std::string file = options.at("file").get<std::string>();
    std::unique_lock<std::mutex> lock(mutex_);
    status_ = {};
    status_.id = ++lastId_;
    status_.active = true;
    status_.byKind = caller.kind;
    status_.byName = caller.name;
    status_.endBeat = 16;
    released_ = false;
    if (preparing) {
      changed_.notify_all();
      changed_.wait_for(lock, std::chrono::seconds(20), [&] { return !preparing; });
    }
    if (monitor_ != nullptr) {
      RenderMonitor::Recording recording = what;
      recording.by = caller;
      recording.endBeat = 16;
      monitor_->recordingBegins(recording);
      const std::vector<float> block(480, level);
      monitor_->recordingAudio(block.data(), block.data(), 480);
    }
    changed_.notify_all();
    changed_.wait_for(lock, std::chrono::seconds(20),
                      [&] { return released_ || status_.cancelling; });
    const bool cancelled = status_.cancelling;
    if (monitor_ != nullptr) monitor_->recordingEnds(cancelled ? std::string() : file);
    status_.active = status_.cancelling = false;
    status_.outcome = cancelled ? "cancelled" : "done";
    if (cancelled) throw CommandError(errc::cancelled, "The export was cancelled");
    return {
        {"file", file}, {"durationSec", 45.2}, {"lufs", -18.24}, {"startBeat", 0}, {"endBeat", 16}};
  }
  ExportStatus exportStatus() const override {
    const std::lock_guard<std::mutex> lock(mutex_);
    return status_;
  }
  using RenderService::cancelExport;
  bool cancelExport(std::uint64_t id) override {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (!status_.active || status_.id != id) return false;
    status_.cancelling = true;
    changed_.notify_all();
    return true;
  }
  void setMonitor(RenderMonitor* monitor) override {
    const std::lock_guard<std::mutex> lock(mutex_);
    monitor_ = monitor;
  }
  bool isBusy() const override { return busy; }

  bool waitUntilRendering() {
    std::unique_lock<std::mutex> lock(mutex_);
    return changed_.wait_for(lock, std::chrono::seconds(20), [&] { return status_.active; });
  }
  void moveTo(double beat) {
    const std::lock_guard<std::mutex> lock(mutex_);
    status_.beat = beat;
  }
  void begin() {
    const std::lock_guard<std::mutex> lock(mutex_);
    preparing = false;
    changed_.notify_all();
  }
  void release() {
    const std::lock_guard<std::mutex> lock(mutex_);
    released_ = true;
    changed_.notify_all();
  }
  bool isHeard() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return monitor_ != nullptr;
  }

  bool busy = false;
  bool preparing = false;  // exports run, but nothing sounds before begin()
  double settling = 0;
  float level = 0.5F;             // of what it records
  RenderMonitor::Recording what;  // of the next export

 private:
  mutable std::mutex mutex_;
  std::condition_variable changed_;
  ExportStatus status_;
  std::uint64_t lastId_ = 0;
  bool released_ = false;
  RenderMonitor* monitor_ = nullptr;
};

// A host with MaxDaw Live, put together as in src/host/Main.cpp. This thread is its message
// thread and the human's; a command that arrives runs on the thread of its connection, while
// this one waits for it.
struct LiveHost : CoreFixture {
  juce::ScopedJuceInitialiser_GUI gui;
  HeldEngine engine;
  CommandContext window{session, registry, &engine};
  bool windowVisible = false;
  std::optional<live::HostLink> link;
  std::unique_ptr<RpcServer> server;

  explicit LiveHost(const std::string& instance) {
    if (live::enabled()) {
      // A real window would open on the screen of whoever runs the tests, maxdaw-host.exe being
      // next to them: this process is the window that runs, and none is wanted.
      live::writeViewer(false);
      live::changeSettings([](live::Settings& settings) { settings.automatic = false; });
    }
    CommandSpec render;
    render.name = "render";
    render.summary = "An export that lasts";
    render.thread = CommandThread::Worker;
    render.params = schema::object({schema::str("file", "Audio file").required()});
    registry.add(std::move(render), [this](CommandContext& call, const json& params) {
      return engine.exportFor(call.caller(), params);
    });
    window.setCaller({"human", "Felipe"});

    live::HostLink::Hooks hooks;
    hooks.editor = [mine = std::this_thread::get_id()] {
      return std::this_thread::get_id() == mine ? CallerInfo{"human", "Felipe"}
                                                : currentRpcCaller();
    };
    hooks.windowVisible = [this] { return windowVisible; };
    hooks.hasSound = [] { return true; };
    link.emplace(session, registry, &engine, instance, std::move(hooks));
    server =
        std::make_unique<RpcServer>(kToken, [this, run = makeCommandHandler(registry, window, {})](
                                                const std::string& method, const json& params) {
          return link->run(method, params, run);
        });
    server->start();
  }
  ~LiveHost() {
    link->shutDown();
    engine.release();
    server.reset();
  }

  // What the human does in the window of this host.
  json human(const std::string& command, const json& params) {
    return registry.run(window, command, params);
  }

  // What the live folder has of it.
  static fs::path file(const char* folder) {
    return live::directory() / folder / (std::to_string(currentProcessId()) + ".json");
  }
  json status() const { return live::readObject(file("hosts")); }
  std::optional<Project> picture() const {
    const json content = live::readObject(file("projects"));
    return content.contains("project") ? std::optional<Project>(projectFromJson(content["project"]))
                                       : std::nullopt;
  }
};

json eventsOf(const json& status) {
  return status.contains("log") ? status["log"]["events"] : json::array();
}
json runningOf(const json& status) {
  return status.contains("log") ? status["log"]["running"] : json::array();
}

std::vector<std::string> textsOf(const json& status) {
  std::vector<std::string> texts;
  for (const json& event : eventsOf(status))
    texts.push_back(event["text"]);
  return texts;
}

// Somebody who sends commands to the host, and what the human said with the last of them.
struct Client {
  RpcClient rpc;
  std::vector<json> heard;

  explicit Client(const LiveHost& host, const std::string& name = "composer",
                  const std::string& kind = "agent") {
    rpc.setIdentity(name, kind);
    rpc.onHumanMessage([this](const json& notice) { heard.push_back(notice); });
    rpc.connect(host.server->port(), kToken);
  }
  json call(const std::string& method, const json& params = json::object()) {
    heard.clear();
    return rpc.call(method, params);
  }
  // The ids of the messages that came with the last command: "m1 m2".
  std::string messages() const {
    std::string ids;
    for (const json& notice : heard)
      for (const json& message : notice["messages"])
        ids += (ids.empty() ? "" : " ") + message["id"].get<std::string>();
    return ids;
  }
};

// A command somebody waits for while the test goes on.
class Background {
 public:
  Background(const LiveHost& host, const CallerInfo& who, std::string method, json params)
      : client_(host, who.name, who.kind),
        thread_([this, method = std::move(method), params = std::move(params)] {
          try {
            result = client_.call(method, params);
          } catch (const CommandError& e) {
            error = e;
          }
        }) {}
  ~Background() { join(); }
  void join() {
    if (thread_.joinable()) thread_.join();
  }

  // After join().
  json result;
  std::optional<CommandError> error;

 private:
  Client client_;
  std::thread thread_;
};

live::Message tellAgents(const std::string& text, bool stop = false,
                         const std::vector<std::string>& keys = kSamuel) {
  live::Message message;
  message.by = "Felipe";
  message.keys = keys;
  message.text = text;
  message.stop = stop;
  return live::send(std::move(message));
}

// As if it had been said that long ago.
void saidBefore(const std::string& id, std::chrono::milliseconds age) {
  const fs::path file = live::directory() / "messages" / (id + ".json");
  json content = live::readObject(file);
  content["at"] = live::nowMs() - age.count();
  live::writeObject(file, content);
}

std::vector<fs::path> recorded(const char* extension) {
  std::vector<fs::path> found;
  std::error_code ec;
  for (const auto& entry : fs::directory_iterator(live::recordingsDirectory(), ec))
    if (entry.path().extension() == extension) found.push_back(entry.path());
  return found;
}

RenderMonitor::Recording recordingOf(const std::string& project,
                                     const std::vector<std::string>& sounding) {
  RenderMonitor::Recording recording;
  recording.by = {"agent", "composer"};
  recording.endBeat = 16;
  recording.wholeSong = true;
  recording.project = project;
  recording.sounding = sounding;
  return recording;
}

// Hands audio of one level over in blocks, as a renderer does.
void play(live::RecordingWriter& writer, int samples, float level) {
  const std::vector<float> block(512, level);
  for (int left = samples; left > 0; left -= 512)
    writer.recordingAudio(block.data(), block.data(), std::min(left, 512));
}

template <typename T>
T valueAt(const std::vector<std::uint8_t>& bytes, std::size_t offset) {
  T value{};
  REQUIRE(bytes.size() >= offset + sizeof(T));
  std::memcpy(&value, bytes.data() + offset, sizeof(T));
  return value;
}

// Every file below a folder with what is in it.
std::map<std::string, std::string> filesBelow(const fs::path& folder) {
  std::map<std::string, std::string> found;
  std::error_code ec;
  for (const auto& entry : fs::recursive_directory_iterator(folder, ec))
    found[files::toUtf8(entry.path())] =
        entry.is_regular_file() ? files::readText(entry.path()) : std::string();
  return found;
}

// Plugins as the session sees them: what each says its sound is, and what it was given.
struct Sounds final : PluginStateStore {
  using Bytes = std::vector<std::uint8_t>;
  std::map<std::string, Bytes> live;
  std::map<std::string, Bytes> restored;
  std::optional<Bytes> captureState(const PluginSlot& slot) override {
    const auto it = live.find(slot.id);
    return it == live.end() ? std::nullopt : std::optional(it->second);
  }
  void restoreState(const PluginSlot& slot, const Bytes& state) override {
    restored[slot.id] = state;
  }
};

}  // namespace

// --- what a host tells the window -------------------------------------------------------------

TEST_CASE("a host tells the window what an agent does in it, in words and as a picture",
          "[live][host]") {
  LiveScope live;
  LiveHost host("ni-samuel-violinos");
  Client agent(host);
  agent.call("project.new", {{"name", "k"}});
  agent.call("track.add", {{"name", "k"}});
  agent.call("clip.write", {{"track", "t1"}, {"notes", "[D4 F4 A4]:w | [C4 E4 G4]:w"}});

  json status;
  REQUIRE(waitFor([&] {
    status = host.status();
    return textsOf(status).size() == 3;
  }));
  // Its scripts call everything "k": what the host is about is in the instance's name.
  CHECK(textsOf(status) == std::vector<std::string>{"New project Violinos", "New track Violinos",
                                                    "Violinos: 6 notes in bars 1-2"});
  const json written = eventsOf(status)[2];
  CHECK(written["kind"] == "edit");
  CHECK(written["by"] == "composer");
  CHECK(written["byKind"] == "agent");
  CHECK(written["tracks"] == json::array({"t1"}));
  CHECK(written["start"] == 0.0);
  CHECK(written["end"] == 8.0);

  CHECK(status["pid"] == currentProcessId());
  CHECK(status["startedAt"] == processStartTime(currentProcessId()));
  CHECK(status["instance"] == "ni-samuel-violinos");
  CHECK(status["keys"] == json::array({"instance:ni-samuel", "song:samuel"}));
  CHECK(status["title"] == "Samuel");
  CHECK(status["part"] == "Violinos");
  CHECK(status["window"] == false);
  CHECK(status["sound"] == true);
  CHECK(status["log"]["lastAgentWork"].get<std::int64_t>() > 0);
  CHECK_FALSE(status.contains("ended"));
  CHECK_FALSE(status.contains("export"));

  std::optional<Project> picture;
  REQUIRE(waitFor([&] {
    picture = host.picture();
    return picture && !picture->tracks.empty() && !picture->tracks[0].clips.empty();
  }));
  CHECK(*picture == host.project());
}

TEST_CASE("a host in which no agent works leaves no trace", "[live][host]") {
  LiveScope live;
  LiveHost host("ni-samuel-violinos");
  Client agent(host);
  agent.call("track.list");  // looking is not work
  agent.call("project.overview");
  host.human("track.add", {{"name", "Violas"}});
  Client human(host, "Felipe", "human");
  human.call("track.add", {{"name", "Cellos"}});
  host.link->shutDown();
  CHECK_FALSE(fs::exists(LiveHost::file("hosts")));
  CHECK_FALSE(fs::exists(LiveHost::file("projects")));
}

TEST_CASE("what is being done is told while the message thread is busy with it", "[live][host]") {
  LiveScope live;
  LiveHost host("ni-samuel-violinos");
  CommandSpec load;
  load.name = "track.setInstrument";
  load.summary = "Loads a plugin";
  load.mutates = true;
  host.registry.add(std::move(load), [](CommandContext&, const json&) { return json::object(); });

  json status;
  host.link->run("track.setInstrument", {{"track", "t1"}, {"plugin", "vst3:Kontakt 8"}},
                 [&](const std::string&, const json&) {
                   // As a plugin that takes half a minute to load: no timer of this thread runs
                   // meanwhile.
                   const bool told = waitFor(
                       [&] {
                         status = host.status();
                         return !runningOf(status).empty();
                       },
                       /*timers=*/false);
                   CHECK(told);
                   return json::object();
                 });
  REQUIRE(runningOf(status).size() == 1);
  CHECK(runningOf(status)[0]["text"] == "loading Kontakt 8");
  CHECK(runningOf(status)[0]["command"] == "track.setInstrument");
  CHECK(runningOf(status)[0]["since"].get<std::int64_t>() > 0);

  // It is over when the command is, also when that failed.
  CHECK(expectError([&] {
          host.link->run("track.setInstrument", json::object(),
                         [](const std::string&, const json&) -> json {
                           throw CommandError(errc::plugin, "It did not load");
                         });
        }).code == errc::plugin);
  CHECK(host.link->log().since(0)["running"].empty());
}

TEST_CASE("a recording is told while it is made and when it is done", "[live][host]") {
  LiveScope live;
  LiveHost host("ni-samuel-violinos");
  host.engine.what.everything = GENERATE(true, false);
  host.engine.what.tracks = 4;
  host.engine.what.sounding = {"Flauta", "Oboé"};
  host.engine.what.project = "Samuel";
  Background render(host, {"agent", "composer"}, "render", {{"file", "D:/take/violinos.wav"}});
  REQUIRE(host.engine.waitUntilRendering());
  host.engine.moveTo(8);

  json status;
  REQUIRE(waitFor([&] {
    status = host.status();
    return status.contains("export") && status["export"]["beat"] == 8.0 && status["export"].contains("copy");
  }));
  CHECK(status["export"]["by"] == "composer");
  CHECK(status["export"]["byKind"] == "agent");
  CHECK(status["export"]["startBeat"] == 0.0);
  CHECK(status["export"]["endBeat"] == 16.0);
  // What there is of it so far can be heard: this is where.
  const fs::path growing = live::recordingsDirectory() / (status["export"]["copy"].get<std::string>() + ".part");
  CHECK(waitFor([&] { return fs::exists(growing); }));
  CHECK(status["export"]["what"] == "Flauta and Oboé");
  CHECK(status["export"]["sounding"] == json{"Flauta", "Oboé"});
  CHECK(status["export"]["ofSong"] == host.engine.what.everything);
  REQUIRE(runningOf(status).size() == 1);
  CHECK(runningOf(status)[0]["command"] == "render");
  CHECK(runningOf(status)[0]["text"] == "recording");
  CHECK(runningOf(status)[0]["by"] == "composer");

  host.engine.release();
  render.join();
  REQUIRE_FALSE(render.error);
  CHECK(render.result["file"] == "D:/take/violinos.wav");
  REQUIRE(waitFor([&] {
    status = host.status();
    return textsOf(status).size() == 1 && !status.contains("export");
  }));
  CHECK(runningOf(status).empty());
  const json done = eventsOf(status)[0];
  CHECK(done["kind"] == "recording");
  CHECK(done["text"] == "Violinos: recorded 0:45, -18.2 LUFS");
  CHECK(done["file"] == "D:/take/violinos.wav");
  CHECK(done["end"] == 16.0);
  // The window runs, so there is a copy of it to listen to.
  REQUIRE(waitFor([&] { return recorded(".json").size() == 1; }));
  CHECK(live::readObject(recorded(".json")[0])["source"] == "D:/take/violinos.wav");
}

TEST_CASE("an export that is still being prepared records nothing yet", "[live][host]") {
  LiveScope live;
  LiveHost host("ni-samuel-violinos");
  host.engine.preparing = true;
  Background render(host, {"agent", "composer"}, "render", {{"file", "D:/take/violinos.wav"}});
  REQUIRE(host.engine.waitUntilRendering());
  // What is told of this was written down after the export had begun.
  host.session.transact("add", [](Project& project) { addTrack(project, "Violas"); });
  json status;
  REQUIRE(waitFor([&] {
    status = host.status();
    return !textsOf(status).empty();
  }));
  CHECK(runningOf(status).size() == 1);
  // Nobody could say yet what it is of: it would look as if every instrument was recorded.
  CHECK_FALSE(status.contains("export"));
  host.engine.begin();
  CHECK(waitFor([&] { return host.status().contains("export"); }));
  host.engine.release();
  render.join();
  REQUIRE_FALSE(render.error);
}

TEST_CASE("the window hears whether a recording was the whole song", "[live][host]") {
  LiveScope live;
  live.nameSong("Samuel");
  LiveHost host("ni-samuel-violinos");
  const bool window = GENERATE(true, false);
  if (!window) live::removeViewer();
  host.engine.what.wholeSong = GENERATE(true, false);
  host.engine.what.sounding = {"Violinos", "Cellos"};
  Background render(host, {"agent", "composer"}, "render", {{"file", "D:/take/x.wav"}});
  REQUIRE(host.engine.waitUntilRendering());
  host.engine.release();
  render.join();
  REQUIRE_FALSE(render.error);
  json status;
  REQUIRE(waitFor([&] {
    status = host.status();
    return textsOf(status).size() == 1;
  }));
  CHECK(eventsOf(status)[0].value("mix", false) == host.engine.what.wholeSong);
}

TEST_CASE("an export in which nothing sounds says so, also when it was not measured", "[live][host]") {
  LiveScope live;
  LiveHost host("ni-samuel-violinos");
  if (GENERATE(true, false)) live::removeViewer();
  host.engine.level = 0;
  Background render(host, {"agent", "composer"}, "render", {{"file", "D:/take/x.wav"}});
  REQUIRE(host.engine.waitUntilRendering());
  host.engine.release();
  render.join();
  REQUIRE_FALSE(render.error);
  CHECK_FALSE(render.result.contains("silent"));  // the engine did not look
  json status;
  REQUIRE(waitFor([&] {
    status = host.status();
    return textsOf(status).size() == 1;
  }));
  CHECK(eventsOf(status)[0].value("silent", false));
  CHECK_THAT(textsOf(status)[0], ContainsSubstring("silence"));
}

TEST_CASE("what a host did stays when it has ended", "[live][host]") {
  LiveScope live;
  LiveHost host("ni-samuel-violinos");
  host.windowVisible = true;
  Client agent(host);
  agent.call("track.add", {{"name", "Violinos"}});
  REQUIRE(waitFor([&] { return host.status().value("window", false); }));

  host.link->shutDown();
  const json last = host.status();
  CHECK(last["ended"].get<std::int64_t>() >= last["log"]["lastAgentWork"].get<std::int64_t>());
  CHECK(last["window"] == false);
  CHECK(textsOf(last) == std::vector<std::string>{"New track Violinos"});
  CHECK_FALSE(host.engine.isHeard());

  // The RPC server ends after it: commands still run, but nothing is told any more.
  agent.call("track.add", {{"name", "Violas"}});
  CHECK(host.project().tracks.size() == 2);
  host.link->shutDown();
  CHECK(host.status() == last);
}

TEST_CASE("what an agent did last is told although the host ends right after it", "[live][host]") {
  LiveScope live;
  LiveHost host("ni-samuel-violinos");
  const std::string song = files::toUtf8(live.outside() / files::fromUtf8("Canção"));
  Client agent(host);
  agent.call("track.add", {{"name", "Violinos"}});
  agent.call("project.save", {{"dir", song}});
  host.link->shutDown();

  const std::optional<Project> picture = host.picture();
  REQUIRE(picture);
  CHECK(picture->tracks.size() == 1);
  const json status = host.status();
  CHECK(status["dir"] == song);
  CHECK_THAT(status["keys"][0].get<std::string>(), StartsWith("project:"));
}

TEST_CASE("each project of the default instance is a song of its own", "[live][host]") {
  LiveScope live;
  LiveHost host(kDefaultInstanceName);
  Client agent(host);
  agent.call("project.new", {{"name", "Cinzas"}});
  json status;
  REQUIRE(waitFor([&] {
    status = host.status();
    return status.value("title", std::string()) == "Cinzas";
  }));
  const std::vector<std::string> cinzas = status["keys"];
  REQUIRE(cinzas.size() == 1);
  CHECK_THAT(cinzas[0], StartsWith("instance:default@"));

  // With a folder it is known by that, and by the name it had: a message sent before arrives.
  agent.call("project.save", {{"dir", files::toUtf8(live.outside() / "Cinzas")}});
  REQUIRE(waitFor([&] {
    status = host.status();
    return status["keys"].size() == 2;
  }));
  CHECK_THAT(status["keys"][0].get<std::string>(), StartsWith("project:"));
  CHECK(status["keys"][1] == cinzas[0]);
  tellAgents("Mais lento", false, cinzas);
  agent.call("track.list");
  CHECK(agent.messages() == "m1");

  agent.call("project.new", {{"name", "Outra"}});
  tellAgents("Ainda mais lento", false, cinzas);
  agent.call("track.list");
  CHECK(agent.messages().empty());
}

TEST_CASE("with MAXDAW_LIVE=off a host only runs its commands", "[live][host]") {
  LiveScope live;
  const ScopedVariable off("MAXDAW_LIVE", "off");
  LiveHost host("ni-samuel-violinos");
  Client agent(host);
  CHECK(agent.call("track.add", {{"name", "Violinos"}})["id"] == "t1");
  CHECK(expectError([&] { agent.call("track.remove", {{"id", "t9"}}); }).code == errc::notFound);
  CHECK_FALSE(host.engine.isHeard());
  CHECK(host.link->log().since(0)["events"].empty());
  host.link->shutDown();
  CHECK_FALSE(fs::exists(live.path()));
}

// --- the human's words ------------------------------------------------------------------------

TEST_CASE("a message comes with the agent's very next command, and once",
          "[live][host][messages]") {
  LiveScope live;
  LiveHost host("ni-samuel-violinos");
  Client agent(host);
  agent.call("track.add", {{"name", "Violinos"}});
  CHECK(agent.heard.empty());
  live::Message message;
  message.by = "Felipe";
  message.keys = kSamuel;
  message.about = "Violinos, bars 5-8";
  message.text = "Os violinos estão agressivos demais";
  live::send(message);

  SECTION("whole, also with a command that only reads, and not again") {
    CHECK(agent.call("track.list")["tracks"].size() == 1);
    REQUIRE(agent.heard.size() == 1);
    CHECK(agent.heard[0]["messages"] ==
          json::array({{{"id", "m1"}, {"about", message.about}, {"text", message.text}}}));
    CHECK_THAT(agent.heard[0]["hint"].get<std::string>(), ContainsSubstring("live.reply --id m1"));
    CHECK(live::messages()[0].delivered > 0);
    CHECK(live::messages()[0].read == 0);
    agent.call("track.list");
    CHECK(agent.heard.empty());
    agent.call("track.add");
    CHECK(agent.heard.empty());

    // News: then everything that waits is said, for none of it has been read.
    tellAgents("E com mais reverb");
    agent.call("track.list");
    CHECK(agent.messages() == "m1 m2");
    CHECK(agent.call("live.messages")["messages"].size() == 2);
    CHECK(agent.heard.empty());
    tellAgents("Agora sim");
    agent.call("track.list");
    CHECK(agent.messages() == "m3");
  }
  SECTION("with the error of one that fails") {
    CHECK(expectError([&] { agent.call("track.remove", {{"id", "t9"}}); }).code == errc::notFound);
    CHECK(agent.messages() == "m1");
  }
  SECTION("to every agent, also when one has read it") {
    agent.call("track.list");
    agent.call("live.reply", {{"message", "Mais suaves, regravo do compasso 5"}});
    Client mixer(host, "mixer");
    mixer.call("track.list");
    CHECK(mixer.messages() == "m1");
    mixer.call("live.messages");
    CHECK(mixer.call("track.list")["tracks"].size() == 1);
    CHECK(mixer.heard.empty());
  }
  SECTION("not to one that comes long after it was settled") {
    agent.call("live.reply", {{"id", "m1"}, {"message", "Mais suaves, regravo do compasso 5"}});
    saidBefore("m1", std::chrono::minutes(20));
    Client third(host, "arranger");
    third.call("track.list");
    CHECK(third.heard.empty());
    CHECK(third.call("track.list")["tracks"].size() == 1);
    CHECK(third.heard.empty());
    CHECK_NOTHROW(third.call("track.add"));
    CHECK(third.heard.empty());
  }
  SECTION("not with the help that a client asks for by itself before a command") {
    agent.call("help", {{"topic", "track.list"}});
    CHECK(agent.heard.empty());
    CHECK(live::messages()[0].delivered == 0);
    agent.call("track.list");
    CHECK(agent.messages() == "m1");
  }
  SECTION("not to a human") {
    Client human(host, "Ana", "human");
    human.call("track.list");
    CHECK(human.heard.empty());
    CHECK(live::messages()[0].delivered == 0);
  }
}

TEST_CASE("an agent hears what is meant for its song, and not what it said itself",
          "[live][host][messages]") {
  LiveScope live;
  LiveHost host("ni-samuel-violinos");
  Client agent(host);
  agent.call("track.add");

  tellAgents("Mais rápido", false, {"song:cinzas"});
  tellAgents("Mais alto", false, {"instance:outra", "project:c:/songs/outra"});
  agent.call("track.list");
  CHECK(agent.heard.empty());
  // To the family of instances that records it, whichever of them the human looked at.
  tellAgents("Mais lento", false, {"instance:ni-samuel"});
  agent.call("track.list");
  CHECK(agent.messages() == "m3");

  agent.call("live.tell", {{"message", "Gravo as violas agora"}});
  CHECK(agent.messages().empty());
  Client mixer(host, "mixer");
  mixer.call("track.list");
  REQUIRE(mixer.messages() == "m3 m4");
  CHECK(mixer.heard[0]["messages"][1]["by"] == "composer");  // not the human
  CHECK_THAT(mixer.heard[0]["hint"].get<std::string>(), ContainsSubstring("The human follows"));
  mixer.call("live.messages");
  agent.call("live.tell", {{"message", "Terminei as violas"}});
  mixer.call("track.list");
  REQUIRE(mixer.messages() == "m5");
  CHECK_THAT(mixer.heard[0]["hint"].get<std::string>(), ContainsSubstring("not the human's word"));

  // A name as long as they may be is the same one everywhere.
  Client longest(host, std::string(100, 'x'));
  longest.call("track.add");
  tellAgents("Bom");
  longest.call("live.messages");
  longest.call("track.list");
  CHECK(longest.heard.empty());
}

TEST_CASE("a message nobody could be told comes with the next command", "[live][host][messages]") {
  LiveScope live;
  LiveHost host("ni-samuel-violinos");
  Client agent(host, "agent");  // the name of a caller that gives none
  agent.call("track.add");
  tellAgents("Mais suave");
  // Outside a request there is no connection to say it on, as when the agent's program has been
  // ended while the command ran.
  host.link->run("track.list", json::object(),
                 [](const std::string&, const json&) { return json::object(); });
  CHECK(live::messages()[0].delivered == 0);
  agent.call("track.list");
  CHECK(agent.messages() == "m1");
}

TEST_CASE("after a stop an agent does not go on before it has read it", "[live][host][messages]") {
  LiveScope live;
  LiveHost host("ni-samuel-violinos");
  Client agent(host);
  Client mixer(host, "mixer");
  agent.call("track.add", {{"name", "Violinos"}});
  live::Message message;
  message.by = "Felipe";
  message.keys = kSamuel;
  message.about = "bars 5-8";
  message.text = "Pare: está no tom errado";
  message.stop = true;
  live::send(message);

  const CommandError refused = expectError([&] { agent.call("track.add", {{"name", "Violas"}}); });
  CHECK(refused.code == errc::state);
  CHECK_THAT(refused.what(), ContainsSubstring("Pare: está no tom errado"));
  CHECK_THAT(refused.what(), ContainsSubstring("bars 5-8"));
  CHECK_THAT(refused.hint, ContainsSubstring("live.reply --id m1"));
  CHECK(live::messages()[0].delivered > 0);
  const json batch = {{"commands", json::array({{{"cmd", "track.add"}}})}};
  CHECK(expectError([&] { agent.call("batch", batch); }).code == errc::state);
  CHECK(expectError([&] { mixer.call("project.new"); }).code == errc::state);
  CHECK(expectError([&] { mixer.call("render", {{"file", "D:/mix.wav"}}); }).code == errc::state);
  CHECK(host.engine.exportStatus().id == 0);
  CHECK(host.project().tracks.size() == 1);

  // Looking stays possible, the human is not meant, and an agent can always give up.
  CHECK(agent.call("track.list")["tracks"].size() == 1);
  REQUIRE(agent.messages() == "m1");
  CHECK(agent.heard[0]["messages"][0]["stop"] == true);
  Client human(host, "Felipe", "human");
  CHECK_NOTHROW(human.call("track.add", {{"name", "Cellos"}}));
  CHECK(human.call("live.messages")["messages"].size() == 1);  // which is not the agent reading it
  CHECK(host.link->run("host.quit", json::object(),
                       [](const std::string&, const json&) { return json(true); }) == true);
  CHECK(expectError([&] { agent.call("track.add"); }).code == errc::state);

  SECTION("answering is reading") {
    agent.call("live.reply", {{"id", "m1"}, {"message", "Refaço em ré menor"}});
  }
  SECTION("so is asking for the messages") {
    CHECK(agent.call("live.messages")["messages"][0]["stop"] == true);
  }
  CHECK_NOTHROW(agent.call("track.add", {{"name", "Violas"}}));
  CHECK(agent.heard.empty());
  // The other one has heard nothing of it yet.
  CHECK(expectError([&] { mixer.call("track.add"); }).code == errc::state);
  mixer.call("live.messages");
  CHECK_NOTHROW(mixer.call("track.add"));
  CHECK(mixer.heard.empty());

  // One name in two hosts, stopped in both of them: when it has read it in one it goes on.
  writeHost(hostStatus(1002, live::identityFromNames("ni-samuel-violas", {})));
  const std::string id = tellAgents("Pare de novo", /*stop=*/true).id;
  CHECK(expectError([&] { agent.call("track.add"); }).code == errc::state);
  live.actAs("ni-samuel-violas");
  live::markRead({id}, "composer");
  CHECK_NOTHROW(agent.call("track.add"));
  CHECK(agent.heard.empty());
}

TEST_CASE("after stop and wait nobody goes on before the human speaks again", "[live][host][messages]") {
  LiveScope live;
  live.actAs("ni-samuel-violinos");
  LiveHost host("ni-samuel-violinos");
  Client agent(host);
  agent.call("track.add", {{"name", "Violinos"}});
  Client human(host, "Felipe", "human");
  human.call("live.tell", {{"message", "Pare aqui e espere"}, {"hold", true}});

  CHECK_THAT(expectError([&] { agent.call("track.add"); }).hint, ContainsSubstring("live.reply --id m1"));
  const json read = agent.call("live.messages");
  CHECK(read["hold"] == true);
  CHECK(read["messages"][0]["hold"] == true);
  const CommandError held = expectError([&] { agent.call("track.add"); });
  CHECK(held.code == errc::state);
  CHECK_THAT(held.hint, ContainsSubstring("live.messages --wait"));
  CHECK(agent.call("track.list")["tracks"].size() == 1);
  CHECK(agent.heard.empty());
  CHECK(agent.call("live.messages", {{"wait", 0.1}})["hold"] == true);

  SECTION("their next message ends it, and whoever waits has it at once") {
    Background waiting(host, {"agent", "composer"}, "live.messages", {{"wait", 20}});
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const auto sentAt = std::chrono::steady_clock::now();
    human.call("live.tell", {{"message", "Pode continuar, em ré menor"}});
    waiting.join();
    CHECK(std::chrono::steady_clock::now() - sentAt < std::chrono::seconds(5));
    REQUIRE_FALSE(waiting.error);
    REQUIRE(waiting.result["messages"].size() == 1);
    CHECK(waiting.result["messages"][0]["text"] == "Pode continuar, em ré menor");
    CHECK_FALSE(waiting.result.contains("hold"));
  }
  SECTION("or the agent says that they told it elsewhere") {
    agent.call("live.reply", {{"message", "Espero"}});
    CHECK(expectError([&] { agent.call("track.add"); }).code == errc::state);
    agent.call("live.reply", {{"message", "Sigo, como você disse no chat"}, {"goOn", true}});
    // For whoever has not heard of it there is nothing left to hear.
    Client mixer(host, "mixer");
    CHECK_NOTHROW(mixer.call("track.add"));
    CHECK(mixer.heard.empty());
  }
  SECTION("who comes to wait when it is over goes on at once") {
    live::release(kSamuel);
    const auto began = std::chrono::steady_clock::now();
    const json over = agent.call("live.messages", {{"wait", 20}});
    CHECK(std::chrono::steady_clock::now() - began < std::chrono::seconds(5));
    CHECK(over["messages"].empty());
    CHECK(over["hold"] == false);
    CHECK_THAT(over["text"].get<std::string>(), ContainsSubstring("nothing holds it any more"));
  }
  CHECK_NOTHROW(agent.call("track.add"));
  CHECK(agent.heard.empty());
}

TEST_CASE("a wait that is over is a stop with a word to read", "[live][host][messages]") {
  LiveScope live;
  LiveHost host("ni-samuel-violinos");
  Client agent(host);
  agent.call("track.add");
  Client human(host, "Felipe", "human");
  human.call("live.tell", {{"message", "Pare aqui e espere"}, {"hold", true}});
  human.call("live.tell", {{"message", "Agora em ré menor"}});
  const CommandError stopped = expectError([&] { agent.call("track.add"); });
  CHECK_THAT(stopped.hint, ContainsSubstring("live.messages, then go on"));
  CHECK_FALSE(stopped.hint.find("--wait") != std::string::npos);
  agent.call("track.list");
  REQUIRE(agent.messages() == "m1 m2");
  CHECK_FALSE(agent.heard[0]["messages"][0].contains("hold"));
  CHECK(agent.call("live.messages", {{"wait", 20}})["messages"].size() == 2);
  CHECK_NOTHROW(agent.call("track.add"));
}

TEST_CASE("the word that ends a wait is read before the work goes on", "[live][host][messages]") {
  LiveScope live;
  LiveHost host("ni-samuel-violinos");
  Client agent(host);
  agent.call("track.add");
  Client human(host, "Felipe", "human");
  human.call("live.tell", {{"message", "Pare aqui e espere"}, {"hold", true}});
  agent.call("live.reply", {{"id", "m1"}, {"message", "Espero"}});
  human.call("live.tell", {{"message", "Não regrave: só abaixe os violinos"}});
  const CommandError stopped =
      expectError([&] { agent.call("render", {{"file", "D:/take/violinos.wav"}}); });
  CHECK(stopped.code == errc::state);
  CHECK_THAT(stopped.what(), ContainsSubstring("só abaixe os violinos"));
  CHECK_THAT(stopped.hint, ContainsSubstring("live.reply --id m2"));
  agent.call("live.reply", {{"id", "m2"}, {"message", "Certo"}});
  CHECK_NOTHROW(agent.call("track.add"));
  // What follows is a word like any other.
  human.call("live.tell", {{"message", "Obrigado"}});
  CHECK_NOTHROW(agent.call("track.add"));
  CHECK(agent.messages() == "m3");
}

TEST_CASE("who goes from host to host hears what was said on the way", "[live][host][messages]") {
  LiveScope live;
  live::Message message;
  message.id = "m1";
  message.at = live::nowMs() - 30 * 60 * 1000;
  message.by = "Felipe";
  message.keys = kSamuel;
  message.text = "Tudo um tom abaixo";
  message.read = message.at + 1000;
  message.readBy = "mixer";
  message.readers = {{"mixer", message.read, "ni-samuel-mix"}};
  bool hears = false;
  SECTION("having worked on this song before it") { hears = true; }
  SECTION("having been told of it") {
    message.told.push_back("composer");
    hears = true;
  }
  SECTION("not when it comes only now") {}
  live::writeObject(live::directory() / "messages" / "m1.json", message.toJson());
  if (hears && message.told.empty()) {
    json before = hostStatus(1002, live::identityFromNames("ni-samuel-violas", {}));
    before["agents"] = {{"composer", message.at - 60000}};
    writeHost(before);
  }
  LiveHost host("ni-samuel-violinos");
  Client agent(host);
  agent.call("track.add");
  CHECK(agent.messages() == (hears ? "m1" : ""));
  // And tells the next host since when.
  REQUIRE(waitFor([&] { return host.status().value("agents", json::object()).contains("composer"); }));
  if (hears && message.told.empty())
    CHECK(host.status()["agents"]["composer"].get<std::int64_t>() == message.at - 60000);
}

TEST_CASE("one name in several hosts hears in each of them what it was told in one", "[live][host][messages]") {
  LiveScope live;
  LiveHost host("ni-samuel-violinos");
  Client agent(host);
  agent.call("track.add");
  const bool parallel = GENERATE(true, false);
  if (parallel) {
    writeHost(hostStatus(1002, live::identityFromNames("ni-samuel-violas", {})));
    live.actAs("ni-samuel-violas");  // where it is read below; else here, with live.messages
  }

  SECTION("with the command after") {
    tellAgents("Tudo um tom abaixo");
    live::markRead({"m1"}, "composer");  // the script that records the violas
    agent.call("track.list");
    CHECK(agent.messages() == (parallel ? "m1" : ""));
    if (parallel) CHECK(agent.heard[0]["messages"][0]["readElsewhere"] == true);
    agent.call("track.list");
    CHECK(agent.heard.empty());
  }
  SECTION("a stop refuses its work once") {
    tellAgents("Pare: tudo um tom abaixo", /*stop=*/true);
    live::markRead({"m1"}, "composer");
    if (parallel) CHECK_THAT(expectError([&] { agent.call("track.add"); }).hint, ContainsSubstring("run it again"));
    CHECK_NOTHROW(agent.call("track.add"));
    CHECK(agent.heard.empty());
  }
  SECTION("and ends what it records there") {
    Background render(host, {"agent", "composer"}, "render", {{"file", "D:/take/violinos.wav"}});
    REQUIRE(host.engine.waitUntilRendering());
    tellAgents("Pare: tudo um tom abaixo", /*stop=*/true);
    live::markRead({"m1"}, "composer");
    if (parallel) {
      render.join();
      REQUIRE(render.error);
      CHECK_THAT(render.error->what(), ContainsSubstring("um tom abaixo"));
      CHECK_NOTHROW(agent.call("track.add"));
    } else {
      // The host may see it before it is read; then it ends, which is right as well.
      host.engine.release();
      render.join();
    }
  }
}

TEST_CASE("an agent that waits for a comment hears the human in the live window too", "[live][host][messages]") {
  LiveScope live;
  LiveHost host("ni-samuel-violinos");
  Client agent(host);
  const auto cursor = agent.call("comment.wait")["cursor"];
  const json wait = {{"since", cursor}, {"timeoutSec", 20}};
  SECTION("while it waits") {
    std::vector<json> heard;
    std::thread waiting([&] {
      Client other(host);
      other.call("comment.wait", wait);
      heard = other.heard;
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const auto sentAt = std::chrono::steady_clock::now();
    tellAgents("Mais suave");
    waiting.join();
    CHECK(std::chrono::steady_clock::now() - sentAt < std::chrono::seconds(8));
    REQUIRE(heard.size() == 1);
    CHECK(heard[0]["messages"][0]["text"] == "Mais suave");
  }
  SECTION("also what another agent has read already") {
    Background waiting(host, {"agent", "composer"}, "comment.wait", wait);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const auto sentAt = std::chrono::steady_clock::now();
    live::Message message;
    message.id = "m1";
    message.at = live::nowMs();
    message.by = "Felipe";
    message.keys = kSamuel;
    message.text = "Mais suave";
    message.read = message.at;
    message.readBy = "mixer";
    message.readers = {{"mixer", message.at, "ni-samuel-violas"}};
    live::writeObject(live::directory() / "messages" / "m1.json", message.toJson());
    waiting.join();
    CHECK(std::chrono::steady_clock::now() - sentAt < std::chrono::seconds(8));
  }
  SECTION("when it was said just before") {
    tellAgents("Mais suave");
    const auto began = std::chrono::steady_clock::now();
    CHECK(agent.call("comment.wait", wait)["timedOut"] == true);
    CHECK(std::chrono::steady_clock::now() - began < std::chrono::seconds(8));
    CHECK(agent.messages() == "m1");
  }
}

TEST_CASE("a host ends in peace when its last words cannot be written", "[live][host]") {
  LiveScope live;
  LiveHost host("ni-samuel-violinos");
  Client agent(host);
  agent.call("track.add");
  // A file where the live folder should be. The host may be writing there at this moment.
  std::error_code ec;
  REQUIRE(waitFor([&] {
    fs::remove_all(live.path(), ec);
    try {
      files::writeTextAtomic(live.path(), "nada");
    } catch (const std::exception&) {
      return false;
    }
    return true;
  }));
  CHECK_NOTHROW(host.link->shutDown());
  CHECK(fs::is_regular_file(live.path(), ec));
  fs::remove(live.path(), ec);
}

TEST_CASE("the window hears of a host as soon as an agent begins to work in it", "[live][host]") {
  // It would look by itself after a second. A busy machine can take as long once, hardly ever
  // three times.
  bool atOnce = false;
  for (int attempt = 0; attempt < 3 && !atOnce; ++attempt) {
    LiveScope live;
    LiveHost host("ni-samuel-violinos");
    Client agent(host);
    const auto began = std::chrono::steady_clock::now();
    agent.call("track.add");
    REQUIRE(waitFor([&] { return fs::exists(live::directory() / "hosts" / (std::to_string(currentProcessId()) + ".json")); }));
    atOnce = std::chrono::steady_clock::now() - began < std::chrono::milliseconds(700);
  }
  CHECK(atOnce);
}

TEST_CASE("what an agent said before its host began belongs to the song it then makes", "[live][host]") {
  LiveScope live;
  live::Said said;
  said.by = "composer";
  said.keys = live::identityFromNames("default", {}).keys;
  said.title = "Default";
  said.text = "Vou começar pelo baixo";
  live::tell(said, {});
  LiveHost host("default");
  Client agent(host);
  agent.call("project.new", {{"name", "Neblina"}});
  REQUIRE(waitFor([&] {
    const live::View view = live::LiveReader().read();
    return view.songs.size() == 1 && view.songs[0].saidText == "Vou começar pelo baixo" && !view.songs[0].hosts.empty();
  }));
  CHECK(live::LiveReader().read().songs[0].title == "Neblina");
}

TEST_CASE("what was said of a project follows it when it gets a folder", "[live][host]") {
  LiveScope live;
  LiveHost host("opus-neblina");
  Client agent(host);
  agent.call("project.new", {{"name", "Coração valente"}});
  live::Said said;
  said.by = "composer";
  said.keys = live::identityFromNames("opus-neblina", {}).keys;
  said.title = "Neblina";
  said.text = "Vou começar pelo baixo";
  live::tell(said, {});
  tellAgents("Com calma", false, said.keys);
  agent.call("track.add");
  REQUIRE(waitFor([&] { return textsOf(host.status()).size() == 2; }));
  const bool family = GENERATE(false, true);
  if (family) writeHost(hostStatus(1002, live::identityFromNames("opus-neblina2", {})));
  if (family) writeHost(hostStatus(1003, live::identityFromNames("ni-neblina-violas", {})));
  agent.call("project.save", {{"dir", files::toUtf8(live.outside() / files::fromUtf8("Coração"))}});
  // The words of a name that others work under stay with them.
  if (family) {
    REQUIRE(waitFor([&] { return host.status().value("title", std::string()) == "Coração valente"; }));
    CHECK_FALSE(host.status()["keys"] == json(said.keys));
    return;
  }
  REQUIRE(waitFor([&] {
    const live::View view = live::LiveReader().read();
    return view.songs.size() == 1 && view.songs[0].saidText == "Vou começar pelo baixo" &&
           view.songs[0].title == "Coração valente";
  }));
  const live::View view = live::LiveReader().read();
  CHECK(live::messages(view.songs[0].keys).size() == 1);
}

TEST_CASE("an agent does not escape a stop by saving its project", "[live][host][messages]") {
  LiveScope live;
  LiveHost host("opus-neblina");
  Client agent(host);
  agent.call("project.new", {{"name", "Coração valente"}});
  const std::vector<std::string> before = live::identityFromNames("opus-neblina", {}).keys;
  Client human(host, "Felipe", "human");
  human.call("live.tell", {{"message", "Pare aqui e espere"}, {"hold", true}});
  const auto folder = files::toUtf8(live.outside() / files::fromUtf8("Coração"));
  REQUIRE(expectError([&] { agent.call("track.add"); }).code == errc::state);
  // Saving is no work on the music, and the human could do it as well.
  host.session.save(live.outside() / files::fromUtf8("Coração"));
  REQUIRE(waitFor([&] { return host.status().value("dir", std::string()) == folder; }));
  CHECK(expectError([&] { agent.call("track.add"); }).code == errc::state);
  // When it was read, and they let it go on, the song is what the project says.
  // The CLI asks for the messages by itself, with what the host's file says.
  live::setIdentity(live::identityOf("opus-neblina", instancesDirectory(), {}));
  CHECK(live::identity().awaited == before);
  const json waiting = agent.call("live.messages");
  REQUIRE(waiting["messages"].size() == 1);
  CHECK(waiting["messages"][0]["text"] == "Pare aqui e espere");
  live::release(before);
  CHECK(waitFor([&] {
    const json status = host.status();
    return status.contains("keys") && status["keys"] != json(before) && !status.contains("awaited");
  }));
  CHECK_NOTHROW(agent.call("track.add"));
}

TEST_CASE("nor by saving it to another folder", "[live][host][messages]") {
  LiveScope live;
  LiveHost host("default");
  Client agent(host);
  agent.call("project.new", {{"name", "Coração valente"}});
  agent.call("project.save", {{"dir", files::toUtf8(live.outside() / "Um")}});
  agent.call("track.add");
  REQUIRE(waitFor([&] { return host.status().value("keys", json::array()).size() == 2; }));
  const std::vector<std::string> before = host.status()["keys"];
  tellAgents("Pare: está no tom errado", /*stop=*/true, before);
  // The human saves it, or the agent has not been told with its own command.
  host.session.save(live.outside() / "Dois");
  REQUIRE(waitFor([&] { return host.status().value("keys", before) != before; }));
  CHECK_THAT(expectError([&] { agent.call("track.add"); }).what(), ContainsSubstring("está no tom errado"));
  REQUIRE(agent.call("live.messages")["messages"].size() == 1);
  CHECK_NOTHROW(agent.call("track.add"));
  CHECK(waitFor([&] {
    const json status = host.status();
    return status.contains("keys") && !status.contains("awaited");
  }));
}

TEST_CASE("a project that is saved as another one begins a song of its own", "[live][host]") {
  LiveScope live;
  LiveHost host("default");
  Client agent(host);
  // It has the name of its time without a folder as well.
  agent.call("project.new", {{"name", "Modelo"}});
  agent.call("track.add");
  agent.call("live.say", {{"message", "Um modelo"}});
  agent.call("project.save", {{"dir", files::toUtf8(live.outside() / "Modelo")}});
  std::vector<std::string> model;
  REQUIRE(waitFor([&] {
    model = host.status().value("keys", std::vector<std::string>());
    return model.size() == 2 && model[0].rfind("project:", 0) == 0;
  }));
  agent.call("live.say", {{"message", "O modelo está pronto"}});
  agent.call("project.save", {{"dir", files::toUtf8(live.outside() / "Neblina")}});
  std::vector<std::string> song;
  REQUIRE(waitFor([&] {
    song = host.status().value("keys", std::vector<std::string>());
    return !song.empty() && song != model;  // empty while the file is being replaced
  }));
  agent.call("track.add");
  agent.call("live.say", {{"message", "Agora a música"}});
  // Its host may be replacing the file at this moment: only a reader that has read it before knows then.
  live::View view;
  REQUIRE(waitFor([&] {
    view = live::LiveReader().read();
    return view.find(song) != nullptr;
  }));
  REQUIRE(view.find(model) != nullptr);
  CHECK(view.find(model) != view.find(song));
  CHECK(view.find(model)->saidText == "O modelo está pronto");
  CHECK(view.find(song)->saidText == "Agora a música");
}

TEST_CASE("what an agent says of its next song goes with that", "[live][host]") {
  LiveScope live;
  live.actAs("default");
  LiveHost host("default");
  Client agent(host);
  agent.call("project.new", {{"name", "Mar"}, {"dir", files::toUtf8(live.outside() / "Mar")}});
  agent.call("track.add");
  // Neither is work on the music.
  std::this_thread::sleep_for(std::chrono::milliseconds(5));
  if (GENERATE(true, false)) agent.call("project.save");
  agent.call("live.say", {{"message", "Vou começar a Neblina"}, {"song", "Neblina"}});
  agent.call("project.new", {{"name", "Neblina"},
                             {"dir", files::toUtf8(live.outside() / "Neblina")},
                             {"discard", true}});
  agent.call("track.add");
  REQUIRE(waitFor([&] {
    const live::View view = live::LiveReader().read();
    return std::any_of(view.songs.begin(), view.songs.end(), [](const live::Song& song) {
      return song.title == "Neblina" && song.saidText == "Vou começar a Neblina" && !song.hosts.empty();
    });
  }));
  const live::View view = live::LiveReader().read();
  CHECK(view.find({"project:" + live::folderKey(live.outside() / "Mar")}) == nullptr);
  // What was done in the one before is not told of this one.
  for (const std::string& text : textsOf(host.status()))
    CHECK_THAT(text, !ContainsSubstring("Saved Mar"));
  CHECK(std::ranges::count(textsOf(host.status()), "New track") <= 1);
}

TEST_CASE("what the human answers about a song to come reaches the agent in it", "[live][host][messages]") {
  LiveScope live;
  live.actAs("default");
  const bool open = GENERATE(true, false);  // there is a song before it, or no host yet
  std::optional<LiveHost> host;
  std::optional<Client> agent;
  live::Said said;
  if (open) {
    host.emplace("default");
    agent.emplace(*host);
    agent->call("project.new", {{"name", "Mar"}});
    agent->call("track.add");
    agent->call("live.say", {{"message", "Vou começar a Neblina"}, {"song", "Neblina"}});
    agent->call("project.new", {{"name", "Neblina"}, {"discard", true}});
  } else {
    said.by = "composer";
    said.keys = live::identityFromNames("default", "Neblina").keys;
    said.instance = "default";
    said.title = "Neblina";
    said.text = "Vou começar a Neblina";
    live::tell(said, {});
  }
  // They see the sentence, in whatever song it is just now, and say what they think.
  const live::View view = live::LiveReader().read();
  const auto shown = std::find_if(view.songs.begin(), view.songs.end(), [](const live::Song& song) { return song.saidText == "Vou começar a Neblina"; });
  REQUIRE(shown != view.songs.end());
  live::Message stop;
  stop.by = "Felipe";
  stop.keys = shown->keys;
  stop.text = "Sem bateria";
  stop.stop = true;
  live::send(stop);
  if (!open) {
    host.emplace("default");
    agent.emplace(*host);
    // It has not begun to work on any song: the first command that does is refused.
    host->session.newProject({.name = "Neblina"});
  }
  REQUIRE(waitFor([&] { return live::identity().title == "Neblina"; }));
  CHECK_THAT(expectError([&] { agent->call("track.add"); }).what(), ContainsSubstring("Sem bateria"));
  REQUIRE(agent->call("live.messages")["messages"].size() == 1);
  CHECK_NOTHROW(agent->call("track.add"));
}

TEST_CASE("a stop ends the recording that an agent makes, not one of the human's",
          "[live][host][messages]") {
  LiveScope live;
  LiveHost host("ni-samuel-violinos");

  SECTION("the agent is told why") {
    Background render(host, {"agent", "composer"}, "render", {{"file", "D:/take/violinos.wav"}});
    REQUIRE(host.engine.waitUntilRendering());
    tellAgents("Pare: está no tom errado", /*stop=*/true);
    render.join();
    REQUIRE(render.error);
    CHECK(render.error->code == errc::state);
    CHECK_THAT(render.error->what(), ContainsSubstring("Pare: está no tom errado"));
    CHECK(host.engine.exportStatus().outcome == "cancelled");
    CHECK(eventsOf({{"log", host.link->log().since(0)}}).empty());
  }
  SECTION("also when it has read it meanwhile, beside the export") {
    Background render(host, {"agent", "composer"}, "render", {{"file", "D:/take/violinos.wav"}});
    REQUIRE(host.engine.waitUntilRendering());
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    live::Message stop;
    stop.id = tellAgents("Pare: está no tom errado", /*stop=*/true).id;
    live::markRead({stop.id}, "composer");
    render.join();
    REQUIRE(render.error);
    CHECK(render.error->code == errc::state);
    CHECK_THAT(render.error->what(), ContainsSubstring("está no tom errado"));
    CHECK_THAT(render.error->hint, ContainsSubstring("cancelled"));
    // It knows, and may record again: this one is begun after it.
    Background again(host, {"agent", "composer"}, "render", {{"file", "D:/take/violinos.wav"}});
    REQUIRE(host.engine.waitUntilRendering());
    for (const double beat : {4.0, 5.0}) {
      host.engine.moveTo(beat);
      REQUIRE(
          waitFor([&] { return host.status().value("/export/beat"_json_pointer, 0.0) == beat; }));
    }
    CHECK_FALSE(host.engine.exportStatus().cancelling);
    host.engine.release();
    again.join();
    CHECK_FALSE(again.error);
  }
  SECTION("a message without stop lets it end") {
    Background render(host, {"agent", "composer"}, "render", {{"file", "D:/take/violinos.wav"}});
    REQUIRE(host.engine.waitUntilRendering());
    tellAgents("Bonito!");
    // Two looks of the host at its export: the second began after the message was there.
    for (const double beat : {4.0, 5.0}) {
      host.engine.moveTo(beat);
      REQUIRE(
          waitFor([&] { return host.status().value("/export/beat"_json_pointer, 0.0) == beat; }));
    }
    CHECK_FALSE(host.engine.exportStatus().cancelling);
    host.engine.release();
    render.join();
    CHECK_FALSE(render.error);
  }
  SECTION("the human's goes on") {
    Client agent(host);
    agent.call("track.add");
    Background render(host, {"human", "Felipe"}, "render", {{"file", "D:/mix.wav"}});
    REQUIRE(host.engine.waitUntilRendering());
    tellAgents("Pare", /*stop=*/true);
    for (const double beat : {4.0, 5.0}) {
      host.engine.moveTo(beat);
      REQUIRE(
          waitFor([&] { return host.status().value("/export/beat"_json_pointer, 0.0) == beat; }));
    }
    CHECK(host.engine.exportStatus().active);
    CHECK_FALSE(host.engine.exportStatus().cancelling);
    host.engine.release();
    render.join();
    CHECK_FALSE(render.error);
  }
}

TEST_CASE("what the human writes in the host's own window reaches the agent as well",
          "[live][host][messages]") {
  LiveScope live;
  LiveHost host("ni-samuel-violinos");
  Client agent(host);
  agent.call("track.add", {{"name", "Violinos"}});

  SECTION("a comment, with its place; reading comments is reading it") {
    const std::string id =
        host.human("comment.add", {{"track", "t1"}, {"message", "Mais suave aqui"}})["id"];
    host.human("comment.add",
               {{"track", "t1"}, {"message", "Lembrar da letra"}, {"assignee", "human"}});
    agent.call("track.list");
    REQUIRE(agent.messages() == "m1");
    const json message = agent.heard[0]["messages"][0];
    CHECK(message["text"] == "Mais suave aqui");
    CHECK(message["comment"] == id);
    CHECK_THAT(message["about"].get<std::string>(), ContainsSubstring("Violinos"));
    CHECK(live::messages()[0].keys ==
          std::vector<std::string>{"instance:ni-samuel", "song:samuel"});

    // The list has the comment, not the answers to it.
    host.human("comment.reply", {{"id", id}, {"message", "Também no refrão"}});
    agent.call("comment.list");
    CHECK(agent.messages() == "m2");
    agent.call("comment.get", {{"id", id}});
    CHECK(agent.heard.empty());
    CHECK(live::unread(live::messages(), "composer").empty());
  }
  SECTION("whoever answers it has read it only if it was told") {
    const std::string id =
        host.human("comment.add", {{"track", "t1"}, {"message", "Mais suave aqui"}})["id"];
    SECTION("before") {
      agent.call("track.list");
      REQUIRE(agent.messages() == "m1");
      agent.call("comment.resolve", {{"id", id}, {"resolution", "Mais suave agora"}});
      CHECK(agent.heard.empty());
      CHECK(live::unread(live::messages(), "composer").empty());
      SECTION("what the human says to it later is told as well") {
        host.human("comment.reply", {{"id", id}, {"message", "Ainda forte"}});
        agent.call("track.list");
        REQUIRE(agent.messages() == "m2");
        CHECK(agent.heard[0]["messages"][0]["text"] == "Ainda forte");
      }
    }
    SECTION("or not yet") {
      agent.call("comment.reply", {{"id", id}, {"message", "Vou ver isso"}});
      CHECK(agent.messages() == "m1");
      CHECK(live::unread(live::messages(), "composer").size() == 1);
    }
  }
  SECTION("a comment of the same id in another project is another comment") {
    const std::string id =
        host.human("comment.add", {{"track", "t1"}, {"message", "Mais suave aqui"}})["id"];
    const fs::path file = live::directory() / "messages" / "m1.json";
    json content = live::readObject(file);
    REQUIRE(content["instance"] == "ni-samuel-violinos");
    const bool saved = GENERATE(false, true);
    content["project"] = "1002-1";
    content["instance"] = "ni-samuel-violas";
    if (saved) content["folder"] = "d:/songs/k";
    live::writeObject(file, content);
    agent.call("comment.get", {{"id", id}});
    REQUIRE(agent.messages() == "m1");
    CHECK(agent.heard[0]["messages"][0]["instance"] == "ni-samuel-violas");
    CHECK(agent.call("live.messages")["messages"][0]["instance"] == "ni-samuel-violas");
  }
  SECTION("a project is the same one in another MaxDaw") {
    host.session.save(live.outside() / "k");
    const std::string id =
        host.human("comment.add", {{"track", "t1"}, {"message", "Mais suave aqui"}})["id"];
    const fs::path file = live::directory() / "messages" / "m1.json";
    REQUIRE(waitFor([&] { return host.status().value("dir", std::string()) != ""; }));
    json content = live::readObject(file);
    content["project"] = "1002-1";
    content["folder"] = live::folderKey(live.outside() / "k");
    live::writeObject(file, content);
    agent.call("comment.get", {{"id", id}});
    CHECK(agent.heard.empty());
  }
  SECTION("a short word is not read because it is part of others") {
    const std::string id =
        host.human("comment.add", {{"track", "t1"}, {"message", "Está no piano?"}})["id"];
    agent.call("comment.get", {{"id", id}});
    CHECK(agent.heard.empty());
    host.human("comment.reply", {{"id", id}, {"message", "no"}});
    agent.call("comment.list");
    CHECK(agent.messages() == "m2");
    agent.call("comment.get", {{"id", id}});
    CHECK(agent.heard.empty());
  }
  SECTION("looking at one comment is not reading another") {
    const std::string first =
        host.human("comment.add", {{"track", "t1"}, {"message", "Mais suave aqui"}})["id"];
    agent.call("comment.list");
    host.human("comment.add", {{"track", "t1"}, {"message", "E sem vibrato"}});
    agent.call("comment.get", {{"id", first}});
    CHECK(agent.messages() == "m2");
  }
  SECTION("the answer to what an agent asked") {
    const std::string id = agent.call(
        "comment.add",
        {{"track", "t1"}, {"message", "Arco ou pizzicato?"}, {"tags", {"question"}}})["id"];
    host.human("comment.reply", {{"id", id}, {"message", "Pizzicato"}});
    agent.call("track.list");
    REQUIRE(agent.messages() == "m1");
    CHECK(agent.heard[0]["messages"][0]["text"] == "Pizzicato");
  }
}

// --- the RPC notification -----------------------------------------------------------------------

TEST_CASE("what the human said travels before the response, whatever that is", "[live][rpc]") {
  const json notice = {
      {"messages", json::array({{{"id", "m3"}, {"text", "Violões mais à frente"}}})},
      {"hint", "Read it"}};
  RpcServer server(kToken, [&](const std::string& method, const json&) -> json {
    currentRpcProgress()(0.5, "half");
    const bool told = notifyRpcCaller(rpc::kHumanMethod, notice);
    if (method == "fails") throw CommandError(errc::state, "Not now", "Later");
    return {{"told", told}};
  });
  server.start();
  RpcClient client;
  client.connect(server.port(), kToken);

  SECTION("the client hands it over during the call, for every call") {
    std::vector<json> heard;
    std::vector<double> fractions;
    client.onHumanMessage([&](const json& what) { heard.push_back(what); });
    const auto progress = [&](double fraction, const std::string&) {
      fractions.push_back(fraction);
    };
    CHECK(client.call("works", json::object(), 0, progress) == json{{"told", true}});
    REQUIRE(heard.size() == 1);
    CHECK(heard[0]["messages"] == notice["messages"]);  // UTF-8 intact
    CHECK(heard[0]["hint"] == "Read it");
    CHECK(fractions == std::vector<double>{0.5});  // it is no progress

    const CommandError error = expectError([&] { client.call("fails"); });
    CHECK(error.code == errc::state);
    CHECK(error.hint == "Later");
    CHECK(heard.size() == 2);
  }
  SECTION("a client that does not know it gets just the result") {
    CHECK(client.call("works")["told"] == true);
    CHECK(client.call("works")["told"] == true);
  }
  SECTION("a listener that throws does not lose the result") {
    client.onHumanMessage([](const json&) { throw std::runtime_error("display broke"); });
    CHECK(client.call("works")["told"] == true);
  }
  SECTION("on the wire it names its request and is no response") {
    juce::StreamingSocket socket;
    REQUIRE(socket.connect("127.0.0.1", server.port(), 2000));
    const auto send = [&](const json& line) {
      const std::string data = line.dump() + "\n";
      REQUIRE(socket.write(data.data(), static_cast<int>(data.size())) ==
              static_cast<int>(data.size()));
    };
    send(rpc::makeRequest(0, rpc::kAuthMethod, {{"token", kToken}}));
    // Without an id there is nobody to tell.
    send({{"jsonrpc", "2.0"}, {"method", "fails"}});
    send(rpc::makeRequest("r1", "works", json::object()));
    std::string received;
    while (std::count(received.begin(), received.end(), '\n') < 4) {
      REQUIRE(socket.waitUntilReady(true, 5000) == 1);
      char chunk[4096];
      const int n = socket.read(chunk, sizeof(chunk), false);
      REQUIRE(n > 0);
      received.append(chunk, static_cast<std::size_t>(n));
    }
    std::vector<json> lines;
    for (const auto& line : juce::StringArray::fromLines(juce::String::fromUTF8(received.c_str())))
      if (line.isNotEmpty()) lines.push_back(json::parse(line.toStdString()));
    REQUIRE(lines.size() == 4);  // auth, progress, the human, the result
    CHECK(lines[1]["method"] == rpc::kProgressMethod);
    json params = notice;
    params["id"] = "r1";
    CHECK(lines[2] == json{{"jsonrpc", "2.0"}, {"method", "human"}, {"params", params}});
    CHECK(lines[3] == json{{"jsonrpc", "2.0"}, {"id", "r1"}, {"result", {{"told", true}}}});
  }
  SECTION("outside a request there is nobody to tell") {
    CHECK_FALSE(notifyRpcCaller(rpc::kHumanMethod, notice));
  }
}

// --- live.*
// ---------------------------------------------------------------------------------------

TEST_CASE("live.say tells the human a step, a part or the mix", "[live][commands]") {
  LiveScope live;
  CoreFixture f;
  const fs::path take = live.outside() / files::fromUtf8("violões.wav");
  files::writeTextAtomic(take, "a take");

  CHECK(
      f.run("live.say",
            {{"message", "  Vou gravar as cordas "}, {"next", " os metais "}, {"step", 3}, {"of", 8}, {"song", "Samuel"}}) ==
      json{{"song", "Samuel"}, {"window", false}});
  CHECK(
      f.run("live.say", {{"part", "Violões"}, {"file", files::toUtf8(take)}, {"song", "Samuel"}}) ==
      json{{"song", "Samuel"}, {"window", false}, {"part", "Violões"}});
  // An agent that works without a host just now hears here that there is something to read.
  tellAgents("Sem pressa");
  const json mixed =
      f.run("live.say", {{"mix", true}, {"file", files::toUtf8(take)}, {"song", "Samuel"}});
  CHECK(mixed["mix"] == true);
  CHECK(mixed["unread"] == json::array({"m1"}));

  std::vector<live::Said> said;
  for (const auto& file : live::jsonFiles(live.path() / "said"))
    said.push_back(live::saidFromJson(files::toUtf8(file.stem()), live::readObject(file)));
  std::sort(said.begin(), said.end(), [](const live::Said& a, const live::Said& b) {
    return a.step > b.step || (a.step == b.step && !a.mix && b.mix);
  });
  REQUIRE(said.size() == 3);
  CHECK(said[0].text == "Vou gravar as cordas");
  CHECK(said[0].next == "os metais");
  CHECK(said[0].step == 3);
  CHECK(said[0].of == 8);
  CHECK(said[0].by == "agent");
  CHECK(said[0].keys == kSamuel);
  CHECK(said[1].part == "Violões");
  // It is a copy: the agent may go on with its own file.
  files::writeTextAtomic(take, "the next take");
  CHECK(files::readText(said[1].audio) == "a take");
  CHECK(said[2].mix);

  const auto refused = [&](const json& params) {
    const CommandError error = expectError([&] { f.run("live.say", params); });
    CHECK_FALSE(error.hint.empty());
    return error.code;
  };
  const std::string file = files::toUtf8(take);
  CHECK(refused(json::object()) == errc::invalid);
  CHECK(refused({{"message", "   "}}) == errc::invalid);
  CHECK(refused({{"file", file}}) == errc::invalid);
  CHECK(refused({{"part", "Violas"}}) == errc::invalid);
  CHECK(refused({{"mix", true}}) == errc::invalid);
  CHECK(refused({{"mix", true}, {"part", "Violas"}, {"file", file}}) == errc::invalid);
  CHECK(refused({{"step", 0}}) == errc::invalid);
  CHECK(refused({{"message", std::string(4001, 'a')}}) == errc::invalid);
  CHECK(refused({{"part", "Violas"}, {"file", files::toUtf8(live.outside() / "none.wav")}}) ==
        errc::notFound);
  CHECK(live::jsonFiles(live.path() / "said").size() == 3);
}

TEST_CASE("live.tell, live.messages and live.reply are the conversation of a song",
          "[live][commands]") {
  LiveScope live;
  live.actAs("ni-samuel-violinos");
  CoreFixture f;
  CommandContext human{f.session, f.registry};
  human.setCaller({"human", "Felipe"});
  const auto say = [&](const json& params) { return f.registry.run(human, "live.tell", params); };

  CHECK(f.run("live.messages") == json{{"messages", json::array()}, {"text", "No message.\n"}});
  CHECK(expectError([&] { f.run("live.reply", {{"message", "Certo"}}); }).code == errc::notFound);
  CHECK(expectError([&] { say({{"message", " "}}); }).code == errc::invalid);
  CHECK(expectError([&] { say(json::object()); }).code == errc::invalid);

  const json said = say({{"message", "Mais suave"}, {"about", "Violinos, bars 5-8"}});
  CHECK(said["id"] == "m1");
  CHECK(said["song"] == "Samuel");
  CHECK_THAT(said["hint"].get<std::string>(), StartsWith("No MaxDaw works on it just now"));
  say({{"message", "Pare"}, {"stop", true}});
  say({{"message", "De outra música"}, {"song", "Cinzas"}});

  SECTION("the human who looks does not take them away from the agent") {
    CHECK(f.registry.run(human, "live.messages", json::object())["messages"].size() == 2);
    CHECK(live::messages()[0].read == 0);
    CHECK(f.run("live.messages")["messages"].size() == 2);
  }
  SECTION("reading them is once") {
    const json read = f.run("live.messages");
    CHECK(read["messages"] ==
          json::array({{{"id", "m1"},
                        {"text", "Mais suave"},
                        {"about", "Violinos, bars 5-8"}},
                       {{"id", "m2"}, {"text", "Pare"}, {"stop", true}}}));
    CHECK(read["text"] == "m1 (Violinos, bars 5-8): Mais suave\nm2 STOP: Pare\n");
    CHECK(f.run("live.messages")["messages"].empty());
    CHECK(f.run("live.messages", {{"all", true}})["messages"].size() == 2);
    CHECK(live::messages()[0].readBy == "agent");
    CHECK(live::messages()[2].read == 0);  // of another song
    // What another agent says is not taken for the human's.
    live::Message mixer;
    mixer.by = "mixer";
    mixer.byKind = "agent";
    mixer.keys = kSamuel;
    mixer.text = "Terminei";
    live::send(mixer);
    const json agents = f.run("live.messages");
    CHECK(agents["messages"][0]["by"] == "mixer");
    CHECK_THAT(agents["text"].get<std::string>(), ContainsSubstring(" from mixer: Terminei"));
    CHECK(f.run("live.messages", {{"song", "Cinzas"}})["messages"].size() == 1);
  }
  SECTION("an answer goes to the last one it knows of, or to the one it names") {
    // Nobody has told it anything yet.
    const CommandError unknown = expectError([&] { f.run("live.reply", {{"message", "Parei"}}); });
    CHECK(unknown.code == errc::notFound);
    CHECK_THAT(unknown.hint, ContainsSubstring("--id m2"));
    live::markDelivered({"m1"}, "agent");
    live::markDelivered({"m2"}, "mixer");
    CHECK(f.run("live.reply", {{"message", "Certo: mais suave"}}) ==
          json{{"id", "m1"}, {"unread", {"m2"}}});
    CHECK(f.run("live.reply", {{"message", "Parei"}, {"id", "m2"}}) == json{{"id", "m2"}});
    CHECK(f.run("live.reply", {{"message", "De vez"}})["id"] == "m2");
    // Those are all the human's own.
    CHECK(expectError([&] {
            f.registry.run(human, "live.reply", {{"message", "Espera"}});
          }).code == errc::notFound);
    CHECK(live::unread(live::messages(kSamuel), "agent").empty());
    const json all = f.run("live.messages", {{"all", true}});
    CHECK(all["messages"][0]["replies"] ==
          json::array({{{"by", "agent"}, {"text", "Certo: mais suave"}}}));
    CHECK_THAT(all["text"].get<std::string>(), ContainsSubstring("\n  agent: Parei\n"));
    CHECK(expectError([&] { f.run("live.reply", {{"message", "Certo"}, {"id", "m9"}}); }).code ==
          errc::notFound);
    CHECK(expectError([&] { f.run("live.reply", {{"message", "Certo"}, {"id", "../m1"}}); }).code ==
          errc::notFound);
    CHECK(expectError([&] { f.run("live.reply", {{"message", ""}, {"id", "m1"}}); }).code ==
          errc::invalid);
  }
}

TEST_CASE("live.messages marks only what it shows as read", "[live][commands]") {
  LiveScope live;
  live.actAs("ni-samuel-violinos");
  CoreFixture f;
  for (int i = 0; i < 22; ++i)
    tellAgents("Ideia " + std::to_string(i + 1), /*stop=*/i == 0);
  const json first = f.run("live.messages");
  REQUIRE(first["messages"].size() == 20);
  // The oldest first: they may say what the others mean, or that the work is to stop.
  CHECK(first["messages"][0]["id"] == "m1");
  CHECK(first["messages"][19]["id"] == "m20");
  const json second = f.run("live.messages");
  REQUIRE(second["messages"].size() == 2);
  CHECK(second["messages"][0]["id"] == "m21");
  CHECK(f.run("live.messages", {{"all", true}})["messages"][19]["id"] == "m22");
}

TEST_CASE("live.messages is not read by whoever has taken the call back", "[live][commands]") {
  LiveScope live;
  live.actAs("ni-samuel-violinos");
  CoreFixture f;
  bool wanted = true;
  f.context.setWanted([&] { return wanted; });
  tellAgents("Mais suave");
  wanted = false;
  f.run("live.messages");
  CHECK(live::messages()[0].read == 0);
  live::markRead({"m1"}, "agent");
  const auto began = std::chrono::steady_clock::now();
  f.run("live.messages", {{"wait", 20}});
  CHECK(std::chrono::steady_clock::now() - began < std::chrono::seconds(5));
}

TEST_CASE("a song that was never named is meant by the title under which it is seen",
          "[live][commands]") {
  LiveScope live;
  CoreFixture f;
  const fs::path folder = live.outside() / files::fromUtf8("Coração");
  const live::Identity project =
      live::identityOfProject(live::identityFromNames("opus", {}), folder, "Coração valente");
  json status = hostStatus(currentProcessId(), project);
  status["startedAt"] = processStartTime(currentProcessId());
  writeHost(status);
  CommandContext human{f.session, f.registry};
  human.setCaller({"human", "Felipe"});
  const json said = f.registry.run(human, "live.tell",
                                   {{"message", "Mais suave"}, {"song", "coração VALENTE"}});
  CHECK_FALSE(said.contains("hint"));
  CHECK(live::messages(project.keys).size() == 1);

  // What is open where the human writes is not the song they mean.
  live.actAs("ni-samuel-violinos");
  f.registry.run(human, "live.tell", {{"message", "Mais lento"}, {"song", "Coração valente"}});
  CHECK(live::messages(project.keys).size() == 2);
  CHECK(live::messages(kSamuel).empty());
}

namespace {

// Takes what it is asked for, as the window does; whether it runs is said by viewer.json.
class OpenWindow {
 public:
  ~OpenWindow() { stop(); }
  std::vector<json> asked() {
    stop();
    return asked_;
  }

 private:
  void stop() {
    ended_ = true;
    if (thread_.joinable()) thread_.join();
  }
  std::vector<json> asked_;
  std::atomic<bool> ended_{false};
  std::thread thread_{[this] {
    while (!ended_) {
      for (json& one : live::takeRequests()) asked_.push_back(std::move(one));
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
  }};
};

}  // namespace

TEST_CASE("live.set, live.show and live.listen are for the window", "[live][commands]") {
  LiveScope live;
  live.actAs("ni-samuel-violinos");
  CoreFixture f;
  live::writeViewer(false);  // this process is the window: these commands would start one

  CHECK(f.run("live.set") ==
        json{{"sound", false}, {"withSong", false}, {"volume", 0.8}, {"automatic", true}, {"onTop", false}});
  CHECK(f.run("live.set", {{"sound", true}, {"volume", 0.5}})["sound"] == true);
  CHECK(f.run("live.set", {{"automatic", false}}) ==
        json{{"sound", true}, {"withSong", false}, {"volume", 0.5}, {"automatic", false}, {"onTop", false}});
  CHECK(expectError([&] { f.run("live.set", {{"volume", 1.5}}); }).code == errc::invalid);
  CHECK(live::settings().volume == 0.5);

  // Who asks for the window has opened it again.
  live::changeSettings([](live::Settings& settings) { settings.closedAt = live::nowMs(); });
  {
    OpenWindow window;
    CHECK(f.run("live.show") == json{{"started", false}});
    CHECK(window.asked() == std::vector<json>{{{"do", "show"}, {"by", "agent"}}});
  }
  CHECK(live::settings().closedAt == 0);

  CHECK(f.run("live.listen") == json{{"asked", "song"}});
  CHECK(live::takeRequests() ==
        std::vector<json>{
            {{"do", "listen"}, {"what", "song"}, {"keys", {"instance:ni-samuel", "song:samuel"}}}});
  f.run("live.listen", {{"what", "now"}, {"song", "Cinzas"}});
  CHECK(live::takeRequests() ==
        std::vector<json>{{{"do", "listen"}, {"what", "now"}, {"keys", {"song:cinzas"}}}});
  // As the lines of the window do: some instruments only, or all but some.
  f.run("live.listen", {{"song", "Cinzas"}, {"only", {"Violas", "Oboé"}}});
  CHECK(live::takeRequests() ==
        std::vector<json>{{{"do", "listen"}, {"what", "song"}, {"keys", {"song:cinzas"}}, {"only", {"Violas", "Oboé"}}}});
  f.run("live.listen", {{"song", "Cinzas"}, {"without", {"Trompas"}}});
  CHECK(live::takeRequests() ==
        std::vector<json>{{{"do", "listen"}, {"what", "song"}, {"keys", {"song:cinzas"}}, {"without", {"Trompas"}}}});
  CHECK(expectError([&] { f.run("live.listen", {{"only", {"Violas"}}, {"without", {"Trompas"}}}); }).code == errc::invalid);
  // A recording is heard as it is.
  CHECK(expectError([&] { f.run("live.listen", {{"what", "recording"}, {"only", {"Violas"}}}); }).code == errc::invalid);
  CHECK(f.run("live.listen", {{"stop", true}}) == json{{"stopped", true}});
  CHECK(live::takeRequests() == std::vector<json>{{{"do", "stop"}}});
  CHECK(expectError([&] { f.run("live.listen", {{"what", "everything"}}); }).code == errc::invalid);
  CHECK(live::takeRequests().empty());
}

TEST_CASE("no icon on the desktop opens another live folder than the user's", "[live][commands]") {
  LiveScope live;  // has one of its own
  CoreFixture f;
  REQUIRE_FALSE(live::isUsersDirectory());
  REQUIRE(live::shortcutFile().empty());  // else this would change the desktop of whoever runs it
  for (const bool remove : {false, true}) {
    const CommandError error = expectError([&] { f.run("live.shortcut", {{"remove", remove}}); });
    CHECK(error.code == errc::state);
    CHECK_THAT(error.what(), ContainsSubstring("MAXDAW_LIVE_DIR"));
  }
}

TEST_CASE("the window of 0.4.0 that is still open is told from this one", "[live][commands]") {
  LiveScope live;
  live.actAs("ni-samuel-violinos");
  CoreFixture f;
  live::writeViewer(false);
  json viewer = live::readObject(live::directory() / "viewer.json");
  viewer["version"] = "0.4.0";
  live::writeObject(live::directory() / "viewer.json", viewer);

  {
    OpenWindow window;
    const json shown = f.run("live.show");
    CHECK(shown["started"] == false);
    CHECK_THAT(shown["note"].get<std::string>(), StartsWith("The window that is open is that of MaxDaw 0.4.0."));
  }
  // It would play all of them, and nobody would know.
  CHECK(expectError([&] { f.run("live.listen", {{"only", {"Violas"}}}); }).code == errc::state);
  CHECK(expectError([&] { f.run("live.listen", {{"without", {"Violas"}}}); }).code == errc::state);
  CHECK(expectError([&] { f.run("live.set", {{"withSong", true}}); }).code == errc::state);
  CHECK(live::takeRequests().empty());
  CHECK(f.run("live.listen") == json{{"asked", "song"}});
  CHECK(f.run("live.set", {{"sound", true}})["sound"] == true);
  // That one does not write it. Unless it is said here it is as the human chose it in the window.
  const auto saysIt = [] { return live::readObject(live::directory() / "settings.json").contains("withSong"); };
  CHECK_FALSE(saysIt());
  f.run("live.set", {{"withSong", false}});
  CHECK(saysIt());
}

TEST_CASE("live.status tells each song in a line", "[live][commands]") {
  LiveScope live;
  live.actAs("ni-samuel-violinos");
  CoreFixture f;
  CHECK(f.run("live.status")["songs"].empty());
  CHECK_THAT(f.run("live.status")["text"].get<std::string>(), StartsWith("No agent"));

  f.run("live.say", {{"message", "Escrevo as violas"}, {"step", 2}, {"of", 5}});
  tellAgents("Mais suave");
  const json status = f.run("live.status");
  CHECK(status["window"] == false);
  REQUIRE(status["songs"].size() == 1);
  const json song = status["songs"][0];
  CHECK(song["song"] == "Samuel");
  CHECK(song["running"] == false);
  CHECK(song["said"]["text"] == "Escrevo as violas");
  CHECK(song["said"]["step"] == 2);
  CHECK(song["said"]["of"] == 5);
  CHECK(song["unreadMessages"] == 1);
  CHECK(status["text"] == "Samuel: nothing is running; step 2/5; \"Escrevo as violas\"\n");
}

TEST_CASE("with MAXDAW_LIVE=off the live commands say so and write nothing", "[live][commands]") {
  LiveScope live;
  const ScopedVariable off("MAXDAW_LIVE", "off");
  CoreFixture f;
  const std::vector<std::pair<std::string, json>> commands = {
      {"live.say", {{"message", "Oi"}}},   {"live.tell", {{"message", "Oi"}}},
      {"live.reply", {{"message", "Oi"}}}, {"live.messages", json::object()},
      {"live.set", {{"sound", true}}},     {"live.show", json::object()},
      {"live.listen", json::object()},     {"live.shortcut", json::object()}};
  for (const auto& [name, params] : commands) {
    INFO(name);
    const CommandError error =
        expectError([&, &command = name, &given = params] { f.run(command, given); });
    CHECK(error.code == errc::state);
    CHECK_THAT(error.what(), ContainsSubstring("MAXDAW_LIVE=off"));
  }
  CHECK_FALSE(fs::exists(live.path()));
}

// --- the copies of recordings -----------------------------------------------------------------

TEST_CASE("a recording is on disk while it is made, and described when it is done",
          "[live][recording]") {
  LiveScope live;
  live.actAs("ni-samuel-violinos");
  live::writeViewer(false);
  live::RecordingWriter writer;
  CHECK_FALSE(writer.running().has_value());
  RenderMonitor::Recording violins = recordingOf("k", {"k"});
  violins.startSec = 4;
  violins.seconds = 1;
  writer.recordingBegins(violins);
  writer.flush();
  // Its instrument settles, for a minute maybe: there is nothing to hear yet.
  REQUIRE(writer.running().has_value());
  CHECK(writer.running()->what == "Violinos");
  CHECK(writer.running()->id.empty());
  play(writer, 12000, 0.0F);
  writer.flush();
  REQUIRE(recorded(".part").size() == 1);
  const fs::path part = recorded(".part")[0];
  // Whoever wants to hear it meanwhile finds it.
  REQUIRE(writer.running().has_value());
  CHECK(writer.running()->id + ".part" == files::toUtf8(part.filename()));
  CHECK(writer.running()->what == "Violinos");
  CHECK(writer.running()->alone);
  CHECK(writer.running()->startSec == 4.0);
  CHECK(writer.running()->seconds == 1.0);
  const auto before = fs::file_size(part);
  play(writer, 24000, -0.25F);
  writer.flush();
  CHECK(fs::file_size(part) > before + 100000);
  CHECK(recorded(".wav").empty());
  CHECK(recorded(".json").empty());  // the window does not take it for a finished one

  play(writer, 12000, 0.00001F);  // what sample players leave is silence
  const std::string id = writer.running()->id;
  writer.recordingEnds("D:/take/violinos.wav");
  CHECK_FALSE(writer.running().has_value());
  writer.flush();
  CHECK(recorded(".part").empty());
  REQUIRE(recorded(".wav").size() == 1);
  REQUIRE(recorded(".json").size() == 1);

  const std::vector<std::uint8_t> wav = files::readBytes(recorded(".wav")[0]);
  constexpr std::uint32_t kDataBytes = 48000 * 8;
  REQUIRE(wav.size() == 44 + kDataBytes);
  const std::string text(wav.begin(), wav.begin() + 44);
  CHECK(text.substr(0, 4) == "RIFF");
  CHECK(valueAt<std::uint32_t>(wav, 4) == wav.size() - 8);
  CHECK(text.substr(8, 8) == "WAVEfmt ");
  CHECK(valueAt<std::uint16_t>(wav, 20) == 3);  // float
  CHECK(valueAt<std::uint16_t>(wav, 22) == 2);
  CHECK(valueAt<std::uint32_t>(wav, 24) == 48000);
  CHECK(valueAt<std::uint16_t>(wav, 34) == 32);
  CHECK(text.substr(36, 4) == "data");
  CHECK(valueAt<std::uint32_t>(wav, 40) == kDataBytes);
  CHECK(valueAt<float>(wav, 44 + 11999 * 8) == 0.0F);
  CHECK(valueAt<float>(wav, 44 + 12000 * 8 + 4) == -0.25F);

  const json what = live::readObject(recorded(".json")[0]);
  CHECK(what["what"] == "Violinos");
  CHECK(what["mix"] == false);  // one instrument alone is a take
  CHECK(what["by"] == "composer");
  CHECK(what["title"] == "Samuel");
  CHECK(what["keys"] == json::array({"instance:ni-samuel", "song:samuel"}));
  CHECK(what["audio"] == files::toUtf8(recorded(".wav")[0].filename()));
  CHECK(what["source"] == "D:/take/violinos.wav");
  CHECK(what["seconds"] == 1.0);
  CHECK(what["startSec"] == 4.0);
  CHECK(recorded(".wav")[0].stem() == fs::path(id));  // the same name, for who follows it
  CHECK(what["soundFrom"] == 0.25);
  CHECK(what["soundTo"] == 0.75);
  CHECK(what["peak"] == 0.25);
  CHECK(what["endBeat"] == 16.0);
}

TEST_CASE("a recording is called after what sounds in it", "[live][recording]") {
  LiveScope live;
  live::writeViewer(false);
  live::RecordingWriter writer;
  const auto record = [&](const RenderMonitor::Recording& recording) {
    std::error_code ec;
    fs::remove_all(live::recordingsDirectory(), ec);
    writer.recordingBegins(recording);
    play(writer, 512, 0.5F);
    writer.recordingEnds("D:/x.wav");
    writer.flush();
    REQUIRE(recorded(".json").size() == 1);
    const json what = live::readObject(recorded(".json")[0]);
    const auto about = writer.lastTo("D:/x.wav");
    REQUIRE(about.has_value());
    CHECK(about->mix == (what["mix"] == true));
    CHECK(about->alone == (what["alone"] == true));
    CHECK(about->what == what["what"].get<std::string>());
    return what["what"].get<std::string>() + (what["mix"] == true ? " (mix)" : "");
  };

  const auto isAlone = [&] { return writer.lastTo("D:/x.wav")->alone; };
  live.actAs("ni-samuel-cordas");
  CHECK(record(recordingOf("k", {"Violas", "Cellos"})) == "Violas and Cellos (mix)");
  CHECK_FALSE(isAlone());
  CHECK(record(recordingOf("Samuel", {"k"})) == "Cordas");
  CHECK(isAlone());
  RenderMonitor::Recording some = recordingOf("Samuel", {"Violas", "Cellos"});
  some.wholeSong = false;
  CHECK(record(some) == "Violas and Cellos");
  CHECK_FALSE(isAlone());  // whatever part the host is about
  live.actAs("abc");
  CHECK(record(recordingOf("Samuel", {"k"})) == "Samuel (mix)");
  CHECK(record(recordingOf("k", {"k"})) == "abc");
  // One project for each instrument of a song that the agent has named.
  live.actAs("default", "Samuel");
  CHECK(record(recordingOf("Violinos", {"Violinos"})) == "Violinos");
  CHECK_THAT(record(recordingOf("samuel", {"Piano"})), ContainsSubstring("(mix)"));
  CHECK_THAT(record(recordingOf("Violinos", {"Violinos", "Violas"})), ContainsSubstring("(mix)"));
}

TEST_CASE("it is known whether the song is mixed or some of its instruments recorded", "[live][recording]") {
  LiveScope live;
  live::RecordingWriter writer;
  const auto isOfSong = [&](RenderMonitor::Recording recording, std::size_t tracks) {
    recording.everything = true;
    recording.tracks = tracks;
    writer.recordingBegins(recording);
    const bool found = writer.running()->ofSong;
    writer.recordingEnds("D:/x.wav");
    CHECK_FALSE(writer.running().has_value());
    return found;
  };
  RenderMonitor::Recording two = recordingOf("k", {"Violas", "Cellos"});
  RenderMonitor::Recording bars = two;
  bars.wholeSong = false;
  RenderMonitor::Recording one = recordingOf("k", {"Violas"});

  live.actAs("default", "Samuel");
  CHECK(isOfSong(two, 2));
  CHECK(isOfSong(bars, 38));
  CHECK_FALSE(isOfSong(one, 38));
  CHECK(isOfSong(recordingOf("Samuel", {"Final"}), 1));  // the song in one track, to be mastered
  // The rest of the song was muted to record them; of many that sound, some are left out of a mix.
  RenderMonitor::Recording few = recordingOf("Samuel", {"Violas"});
  few.leftOut = 37;
  CHECK_FALSE(isOfSong(few, 38));
  few.sounding = {"Violas", "Cellos", "Baixo"};
  CHECK_FALSE(isOfSong(few, 38));
  few.leftOut = 3;
  CHECK(isOfSong(few, 6));
  few.sounding = {"Violas"};
  few.leftOut = 1;
  CHECK_FALSE(isOfSong(few, 2));
  few.sounding = {"Violinos I", "Violinos II", "Violas", "Cellos", "Contrabaixos"};
  few.leftOut = 33;
  CHECK_FALSE(isOfSong(few, 38));
  few.leftOut = 6;
  CHECK(isOfSong(few, 11));
  // A project of its own for a section.
  CHECK_FALSE(isOfSong(recordingOf("Cordas", {"Violas", "Cellos"}), 2));
  // Some that are tried together.
  bars.sounding = {"Violas", "Cellos", "Baixo"};
  writer.recordingBegins(bars);
  CHECK_FALSE(writer.running()->ofSong);
  writer.recordingEnds("D:/x.wav");

  // A host that is about something counts as the song when it has enough of it...
  live.actAs("ni-samuel-colu");
  CHECK(isOfSong(two, 4));
  CHECK_FALSE(isOfSong(two, 3));
  CHECK(isOfSong(recordingOf("Samuel", {"Rhodes", "Bass", "Drums"}), 3));
  live.actAs("opus", "Samuel");
  CHECK(isOfSong(recordingOf("Samuel", {"Rhodes", "Bass", "Drums"}), 3));
  CHECK_FALSE(isOfSong(recordingOf("k", {"Rhodes", "Bass", "Drums"}), 3));
  // ... unless that is a section, or an instrument, also when its project is called like the song.
  live.actAs("ni-samuel-cordas");
  CHECK_FALSE(isOfSong(two, 5));
  two.project = "Samuel";
  CHECK_FALSE(isOfSong(two, 5));
  // But names are given early, and all of the song can come together there.
  live.actAs("samuel-piano");
  CHECK(isOfSong(recordingOf("k", {"Piano", "Melodia", "Baixo", "Pads"}), 4));
  CHECK(isOfSong(recordingOf("k", {"Fl", "Ob", "Cl", "Fg", "Hn", "Tpt", "Tbn", "Timp", "Vln 1", "Vln 2", "Vla", "Vc", "Cb", "Piano"}), 14));
  CHECK_FALSE(isOfSong(recordingOf("k", {"Piano", "Rhodes", "Drums", "Melodia"}), 4));
  live.actAs("ni-samuel-cordas");
  CHECK_FALSE(isOfSong(recordingOf("k", {"Legato", "Tremolo", "Sustain", "Vln 1"}), 4));  // names that say nothing count for nobody
  // A name of a song can end like that of an instrument.
  const RenderMonitor::Recording beat = recordingOf("Lofi Beat", {"Kick", "Snare", "Hat", "Perc", "Bass", "Rhodes"});
  live.actAs("lofi-beat");
  CHECK(isOfSong(beat, 6));
  CHECK_FALSE(isOfSong(recordingOf("Lofi Beat", {"Kick", "Snare", "Hat", "Perc"}), 4));
  live.actAs("epic-strings", "Epic Strings");
  CHECK(isOfSong(recordingOf("Epic Strings", {"Violins", "Violas"}), 2));
}

TEST_CASE("an instrument that is recorded with the others muted is not kept as the song", "[live][recording]") {
  LiveScope live;
  live.actAs("default", "Samuel");
  live::RecordingWriter writer;
  RenderMonitor::Recording recording = recordingOf("Samuel", {"Violas"});
  const auto isMix = [&](std::size_t leftOut) {
    recording.leftOut = leftOut;
    writer.recordingBegins(recording);
    writer.recordingEnds("D:/x.wav");
    return writer.lastTo("D:/x.wav")->mix;
  };
  CHECK(isMix(0));
  CHECK_FALSE(isMix(37));
  recording.sounding = {"Violas", "Cellos", "Piano", "Flauta", "Harpa"};
  CHECK(isMix(10));
  CHECK_FALSE(isMix(33));
}

TEST_CASE("a recording that came to nothing leaves no file", "[live][recording]") {
  LiveScope live;
  live::writeViewer(false);
  const auto writer = std::make_unique<live::RecordingWriter>();
  writer->recordingBegins(recordingOf("Samuel", {"Violas"}));
  play(*writer, 4800, 0.5F);

  SECTION("the export was cancelled or failed") {
    writer->recordingEnds({});
  }
  SECTION("nothing sounds in it") {
    writer->recordingEnds({});
    writer->recordingBegins(recordingOf("Samuel", {"Violas"}));
    play(*writer, 4800, 0.00001F);
    writer->recordingEnds("D:/x.wav");
  }
  SECTION("the folder goes away under it, and the next one is kept") {
    writer->recordingEnds({});
    writer->flush();
    fs::remove_all(live::recordingsDirectory());
    files::writeTextAtomic(live::recordingsDirectory(), "a file where the folder should be");
    writer->recordingBegins(recordingOf("Samuel", {"Violas"}));
    play(*writer, 4800, 0.5F);
    writer->recordingEnds("D:/x.wav");
    writer->flush();
    fs::remove(live::recordingsDirectory());
    writer->recordingBegins(recordingOf("Samuel", {"Violas"}));
    play(*writer, 4800, 0.5F);
    writer->recordingEnds("D:/y.wav");
    writer->flush();
    REQUIRE(recorded(".json").size() == 1);
    CHECK(live::readObject(recorded(".json")[0])["source"] == "D:/y.wav");
    fs::remove(recorded(".json")[0]);
    fs::remove(recorded(".wav")[0]);
  }
  writer->flush();
  CHECK(recorded(".part").empty());
  CHECK(recorded(".wav").empty());
  CHECK(recorded(".json").empty());
}

TEST_CASE("a host that ends in the middle of a recording takes it with it", "[live][recording]") {
  LiveScope live;
  live::writeViewer(false);
  {
    live::RecordingWriter writer;
    writer.recordingBegins(recordingOf("Samuel", {"Violas"}));
    play(writer, 4800, 0.5F);
    writer.flush();
    CHECK(recorded(".part").size() == 1);
  }
  CHECK(fs::is_empty(live::recordingsDirectory()));
}

TEST_CASE("recordings are copied only for a window that runs when they begin",
          "[live][recording]") {
  LiveScope live;
  live::RecordingWriter writer;
  writer.recordingBegins(recordingOf("Samuel", {"Violas"}));
  play(writer, 4800, 0.5F);
  live::writeViewer(false);
  play(writer, 4800, 0.5F);
  writer.recordingEnds("D:/x.wav");
  writer.flush();
  CHECK_FALSE(fs::exists(live::recordingsDirectory()));  // half a take is none

  writer.recordingBegins(recordingOf("Samuel", {"Violas"}));
  play(writer, 4800, 0.5F);
  live::removeViewer();
  writer.recordingEnds("D:/y.wav");
  writer.flush();
  CHECK(recorded(".wav").size() == 1);
}

TEST_CASE("a recording that the drive has no room for is not copied", "[live][recording]") {
  LiveScope live;
  live::writeViewer(false);
  live::RecordingWriter writer;
  RenderMonitor::Recording endless = recordingOf("Samuel", {"Violas", "Cellos"});
  endless.sampleRate = 48000;
  endless.seconds = 1e12;
  writer.recordingBegins(endless);
  play(writer, 4800, 0.5F);
  writer.recordingEnds("D:/x.wav");
  writer.flush();
  CHECK_FALSE(fs::exists(live::recordingsDirectory()));
  REQUIRE(writer.lastTo("D:/x.wav").has_value());  // what it was is known all the same
  CHECK(writer.lastTo("D:/x.wav")->mix);
}

// --- the copy of the project
// ------------------------------------------------------------------------

TEST_CASE("a copy to listen to has the sounds of now and the audio where it is",
          "[live][session]") {
  TempDir temp;
  const fs::path song = temp.path() / files::fromUtf8("Canção");
  const fs::path media = temp.path() / "ssd";
  files::createDirectories(media);
  Sounds sounds;
  Session session;
  session.setMediaRootSource([&] { return media; });
  session.setPluginStateStore(&sounds);
  session.newProject(makeRichProject());
  const std::string piano = session.project().tracks[1].instrument->id;
  const std::string bus = session.project().tracks[0].fx[0].id;
  const std::string master = session.project().master.fx[0].id;
  sounds.live = {{piano, {1, 2, 3}}, {master, {7, 7}}};
  session.save(song);
  files::createDirectories(session.mediaDirectory() / "audio");
  files::writeTextAtomic(session.mediaDirectory() / "audio" / "vox.wav", "the take");
  session.transact("edit", [](Project& project) { project.tracks[1].name = "Piano novo"; });
  // Since it was saved: another sound, and a plugin that is not there any more.
  sounds.live = {{piano, {4, 5, 0, 255}}};

  struct Counter final : Session::Listener {
    void projectChanged(const ChangeSet&, const Project&) override { ++calls; }
    int calls = 0;
  } counter;
  session.addListener(&counter);
  REQUIRE_FALSE(session.project().media.empty());
  const Project before = session.project();
  const auto onDisk = filesBelow(temp.path());

  const Session::Copy copy = session.copyToListen();
  CHECK(copy.missing.empty());
  CHECK(copy.project.media.empty());
  CHECK(copy.project.tracks[1].name == "Piano novo");
  const Clip& vox = copy.project.tracks[1].clips[1];
  CHECK(files::fromUtf8(vox.file).is_absolute());
  CHECK(files::readText(files::fromUtf8(vox.file)) == "the take");
  CHECK(copy.states ==
        std::map<std::string, Sounds::Bytes>{{"plugin-state/" + piano + ".bin", {4, 5, 0, 255}},
                                             {"plugin-state/" + master + ".bin", {7, 7}}});
  CHECK(copy.project.findSlot(piano).slot->state == "plugin-state/" + piano + ".bin");
  CHECK(copy.project.findSlot(bus).slot->state.empty());

  // The project that is worked on has not noticed.
  CHECK(session.project() == before);
  CHECK(session.isDirty());
  CHECK(session.undoLabels() == std::vector<std::string>{"edit"});
  CHECK(counter.calls == 0);
  CHECK(filesBelow(temp.path()) == onDisk);
  session.removeListener(&counter);

  // Another MaxDaw plays the same from it.
  copy.write(temp.path() / "listen");
  Sounds others;
  Session other;
  other.setPluginStateStore(&others);
  other.load(temp.path() / "listen");
  CHECK(others.restored ==
        std::map<std::string, Sounds::Bytes>{{piano, {4, 5, 0, 255}}, {master, {7, 7}}});
  CHECK(files::readText(other.resolvePath(other.project().tracks[1].clips[1].file)) == "the take");
  CHECK(other.project().tracks[1].clips[0] == before.tracks[1].clips[0]);
  CHECK_FALSE(
      json::parse(files::readText(temp.path() / "listen" / "project.json")).contains("media"));
}

TEST_CASE("a copy of a project that was never saved leaves it unsaved", "[live][session]") {
  TempDir temp;
  files::writeTextAtomic(temp.path() / "tone.wav", "a tone");
  Session session;
  Project project = smallProject("Samuel");
  const std::string track = addTrack(project, "Vozes");
  for (const std::string& file :
       {files::toUtf8(temp.path() / "tone.wav"), files::toUtf8(temp.path() / "gone.wav")}) {
    Clip clip;
    clip.id = project.allocId(idPrefix::clip);
    clip.type = ClipType::Audio;
    clip.length = 4;
    clip.file = file;
    project.requireTrack(track).clips.push_back(clip);
  }
  session.newProject(project);

  const Session::Copy copy = session.copyToListen();
  CHECK(copy.missing == std::vector<std::string>{files::toUtf8(temp.path() / "gone.wav")});
  CHECK(copy.project.tracks[0].clips[0].file == files::toUtf8(temp.path() / "tone.wav"));
  CHECK_FALSE(session.hasDirectory());
  CHECK(session.project() == project);
  CHECK(filesBelow(temp.path()).size() == 1);
}

TEST_CASE("a copy replaces an earlier copy and nothing else", "[live][session]") {
  TempDir temp;
  Session session;
  session.newProject(smallProject("Primeira"));
  const fs::path listen = temp.path() / files::fromUtf8("ouvir ção");
  session.copyToListen().write(listen);
  CHECK(fs::is_regular_file(listen / "maxdaw-copy.txt"));
  session.newProject(smallProject("Segunda"));
  session.copyToListen().write(listen);
  Session other;
  other.load(listen);
  CHECK(other.project().name == "Segunda");

  // A project, or any other folder with something in it, is not a place for it.
  const fs::path song = temp.path() / "song";
  session.save(song);
  const auto before = filesBelow(song);
  session.transact("edit", [](Project& project) { project.name = "Outra"; });
  const CommandError refused = expectError([&] { session.copyToListen().write(song); });
  CHECK(refused.code == errc::state);
  CHECK_THAT(refused.what(), ContainsSubstring("is not empty"));
  CHECK(filesBelow(song) == before);
  files::createDirectories(temp.path() / "empty");
  CHECK_NOTHROW(session.copyToListen().write(temp.path() / "empty"));
}

TEST_CASE("project.snapshot waits for a moment in which the plugins are free", "[live][commands]") {
  TempDir temp;
  CoreFixture f;
  HeldEngine engine;
  CommandContext context{f.session, f.registry, &engine};
  const std::string dir = files::toUtf8(temp.path() / "listen");
  const auto snapshot = [&] { return f.registry.run(context, "project.snapshot", {{"dir", dir}}); };
  f.session.transact("setup", [](Project& project) {
    addNotes(project, addTrack(project, "Violas"), 0, 32, 48);
    addTrack(project, "Cellos");
  });

  engine.busy = true;
  const CommandError busy = expectError(snapshot);
  CHECK(busy.code == errc::state);
  CHECK_THAT(busy.hint, ContainsSubstring("render.status"));
  engine.busy = false;
  engine.settling = 12.3;
  const CommandError loading = expectError(snapshot);
  CHECK(loading.code == errc::state);
  CHECK_THAT(loading.what(), ContainsSubstring("about 13 s"));
  CHECK_FALSE(fs::exists(temp.path() / "listen"));

  engine.settling = 0;
  CHECK(snapshot() == json{{"dir", dir}, {"tracks", 2}});
  CHECK(f.session.isDirty());
  CHECK_FALSE(f.session.hasDirectory());
  f.session.transact("audio", [&](Project& project) {
    Clip clip;
    clip.id = project.allocId(idPrefix::clip);
    clip.type = ClipType::Audio;
    clip.length = 4;
    clip.file = files::toUtf8(temp.path() / "gone.wav");
    project.tracks[1].clips.push_back(clip);
  });
  CHECK(snapshot()["missing"] == json::array({files::toUtf8(temp.path() / "gone.wav")}));

  CHECK(expectError([&] { f.run("project.snapshot"); }).code == errc::invalid);
  // Without an engine there is nothing to wait for.
  CHECK(f.run("project.snapshot", {{"dir", dir}})["tracks"] == 2);
}
