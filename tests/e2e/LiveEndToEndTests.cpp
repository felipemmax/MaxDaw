// End-to-end: MaxDaw Live with the real programs. The human writes while agents work in hosts
// that come and go, and is heard with whatever they do next; what the agents say and hand over
// is seen without any host. (The window itself is clicked through in tests/ui.)
//
// No test lets a host open that window but the one that is about it, which needs the desktop
// of these tests (Main.cpp).

#include <future>
#include <sstream>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "Sandbox.h"
#include "core/live/LiveFolder.h"
#include "core/live/LiveShortcut.h"
#include "core/live/Messages.h"
#include "core/session/ProjectFolder.h"
#include "core/util/ChildProcess.h"
#include "core/util/DetachedProcess.h"

#if defined(_WIN32)
#include "McpSession.h"
// after windows.h
#include <propsys.h>
#include <shellapi.h>
#include <shobjidl.h>
// last: with initguid.h, propkey.h defines what it names
#include <initguid.h>
#include <propkey.h>
#endif

using namespace maxdaw;
using namespace maxdaw::test;
using Catch::Matchers::ContainsSubstring;

namespace {

namespace fs = std::filesystem;

// What one run of the CLI gave, its two streams kept apart.
struct Answer {
  int exitCode = -1;
  std::string out;
  std::string err;

  // The result: stdout is one JSON text and nothing else.
  json result() const {
    INFO(out << err);
    REQUIRE(exitCode == 0);
    return json::parse(out);
  }
  // {"human": ...} and {"error": ...} are lines of their own on stderr; null without one.
  json human() const { return line("human"); }
  json error() const { return line("error"); }

 private:
  json line(const char* key) const {
    json found;
    std::istringstream lines(err);
    for (std::string one; std::getline(lines, one);) {
      const json parsed = json::parse(one, nullptr, /*allow_exceptions=*/false);
      INFO(one);
      REQUIRE(parsed.is_object());
      if (!parsed.contains(key)) continue;
      REQUIRE(found.is_null());
      found = parsed[key];
    }
    return found;
  }
};

// A song that is recorded as agents do it: one MaxDaw per instrument, "ni-samuel-<part>".
class Song {
 public:
  Song() {
    setEnvironment("MAXDAW_AUDIO", "off");
    setEnvironment("MAXDAW_LIVE", "on");  // in the sandbox's own folder: MAXDAW_LIVE_DIR
    openNoWindow();
  }
  ~Song() {
    sandbox.stopHosts();  // before the window, or one of them could still open it
    closeWindow();
    setEnvironment("MAXDAW_LIVE", "off");
  }
  Song(const Song&) = delete;
  Song& operator=(const Song&) = delete;

  // In the live folder that is chosen now. Without it a host opens the window by itself.
  static void openNoWindow() {
    live::changeSettings([](live::Settings& settings) { settings.automatic = false; });
  }

  static std::string host(const std::string& part) { return "ni-samuel-" + part; }

  // Its MaxDaw, with the project and the track named "k" that the agents' scripts make.
  void begin(const std::string& part) const {
    for (const std::vector<std::string>& args : std::vector<std::vector<std::string>>{
             {"project.new", "--name", "k"}, {"track.add", "--name", "k"}}) {
      const CliResult done = sandbox.runOn(host(part), args, /*captureStderr=*/true);
      INFO(done.output);
      REQUIRE(done.exitCode == 0);
    }
  }

  // One command of the agent in the MaxDaw of a part. It has to run, unless the command needs none.
  Answer agent(const std::string& part, const std::vector<std::string>& args) const {
    return in(host(part), {"--author", "claude"}, args);
  }
  // The human, who sits at none of them.
  Answer human(const std::vector<std::string>& args) const {
    return in("default", {"--as", "human", "--author", "Ana"}, args);
  }

  Answer in(const std::string& instance, std::vector<std::string> who,
            const std::vector<std::string>& args, ChildProcessOptions options = {}) const {
    who.insert(who.begin(), {"--instance", instance});
    // runChildProcess ends what its program started: a host that begins here would not live.
    if (args.front().rfind("live", 0) != 0) who.push_back("--no-autostart");
    who.insert(who.end(), args.begin(), args.end());
    options.timeout = std::chrono::seconds(30);  // then the exit code is -1
    const ChildProcessResult ran = runChildProcess(
        fs::path(MAXDAW_BIN_DIR) / (std::string("maxdaw") + kExeSuffix), who, options);
    return {ran.exitCode, ran.out, ran.err};
  }

  // The id of what the human has written.
  std::string tell(const std::string& text, std::vector<std::string> more = {}) const {
    more.insert(more.begin(), {"live.tell", "--song", "Samuel", "--message", text});
    return human(more).result().at("id").get<std::string>();
  }

  // The song in live.status; null when it is not there.
  json status(const std::string& title = "Samuel") const {
    json found;
    const json songs = human({"live.status"}).result().at("songs");
    for (const json& song : songs) {
      if (song.at("song") != title) continue;
      REQUIRE(found.is_null());
      found = song;
    }
    return found;
  }

  bool noHostRuns() const {
    std::error_code ec;
    return listInstances(sandbox.instancesDir()).empty() &&
           (!fs::exists(sandbox.instancesDir(), ec) || fs::is_empty(sandbox.instancesDir(), ec));
  }

  static long long windowProcess() {
    return live::valueOr(live::readObject(live::directory() / "viewer.json"), "pid", 0LL);
  }

  Sandbox sandbox;

 private:
  static void closeWindow() {
    const long long pid = windowProcess();
    if (pid == 0 || !live::viewerRuns()) return;
    killProcess(pid);
    waitUntil([&] { return !isProcessAlive(pid); }, 5);
  }
};

#if defined(_WIN32)
// The window of a process that the human sees, or has minimised.
HWND windowOf(long long pid) {
  struct Search {
    DWORD pid;
    HWND window = nullptr;
  } search{static_cast<DWORD>(pid)};
  EnumWindows(
      [](HWND window, LPARAM param) -> BOOL {
        auto& found = *reinterpret_cast<Search*>(param);
        DWORD owner = 0;
        GetWindowThreadProcessId(window, &owner);
        if (owner == found.pid && isMainWindow(window)) found.window = window;
        return found.window == nullptr ? TRUE : FALSE;
      },
      reinterpret_cast<LPARAM>(&search));
  return search.window;
}

// What the taskbar of Windows is told about a window.
std::wstring taskbarText(HWND window, const PROPERTYKEY& key) {
  const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  std::wstring text;
  IPropertyStore* properties = nullptr;
  if (SUCCEEDED(SHGetPropertyStoreForWindow(window, IID_PPV_ARGS(&properties)))) {
    PROPVARIANT value{};
    if (SUCCEEDED(properties->GetValue(key, &value)) && value.vt == VT_LPWSTR) text = value.pwszVal;
    PropVariantClear(&value);
    properties->Release();
  }
  if (SUCCEEDED(com)) CoUninitialize();
  return text;
}
#endif

live::Message messageOf(const std::string& id) {
  for (live::Message& message : live::messages())
    if (message.id == id) return message;
  return {};
}

}  // namespace

TEST_CASE("the agent and the human talk while no MaxDaw runs", "[e2e][live]") {
  const Song song;

  // The agent says where it is; its instance says which song that is.
  const json said = song.agent("violinos", {"live", "say", "--message", "Vou gravar o refrão",
                                            "--step", "3", "--of", "8"})
                        .result();
  CHECK(said == json{{"song", "Samuel"}, {"window", false}});
  json now = song.status();
  CHECK(now.at("said").at("text") == "Vou gravar o refrão");
  CHECK(now.at("said").at("step") == 3);
  CHECK(now.at("said").at("of") == 8);
  CHECK(now.at("running") == false);
  const Answer words = song.human({"live", "status", "--text"});
  CHECK_THAT(words.out,
             ContainsSubstring("Samuel: nothing is running; step 3/8; \"Vou gravar o refrão\""));

  // The human writes. That they read it themselves does not make it read.
  const std::string id = song.human({"live", "tell", "--song", "Samuel", "--about",
                                     "Violinos, compasso 5", "--message", "Está agressivo demais"})
                             .result()
                             .at("id");
  CHECK(song.status().at("unreadMessages") == 1);
  const json own = song.human({"live.messages", "--song", "Samuel"}).result().at("messages");
  CHECK(own.size() == 1);
  CHECK(song.status().at("unreadMessages") == 1);

  const json read = song.agent("violinos", {"live", "messages"}).result().at("messages");
  CHECK(read == json::array({{{"id", id},
                              {"about", "Violinos, compasso 5"},
                              {"text", "Está agressivo demais"}}}));
  CHECK_FALSE(song.status().contains("unreadMessages"));
  CHECK(messageOf(id).readBy == "claude");
  CHECK(song.agent("violinos", {"live.messages"}).result().at("messages").empty());

  // Another part's MaxDaw is of the same song.
  CHECK(song.agent("cellos", {"live", "reply", "--message", "Certo: mais suave"}).result() ==
        json{{"id", id}});
  const json all =
      song.human({"live.messages", "--song", "Samuel", "--all"}).result().at("messages");
  REQUIRE(all.size() == 1);
  CHECK(all[0].at("replies") == json::array({{{"by", "claude"}, {"text", "Certo: mais suave"}}}));

  CHECK(song.noHostRuns());
}

TEST_CASE("what an agent hands over stays when it deletes its own file", "[e2e][live]") {
  const Song song;
  const fs::path take = song.sandbox.root() / "violinos.wav";
  files::writeBytesAtomic(take, std::vector<std::uint8_t>(1000, 7));

  // Relative to where the agent is.
  ChildProcessOptions there;
  there.workingDirectory = song.sandbox.root();
  const Answer handed =
      song.in(Song::host("violinos"), {},
              {"live.say", "--part", "Violinos", "--file", "violinos.wav"}, there);
  CHECK(handed.result().at("part") == "Violinos");
  fs::remove(take);
  CHECK(song.status().at("parts") == json::array({"Violinos"}));
  CHECK_FALSE(song.status().contains("mixAt"));

  const Answer gone = song.agent("violinos", {"live.say", "--mix", "--file", files::toUtf8(take)});
  CHECK(gone.exitCode == 1);
  CHECK(gone.error().at("code") == "E_NOT_FOUND");
  CHECK_FALSE(song.status().contains("mixAt"));
  CHECK(song.noHostRuns());
}

TEST_CASE("live commands that cannot be done say why, without a host", "[e2e][live]") {
  const Song song;
  const auto code = [](const Answer& answer) {
    CHECK(answer.out.empty());
    return std::to_string(answer.exitCode) + " " + answer.error().value("code", "");
  };
  CHECK(code(song.agent("violinos", {"live.reply", "--message", "Certo"})) == "1 E_NOT_FOUND");
  CHECK(code(song.agent("violinos", {"live.reply", "--id", "m7", "--message", "Certo"})) ==
        "1 E_NOT_FOUND");
  CHECK(code(song.agent("violinos", {"live.say"})) == "1 E_INVALID");
  CHECK(code(song.agent("violinos", {"live.tell", "--message", "  "})) == "1 E_INVALID");
  CHECK(code(song.agent("violinos", {"live.say", "--mesage", "x"})) == "1 E_INVALID");

  ChildProcessOptions off;
  off.environment = {{"MAXDAW_LIVE", "off"}};
  const Answer refused = song.in("default", {}, {"live.say", "--message", "x"}, off);
  CHECK(code(refused) == "1 E_STATE");
  CHECK_THAT(refused.err, ContainsSubstring("MAXDAW_LIVE=off"));

  CHECK(song.human({"live", "set", "--sound", "--volume", "0.5"}).result() ==
        json{{"sound", true}, {"withSong", false}, {"volume", 0.5}, {"automatic", false}, {"onTop", false}});
  CHECK(song.human({"live", "set", "--no-sound", "--withSong"}).result().at("volume") == 0.5);
  CHECK(song.human({"live", "set"}).result().at("withSong") == true);
  CHECK(song.noHostRuns());
}

TEST_CASE("the live commands are explained like all others", "[e2e][live]") {
  const Song song;
  const Answer nothing = song.human({"live.status", "--text"});
  CHECK(nothing.out == "No agent has worked in the last days.\n");
  const CliResult help = song.sandbox.run({"--help"});
  CHECK_THAT(help.output, ContainsSubstring("  maxdaw live  ") &&
                              ContainsSubstring("{\"human\":") &&
                              ContainsSubstring("live.*, which never start one"));
  CHECK(song.noHostRuns());

  // From the host, which has the list of commands.
  const CliResult say = song.sandbox.run({"help", "live.say", "--text"});
  CHECK(say.exitCode == 0);
  CHECK_THAT(say.output, ContainsSubstring("live.say") && ContainsSubstring("part") &&
                             ContainsSubstring("mix") && ContainsSubstring("--step 3 --of 8"));
  CHECK(song.sandbox.run({"live", "say", "--help", "--text"}).output == say.output);
  CHECK(song.sandbox.run({"live.say", "--help", "--text"}).output == say.output);
  const std::string group = song.sandbox.run({"help", "live"}).output;
  for (const char* name : {"live.say", "live.messages", "live.reply", "live.tell", "live.status",
                           "live.show", "live.listen", "live.set", "live.shortcut"}) {
    INFO(name);
    CHECK_THAT(group, ContainsSubstring(name));
  }
  // It was explained, not done.
  CHECK(song.human({"live.status"}).result().at("songs").empty());
}

TEST_CASE("an agent hears of a message with its next command, once", "[e2e][live]") {
  const Song song;
  song.begin("violinos");
  CHECK(song.agent("violinos", {"track.list"}).err.empty());

  const std::string id =
      song.tell("Mais suave no refrão — por favor", {"--about", "Violinos, compassos 5-8"});
  // The human's own commands do not take it away.
  CHECK(song.in(Song::host("violinos"), {"--as", "human"}, {"track.list"}).err.empty());
  CHECK(messageOf(id).delivered == 0);

  const Answer next = song.agent("violinos", {"track.list"});
  CHECK(next.result().at("tracks").size() == 1);
  const json notice = next.human();
  REQUIRE(notice.is_object());
  CHECK(notice.at("messages") == json::array({{{"id", id},
                                               {"text", "Mais suave no refrão — por favor"},
                                               {"about", "Violinos, compassos 5-8"}}}));
  CHECK_THAT(notice.at("hint").get<std::string>(), ContainsSubstring("live.reply --id " + id));
  CHECK(messageOf(id).delivered > 0);
  CHECK(messageOf(id).read == 0);
  CHECK(song.status().at("unreadMessages") == 1);

  // Not with every command, and not once it is answered. A command that fails brings news too.
  CHECK(song.agent("violinos", {"track.list"}).err.empty());
  const std::string second = song.tell("E sem vibrato");
  const Answer failed = song.agent("violinos", {"track.set", "--track", "t9", "--mute"});
  CHECK(failed.exitCode == 1);
  CHECK(failed.out.empty());
  CHECK(failed.error().at("code") == "E_NOT_FOUND");
  REQUIRE(failed.human().is_object());
  CHECK(failed.human().at("messages").back().at("id") == second);
  for (const std::string& one : {id, second})
    song.agent("violinos", {"live.reply", "--id", one, "--message", "Certo"}).result();
  CHECK_FALSE(song.status().contains("unreadMessages"));
  CHECK(song.agent("violinos", {"track.add", "--name", "Violas"}).err.empty());
}

TEST_CASE("a comment the human writes in the agent's project is told too", "[e2e][live]") {
  const Song song;
  song.begin("violinos");
  const json comment = song.in(Song::host("violinos"), {"--as", "human", "--author", "Ana"},
                               {"comment.add", "--track", "t1", "--message", "Quero pizzicato"})
                           .result();

  const json notice = song.agent("violinos", {"track.list"}).human();
  REQUIRE(notice.is_object());
  REQUIRE(notice.at("messages").size() == 1);
  CHECK(notice.at("messages")[0].at("comment") == comment.at("id"));
  CHECK(notice.at("messages")[0].at("text") == "Quero pizzicato");
  CHECK(song.status().at("unreadMessages") == 1);

  // Reading it as a comment is reading it.
  CHECK(song.agent("violinos", {"comment.get", "--id", comment.at("id")}).human().is_null());
  CHECK_FALSE(song.status().contains("unreadMessages"));
}

TEST_CASE("the help that the CLI asks for by itself takes no message away", "[e2e][live]") {
  const Song song;
  song.begin("violinos");
  // Then a wait for a comment would not know that there is something to hear.
  const std::string cursor = song.agent("violinos", {"comment.wait"}).result().at("cursor").dump();
  const std::string id = song.tell("Mais suave");
  const auto began = std::chrono::steady_clock::now();
  const Answer waited = song.agent("violinos", {"comment.wait", "--since", cursor, "--timeoutSec", "20"});
  CHECK(waited.result().at("timedOut") == true);
  CHECK(std::chrono::steady_clock::now() - began < std::chrono::seconds(12));
  REQUIRE(waited.human().is_object());
  CHECK(waited.human().at("messages")[0].at("id") == id);
  CHECK(song.agent("violinos", {"live.reply", "--message", "Certo"}).result() == json{{"id", id}});

  // And of two MaxDaws of one agent, the one in which it did not read a stop would go on.
  song.begin("violas");
  REQUIRE(song.agent("violas", {"track.add"}).exitCode == 0);
  REQUIRE(waitUntil([] { return live::jsonFiles(live::directory() / "hosts").size() == 2; }, 10));
  song.tell("Pare: outro tom", {"--stop"});
  CHECK(song.agent("violinos", {"live.messages"}).result().at("messages").size() == 1);
  const Answer refused = song.agent("violas", {"track.add"});
  CHECK(refused.exitCode == 1);
  REQUIRE(refused.error().is_object());
  CHECK_THAT(refused.error().at("message").get<std::string>(), ContainsSubstring("Pare: outro tom"));
  CHECK(song.agent("violas", {"track.add"}).exitCode == 0);
}

TEST_CASE("stop keeps an agent from working until it has read why", "[e2e][live]") {
  const Song song;
  song.begin("violinos");
  const std::string id = song.tell("Tom errado: é ré menor", {"--stop"});

  const Answer refused = song.agent("violinos", {"track.add", "--name", "Violas"});
  CHECK(refused.exitCode == 1);
  CHECK(refused.out.empty());
  CHECK(refused.error().at("code") == "E_STATE");
  CHECK_THAT(
      refused.error().at("message").get<std::string>(),
      ContainsSubstring("The human says stop") && ContainsSubstring("Tom errado: é ré menor"));
  CHECK_THAT(refused.error().at("hint").get<std::string>(),
             ContainsSubstring("live.reply --id " + id));
  CHECK(messageOf(id).delivered > 0);

  // It can look around.
  const Answer looked = song.agent("violinos", {"track.list"});
  CHECK(looked.result().at("tracks").size() == 1);
  CHECK(refused.human().is_null());
  const json notice = looked.human();
  REQUIRE(notice.is_object());
  CHECK(notice.at("messages")[0].at("stop") == true);
  CHECK(song.agent("violinos", {"project.overview"}).exitCode == 0);
  CHECK(song.in(Song::host("violinos"), {"--as", "human"},
                {"track.set", "--track", "t1", "--name", "Violinos"})
            .exitCode == 0);
  ChildProcessOptions batch;
  batch.input = "track.add --name Violas\n";
  CHECK(song.in(Song::host("violinos"), {}, {"batch"}, batch).exitCode == 1);
  CHECK(song.agent("violinos", {"track.list"}).result().at("tracks").size() == 1);

  SECTION("then it goes on") {
    const json read = song.agent("violinos", {"live.messages"}).result().at("messages");
    REQUIRE(read.size() == 1);
    CHECK(read[0].at("stop") == true);
    const Answer added = song.agent("violinos", {"track.add", "--name", "Violas"});
    CHECK(added.result().contains("id"));
    CHECK(added.err.empty());
  }
  SECTION("but it may give up") {
    CHECK(song.agent("violinos", {"host", "stop", "--discard"}).exitCode == 0);
  }
}

TEST_CASE("every MaxDaw of a song hears the human, those of another song do not", "[e2e][live]") {
  const Song song;
  std::vector<std::future<void>> starting;
  std::vector<CliResult> started(3);
  const std::vector<std::string> hosts = {Song::host("violinos"), Song::host("cellos"),
                                          "ni-outra-piano"};
  for (std::size_t i = 0; i < hosts.size(); ++i)
    starting.push_back(std::async(std::launch::async, [&, i] {
      started[i] = song.sandbox.runOn(hosts[i], {"track.add", "--name", "k"}, true);
    }));
  for (auto& one : starting)
    one.get();
  for (const CliResult& one : started) {
    INFO(one.output);
    REQUIRE(one.exitCode == 0);
  }

  const auto runs = [&](const char* title) {
    const json row = song.status(title);
    return row.is_object() && row.at("running").get<bool>();
  };
  CHECK(waitUntil([&] { return runs("Samuel") && runs("Outra"); }, 10));

  const std::string id = song.tell("Tudo mais lento");
  const auto hears = [&](const std::string& host) {
    return !song.in(host, {}, {"track.list"}).human().is_null();
  };
  CHECK(hears(hosts[0]));
  CHECK(hears(hosts[1]));
  CHECK_FALSE(hears(hosts[2]));

  const std::string stop = song.tell("Parem", {"--stop"});
  const auto works = [&](const std::string& host) {
    return song.in(host, {}, {"track.add"}).exitCode == 0;
  };
  CHECK_FALSE(works(hosts[0]));
  CHECK_FALSE(works(hosts[1]));
  CHECK(works(hosts[2]));
  // Each agent reads it for itself, wherever it works then, and goes on in all of them.
  CHECK(song.agent("cellos", {"live.messages"}).result().at("messages").size() == 2);
  CHECK_FALSE(works(hosts[0]));
  CHECK(song.in(hosts[1], {}, {"live.messages"}).result().at("messages").size() == 2);
  CHECK(works(hosts[0]));
  CHECK(works(hosts[1]));
  CHECK(messageOf(id).read > 0);
  CHECK(messageOf(stop).readBy == "claude");
}

TEST_CASE("a message waits for the next MaxDaw of the song", "[e2e][live]") {
  const Song song;
  song.begin("violinos");
  REQUIRE(song.agent("violinos", {"host", "stop", "--discard"}).exitCode == 0);
  CHECK(song.status().at("running") == false);  // it is known all the same

  const std::string id = song.tell("Agora os violoncelos, sem pressa");
  CHECK(messageOf(id).delivered == 0);
  REQUIRE(song.sandbox.runOn(Song::host("cellos"), {"host", "start"}).exitCode == 0);
  const Answer first = song.agent("cellos", {"track.add", "--name", "k"});
  CHECK(first.result().contains("id"));
  REQUIRE(first.human().is_object());
  CHECK(first.human().at("messages")[0].at("text") == "Agora os violoncelos, sem pressa");
  CHECK(messageOf(id).delivered > 0);
}

#if defined(_WIN32)

namespace {

// In the sandbox's own instance, whose name says nothing: the song is named as an agent would.
void writeLongSamuel(const Sandbox& sandbox) {
  setEnvironment("MAXDAW_SONG", "Samuel");
  writeLongSong(sandbox);
  setEnvironment("MAXDAW_SONG", "");
}

bool isRecorded(const Song& song) {
  const json now = song.status();
  return now.contains("doing") && now["doing"][0].value("fraction", 0.0) > 0;
}

}  // namespace

TEST_CASE("a recording can be followed, and stop ends it", "[e2e][live]") {
  const Song song;
  const std::string& host = song.sandbox.instance();
  writeLongSamuel(song.sandbox);
  const fs::path file = song.sandbox.root() / "take.wav";
  const auto agent = [&](const std::vector<std::string>& args) {
    return song.in(host, {"--author", "claude"}, args);
  };

  auto recording = std::async(std::launch::async,
                              [&] { return agent({"render", "--file", files::toUtf8(file)}); });
  CHECK(waitUntil([&] { return isRecorded(song); }, 10));
  const json doing = song.status().at("doing");
  REQUIRE(doing.size() == 1);
  CHECK_THAT(doing[0].at("text").get<std::string>(), ContainsSubstring("recording"));
  CHECK(doing[0].at("by") == "claude");
  // The plugins are the recording's now: no copy to listen to.
  const Answer copy =
      song.in(host, {"--as", "human"},
              {"project.snapshot", "--dir", files::toUtf8(song.sandbox.root() / "copy")});
  CHECK(copy.exitCode == 1);
  CHECK(copy.error().at("code") == "E_STATE");

  const std::string id = song.tell("Pare: o andamento está errado", {"--stop"});
  REQUIRE(recording.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
  const Answer stopped = recording.get();
  CHECK(stopped.exitCode == 1);
  CHECK(stopped.out.empty());
  CHECK(stopped.error().at("code") == "E_STATE");
  CHECK_THAT(stopped.error().at("message").get<std::string>(),
             ContainsSubstring("Pare: o andamento está errado"));
  CHECK_FALSE(fs::exists(file));
  CHECK(agent({"render.status"}).result().at("outcome") == "cancelled");

  // Nor does the next one begin before the agent has read it.
  const std::vector<std::string> bar = {"render",    "--file", files::toUtf8(file), "--end", "4",
                                        "--tailSec", "0"};
  CHECK(agent(bar).exitCode == 1);
  agent({"live.reply", "--id", id, "--message", "Certo, 92 BPM", "--song", "Samuel"}).result();
  CHECK(agent(bar).exitCode == 0);
  CHECK(fs::exists(file));
}

TEST_CASE("an MCP client gets the human's words as a second text", "[e2e][live][mcp]") {
  const Song song;
  setEnvironment("MAXDAW_SONG", "Samuel");
  McpSession client(song.sandbox, "composer");
  setEnvironment("MAXDAW_SONG", "");

  // Without a host.
  client.run(10, "live.say", {{"message", "Começo pelas violas"}, {"step", 1}});
  CHECK(client.result(10).at("song") == "Samuel");
  CHECK(song.status().at("said").at("text") == "Começo pelas violas");
  CHECK(song.noHostRuns());

  client.run(11, "track.add", {{"name", "Violas"}});
  CHECK(client.result(11).contains("id"));
  CHECK(client.note(11).empty());
  const std::string id = song.tell("Mais suave", {"--about", "Violas"});
  client.run(12, "track.list");
  CHECK(client.result(12).at("tracks").size() == 1);
  CHECK_THAT(client.note(12),
             ContainsSubstring("The human says (" + id + ", about Violas): Mais suave") &&
                 ContainsSubstring("live.reply"));
  CHECK_FALSE(client.answer(12)->at("result").value("isError", false));
  client.run(13, "live.reply", {{"message", "Certo"}});
  CHECK(client.result(13).at("id") == id);
  CHECK(messageOf(id).readBy == "composer");

  const std::string stop = song.tell("Espere", {"--stop"});
  client.run(14, "track.add", {{"name", "Cellos"}});
  CHECK(client.answer(14)->at("result").at("isError") == true);
  const json refused = client.result(14).at("error");
  CHECK(refused.at("code") == "E_STATE");
  CHECK_THAT(refused.at("message").get<std::string>(), ContainsSubstring("Espere"));
  client.run(15, "track.list");
  CHECK(client.result(15).at("tracks").size() == 1);
  CHECK_THAT(client.note(15), ContainsSubstring("says STOP (" + stop + "): Espere"));
  client.run(16, "live.messages");
  CHECK(client.result(16).at("messages").size() == 1);
  client.run(17, "track.add", {{"name", "Cellos"}});
  CHECK(client.result(17).contains("id"));
  CHECK(client.note(17).empty());
}

TEST_CASE("a call that an MCP client takes back leaves the human's words for the next one",
          "[e2e][live][mcp]") {
  const Song song;
  setEnvironment("MAXDAW_SONG", "Samuel");
  McpSession client(song.sandbox, "composer");
  setEnvironment("MAXDAW_SONG", "");
  const bool comments = GENERATE(false, true);
  client.run(10, "track.add", {{"name", "Violas"}});
  REQUIRE(client.result(10).contains("id"));
  if (comments)
    client.run(11, "comment.wait", {{"since", 0}, {"timeoutSec", 60}});
  else
    client.run(11, "live.messages", {{"wait", 60}});
  std::this_thread::sleep_for(std::chrono::seconds(1));
  client.cancel(11);
  std::this_thread::sleep_for(std::chrono::seconds(1));
  const std::string id = song.tell("Mais suave");
  client.run(12, "track.list");
  CHECK(client.result(12, 10).at("tracks").size() == 1);
  CHECK_THAT(client.note(12), ContainsSubstring("(" + id + "): Mais suave"));
  CHECK_FALSE(client.answer(11, 0).has_value());
}

TEST_CASE("an MCP client that ends reads nothing more, whatever it had asked for", "[e2e][live][mcp]") {
  const Song song;
  setEnvironment("MAXDAW_SONG", "Samuel");
  McpSession client(song.sandbox, "composer");
  setEnvironment("MAXDAW_SONG", "");
  // The second one waits for its turn until nobody wants it any more.
  client.run(10, "live.messages", {{"wait", 60}});
  client.run(11, "live.messages", {{"wait", 60}});
  std::this_thread::sleep_for(std::chrono::seconds(3));
  CHECK(client.leave(10));
}

TEST_CASE("what a look at an export brings is said with it", "[e2e][live][mcp]") {
  const Song song;
  writeLongSamuel(song.sandbox);
  McpSession client(song.sandbox, "composer");
  client.call(10, "maxdaw_render", {{"file", files::toUtf8(song.sandbox.root() / "take.wav")}});
  REQUIRE(waitUntil([&] { return isRecorded(song); }, 10));
  const std::string id = song.tell("Depois mais suave");
  client.run(11, "render.status");
  CHECK(client.result(11).at("active") == true);
  CHECK_THAT(client.note(11), ContainsSubstring("(" + id + "): Depois mais suave"));
  client.run(12, "render.cancel");
  CHECK(client.answer(10, 10).has_value());
}

TEST_CASE("the tools of the live commands start no MaxDaw", "[e2e][live][mcp]") {
  const Song song;
  setEnvironment("MAXDAW_MCP_TOOLS", "all");
  setEnvironment("MAXDAW_SONG", "Samuel");
  McpSession client(song.sandbox, "composer");
  setEnvironment("MAXDAW_SONG", "");
  setEnvironment("MAXDAW_MCP_TOOLS", "");
  client.call(10, "live_say", {{"message", "Começo pelas violas"}});
  CHECK(client.result(10).at("song") == "Samuel");
  CHECK(song.noHostRuns());
}

TEST_CASE("stop ends the render of an MCP client", "[e2e][live][mcp]") {
  const Song song;
  writeLongSamuel(song.sandbox);
  McpSession client(song.sandbox, "composer");
  client.call(10, "maxdaw_render", {{"file", files::toUtf8(song.sandbox.root() / "take.wav")}});
  REQUIRE(waitUntil([&] { return isRecorded(song); }, 10));
  song.tell("Pare: falta o refrão", {"--stop"});
  REQUIRE(client.answer(10, 10).has_value());
  CHECK(client.answer(10)->at("result").at("isError") == true);
  CHECK(client.result(10).at("error").at("code") == "E_STATE");
  CHECK_THAT(client.result(10).at("error").at("message").get<std::string>(),
             ContainsSubstring("Pare: falta o refrão"));
  client.run(11, "render.status");
  CHECK(client.result(11).at("outcome") == "cancelled");
}

TEST_CASE("a message is told also when the agent's next command is another project",
          "[e2e][live][mcp]") {
  const Song song;
  McpSession client(song.sandbox, "composer");
  // A MaxDaw without a name of its own: each project in it is a song.
  client.runIn(10, "default", "project.new", {{"name", "Primeira"}});
  client.run(11, "track.add", {{"name", "Voz"}});
  REQUIRE(client.result(11).contains("id"));
  const std::string id =
      song.human({"live.tell", "--message", "Guarda a melodia para a próxima"}).result().at("id");
  client.run(12, "project.new", {{"name", "Segunda"}, {"discard", true}});
  CHECK(client.result(12).at("name") == "Segunda");
  client.run(13, "track.add", {{"name", "Voz"}});
  CHECK(client.result(13).contains("id"));
  CHECK_THAT(client.note(12) + client.note(13),
             ContainsSubstring("Guarda a melodia para a próxima"));
  CHECK(messageOf(id).delivered > 0);
}

TEST_CASE("MaxDaw Live comes up by itself and keeps what is recorded", "[e2e][live]") {
  if (live::onHumansDesktop()) SKIP("no desktop of its own: it would show on the screen");
  const Song song;
  live::changeSettings([](live::Settings& settings) { settings.automatic = true; });
  song.begin("violinos");
  REQUIRE(waitUntil([] { return live::viewerRuns(); }, 15));
  const long long window = Song::windowProcess();
  CHECK(song.human({"live.status"}).result().at("window") == true);
  CHECK(song.human({"live.show"}).result().at("started") == false);

  // What is recorded from now on can be heard there, whatever the agent does with its file.
  const fs::path file = song.sandbox.root() / "k.wav";
  REQUIRE(
      song.agent("violinos", {"track.setInstrument", "--track", "t1", "--instrument", "Warm Pad"})
          .exitCode == 0);
  REQUIRE(
      song.agent("violinos", {"clip.write", "--track", "t1", "--notes", "[D3 F3 A3]:w"}).exitCode ==
      0);
  REQUIRE(song.agent("violinos", {"render", "--file", files::toUtf8(file)}).exitCode == 0);
  fs::remove(file);
  REQUIRE(waitUntil([] { return !live::jsonFiles(live::recordingsDirectory()).empty(); }, 10));
  const json take = live::readObject(live::jsonFiles(live::recordingsDirectory()).front());
  CHECK(take.at("what") == "Violinos");
  CHECK(take.at("title") == "Samuel");
  CHECK(fs::file_size(live::recordingsDirectory() /
                      files::fromUtf8(take.at("audio").get<std::string>())) > 100000);

  REQUIRE(waitUntil([&] { return closeWindowsOf(window) > 0; }, 10));
  CHECK(waitUntil([&] { return !isProcessAlive(window); }, 10));
  CHECK_FALSE(live::viewerRuns());
  CHECK(live::settings().closedAt > 0);  // for the hosts to come: it stays closed
}

TEST_CASE("the icon opens the window again, whatever has become of it", "[e2e][live]") {
  if (live::onHumansDesktop()) SKIP("no desktop of its own: it would show on the screen");
  const Song song;
  live::changeSettings([](live::Settings& settings) { settings.closedAt = live::nowMs(); });
  // What live.shortcut does, but for the icon itself: that would be on the desktop of the human.
  live::installOpener();
  const fs::path opener = live::openerFile();
  // The MaxDaw that it knows, whichever comes to be there after an update.
  const fs::path apps = song.sandbox.root() / "data" / kAppListFileName;
  const std::string known = files::readText(apps);
  CHECK(known == files::toUtf8(fs::path(MAXDAW_BIN_DIR) / "maxdaw-host.exe") + "\n");
  files::writeTextAtomic(apps, "C:/old/maxdaw-host.exe\n" + known);
  // Who clicks on a button of the taskbar does not say which live folder it is for: once the window
  // has been there, the program knows. (Never without any here: that would be the folder of whoever
  // runs the tests.) Without a word it is started by somebody who finds it in its folder.
  const fs::path elsewhere = song.sandbox.root() / "elsewhere";
  const auto click = [&](std::vector<std::string> arguments = {"--live"}) {
    if (fs::exists(live::directory() / "app")) setEnvironment("MAXDAW_LIVE_DIR", files::toUtf8(elsewhere));
    const SpawnedProcess clicked = spawnDetached(opener, arguments, song.sandbox.root());
    setEnvironment("MAXDAW_LIVE_DIR", files::toUtf8(opener.parent_path()));
    REQUIRE(waitUntil([&] { return clicked.exitCode().has_value(); }, 20));
    CHECK(clicked.exitCode() == 0);
  };
  click();
  REQUIRE(waitUntil([] { return live::viewerRuns(); }, 15));
  const long long window = Song::windowProcess();
  CHECK(live::settings().closedAt == 0);
  HWND shown = nullptr;
  REQUIRE(waitUntil([&] { return (shown = windowOf(window)) != nullptr; }, 10));

  // Pinned to the taskbar it is opened like that too, not by its own program, which is a copy.
  CHECK(taskbarText(shown, PKEY_AppUserModel_ID) == juce::String(live::taskbarId()).toWideCharPointer());
  CHECK(live::taskbarId() != "MaxDaw.Live");  // that is the button of the user's own window
  CHECK(taskbarText(shown, PKEY_AppUserModel_RelaunchDisplayNameResource) == L"MaxDaw Live");
  const std::wstring native = fs::path(opener).make_preferred().wstring();
  CHECK(taskbarText(shown, PKEY_AppUserModel_RelaunchCommand) == L"\"" + native + L"\" --live");
  CHECK(taskbarText(shown, PKEY_AppUserModel_RelaunchIconResource) == native + L",0");

  // Out of sight: the same window comes back. First it does what the first click has asked for.
  REQUIRE(waitUntil([] { return live::jsonFiles(live::directory() / "requests").empty(); }, 10));
  REQUIRE(waitUntil(
      [&] {
        ShowWindow(shown, SW_MINIMIZE);
        std::this_thread::sleep_for(std::chrono::seconds(1));
        return IsIconic(shown) != 0;
      },
      10));
  click();
  CHECK(waitUntil([&] { return IsIconic(shown) == 0; }, 10));
  CHECK(Song::windowProcess() == window);

  // Closed by the human, who changes their mind: at once, or while it is still closing.
  long long last = window;
  for (const bool gone : {true, false}) {
    INFO(gone);
    REQUIRE(closeWindowsOf(last) > 0);
    REQUIRE(waitUntil([] { return live::settings().closedAt > 0; }, 10));
    if (gone) REQUIRE(waitUntil([&] { return !isProcessAlive(last); }, 10));
    click(gone ? std::vector<std::string>{} : std::vector<std::string>{"--live"});
    REQUIRE(waitUntil([&] { return live::viewerRuns() && Song::windowProcess() != last; }, 15));
    CHECK(live::settings().closedAt == 0);
    last = Song::windowProcess();
    REQUIRE(waitUntil([&] { return windowOf(last) != nullptr; }, 10));
  }
  CHECK_FALSE(fs::exists(elsewhere));
}

#endif

TEST_CASE("a relative MAXDAW_LIVE_DIR means the same folder for the client and the host it starts",
          "[e2e][live]") {
  const Song song;
  // Where a host would take it to be, for it runs in its data directory.
  const fs::path wrong = song.sandbox.root() / "data" / "live";
  setEnvironment("MAXDAW_LIVE_DIR", files::toUtf8(wrong));
  Song::openNoWindow();
  const fs::path home = fs::current_path();
  fs::current_path(song.sandbox.root());
  setEnvironment("MAXDAW_LIVE_DIR", "live");  // the one of the sandbox
  const juce::ScopeGuard back{[&] {
    setEnvironment("MAXDAW_LIVE_DIR", files::toUtf8(song.sandbox.root() / "live"));
    fs::current_path(home);
  }};
  song.begin("violinos");
  song.tell("Mais suave");
  CHECK(song.agent("violinos", {"track.list"}).human().is_object());
  CHECK(song.agent("violinos", {"host", "stop", "--discard"}).exitCode == 0);
  CHECK_FALSE(fs::exists(wrong / "hosts"));
}

TEST_CASE("a copy to listen to sounds like the project it was made of", "[e2e][live]") {
  const Song song;
  const auto agent = [&](const std::vector<std::string>& args) {
    return song.agent("piano", args).result();
  };
  const auto path = [&](const char* name) {
    return files::toUtf8(song.sandbox.root() / files::fromUtf8(name));
  };
  song.begin("piano");
  const std::string slot =
      agent({"track.setInstrument", "--track", "t1", "--instrument", "Warm Pad"}).at("slot");
  agent({"clip.write", "--track", "t1", "--notes", "[D3 F3 A3]:w"});
  agent({"render", "--file", path("sample.wav"), "--tailSec", "0"});
  agent({"project.save", "--dir", path("Canção")});

  // None of this is saved, and the knob is in the live plugin only.
  const std::string track = agent({"track.add", "--name", "Amostra"}).at("id");
  agent({"audio.import", "--file", path("sample.wav"), "--track", track, "--start", "2"});
  agent({"plugin.setParam", "--slot", slot, "--param", "cutoff", "--valueText", "3000"});
  agent({"track.set", "--track", "t1", "--volumeDb", "-7"});
  agent({"render", "--file", path("original.wav")});
  const json before = agent({"project.info"});
  const auto savedText = [&] {
    return files::readText(files::fromUtf8(path("Canção")) / "project.json");
  };
  const std::string saved = savedText();

  const json copy =
      song.in(Song::host("piano"), {"--as", "human"}, {"project.snapshot", "--dir", path("copy")})
          .result();
  CHECK(copy == json{{"dir", path("copy")}, {"tracks", 2}});
  CHECK(agent({"project.info"}) == before);
  CHECK(savedText() == saved);

  const CliResult opened =
      song.sandbox.runOn("listener", {"project.open", "--dir", path("copy")}, true);
  INFO(opened.output);
  REQUIRE(opened.exitCode == 0);
  song.in("listener", {}, {"render", "--file", path("heard.wav")}).result();
  const bool same = files::readBytes(files::fromUtf8(path("heard.wav"))) ==
                    files::readBytes(files::fromUtf8(path("original.wav")));
  CHECK(same);

  // The next one takes its place; a folder of somebody else's is left alone.
  agent({"track.set", "--track", track, "--mute"});
  CHECK(song.in(Song::host("piano"), {"--as", "human"}, {"project.snapshot", "--dir", path("copy")})
            .exitCode == 0);
  const json second = live::readObject(files::fromUtf8(path("copy")) / "project.json");
  CHECK(second.at("tracks")[1].value("mute", false));
  const Answer refused = song.in(Song::host("piano"), {"--as", "human"},
                                 {"project.snapshot", "--dir", path("Canção")});
  CHECK(refused.exitCode == 1);
  CHECK(refused.error().at("code") == "E_STATE");
  CHECK(savedText() == saved);
}
