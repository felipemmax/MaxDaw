// The live folder, where the hosts of the agents and the window of the human meet: whose song
// something is, what the agents say and hand over, what the human tells them, and all of it as
// the window reads it. Hosts and the RPC side: LiveHostTests.cpp.

#include <algorithm>
#include <chrono>
#include <set>
#include <thread>

#include <catch2/generators/catch_generators.hpp>

#include "LiveTestSupport.h"
#include "core/Version.h"
#include "core/live/LiveShortcut.h"
#include "core/live/LiveView.h"
#include "core/live/Messages.h"
#include "core/live/Said.h"
#include "core/model/ProjectJson.h"

#if defined(_WIN32)
#include <windows.h>
#include <winioctl.h>
#endif

using namespace maxdaw;
using namespace maxdaw::test;
using live::Identity;
using live::Take;

namespace {

using Strings = std::vector<std::string>;
using namespace std::chrono_literals;

constexpr auto kEightDays = 8 * 24h;

bool sameSong(const Identity& a, const Identity& b) { return a.shares(b.keys) && b.shares(a.keys); }
Identity named(const std::string& instance, const std::string& song = {}) { return live::identityFromNames(instance, song); }

// --- files as the hosts leave them ---------------------------------------------------------

json event(const std::string& kind, const std::string& text, std::int64_t at, const std::string& by = "composer") {
  return {{"id", 1}, {"seq", 1}, {"at", at}, {"by", by}, {"byKind", "agent"}, {"kind", kind}, {"text", text}};
}

json recorded(const std::string& text, std::int64_t at, const std::filesystem::path& file) {
  json out = event("recording", text, at);
  out["file"] = files::toUtf8(file);
  out["start"] = 0;
  out["end"] = 32;
  return out;
}

json withEvents(json status, const std::vector<json>& events) {
  status["log"]["events"] = events;
  return status;
}

// The host that this process is, so that it runs.
json runningHost(const Identity& who, std::int64_t lastWork = live::nowMs()) {
  json status = hostStatus(currentProcessId(), who, lastWork);
  status["startedAt"] = processStartTime(currentProcessId());
  return status;
}

// The copy of a recording (RecordingWriter). Returns its id.
std::string keepRecording(const Identity& who, const std::string& what, std::int64_t at, const json& more = json::object()) {
  const std::string id = live::newId();
  files::createDirectories(live::recordingsDirectory());
  files::writeTextAtomic(live::recordingsDirectory() / (id + ".wav"), "RIFF");
  json content = {{"at", at}, {"by", "composer"}, {"keys", who.keys}, {"title", who.title}, {"what", what}, {"mix", false}, {"audio", id + ".wav"}};
  content.update(more);
  live::writeObject(live::recordingsDirectory() / (id + ".json"), content);
  return id;
}

std::filesystem::path audioFile(const std::filesystem::path& folder, const std::string& name, const std::string& content = "RIFF") {
  files::createDirectories(folder);
  const auto file = folder / files::fromUtf8(name);
  files::writeTextAtomic(file, content);
  return file;
}

// Things are in order by the millisecond in which they happened: the next one is a later one.
void nextMoment() {
  for (const std::int64_t now = live::nowMs(); live::nowMs() == now;) std::this_thread::yield();
}

live::Said said(const Identity& who, const std::string& text = {}) {
  live::Said out;
  out.by = "composer";
  out.keys = who.keys;
  out.title = who.title;
  out.text = text;
  return out;
}

live::Said tells(const live::Said& what, const std::filesystem::path& audio = {}) {
  live::Said told = live::tell(what, audio);
  nextMoment();
  return told;
}

live::Said handOver(const Identity& who, const std::string& part, const std::filesystem::path& file) {
  live::Said out = said(who);
  out.part = part;
  out.mix = part.empty();
  return tells(out, file);
}

live::Message toAgents(const Identity& who, const std::string& text, bool stop = false) {
  live::Message message;
  message.by = "Felipe";
  message.keys = who.keys;
  message.title = who.title;
  message.text = text;
  message.stop = stop;
  message = live::send(message);
  nextMoment();
  return message;
}

Strings textsOf(const std::vector<live::Message>& messages) {
  Strings out;
  for (const auto& message : messages) out.push_back(message.text);
  return out;
}
Strings textsOf(const std::vector<live::FeedLine>& feed) {
  Strings out;
  for (const auto& line : feed) out.push_back(line.text);
  return out;
}
Strings namesOf(const std::vector<Take>& takes) {
  Strings out;
  for (const auto& take : takes) out.push_back(take.what);
  return out;
}

live::View look() { return live::LiveReader().read(); }

// Below 5 GB of free disk space only the newest mixes are kept, whatever their age.
bool diskHasRoom() {
  std::error_code ec;
  const auto space = std::filesystem::space(std::filesystem::temp_directory_path(), ec);
  return !ec && space.available > (6ull << 30);
}

// A file that says it is that big and takes no room on the disk.
void makeHuge(const std::filesystem::path& file, std::uintmax_t bytes) {
#if defined(_WIN32)
  const HANDLE handle = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  REQUIRE(handle != INVALID_HANDLE_VALUE);
  DWORD returned = 0;
  const bool sparse = DeviceIoControl(handle, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &returned, nullptr) != 0;
  LARGE_INTEGER size;
  size.QuadPart = static_cast<LONGLONG>(bytes);
  const bool sized = sparse && SetFilePointerEx(handle, size, nullptr, FILE_BEGIN) != 0 && SetEndOfFile(handle) != 0;
  CloseHandle(handle);
  REQUIRE(sized);
#else
  files::writeTextAtomic(file, "");
  std::filesystem::resize_file(file, bytes);
#endif
}

}  // namespace

// --- whose song ------------------------------------------------------------------------------

TEST_CASE("the hosts that record one song find each other by their names", "[live]") {
  const Identity violins = named("ni-samuel-violinos");
  CHECK(violins.title == "Samuel");
  CHECK(violins.part == "Violinos");
  CHECK(violins.instance == "ni-samuel-violinos");
  CHECK(sameSong(violins, named("ni-samuel-violoncelos")));
  CHECK(sameSong(violins, named("NI-Samuel-Violas")));
  // The next version of the scripts has another prefix, or none: the song is the same.
  CHECK(sameSong(violins, named("bb-samuel-trompas")));
  CHECK(sameSong(violins, named("samuel-trompas")));

  // A number that the script made up at the end.
  CHECK(named("ni-campos-c46668evm").title == "Campos");
  CHECK(sameSong(named("ni-campos-c46668evm"), named("ni-campos-a1")));

  // The host that a project folder is opened in has a number of the folder at the end.
  const Identity demo = named("Meu-Demo-63474b");
  CHECK(demo.title == "Meu Demo");
  CHECK(demo.part.empty());
  CHECK_FALSE(sameSong(demo, named("Meu-Demo-0a1b2c")));
  CHECK_FALSE(sameSong(demo, named("meu-demo")));
  CHECK(sameSong(demo, named("meu-demo-63474b")));
  CHECK(named("ni-samuel-facade").part == "Facade");  // a word, no number

  // Names without a part.
  CHECK(named("faraoni").title == "Faraoni");
  CHECK(named("faraoni").part.empty());
  CHECK(named("bbA").title == "BbA");
  CHECK(named("bbA").part.empty());
}

TEST_CASE("songs that have nothing but a habit of naming in common are not mixed up", "[live]") {
  const Strings instances = {"ni-samuel-violinos", "ni-campos-violinos", "ni-campos2-violinos", "faraoni",     "faraoni2",
                             "bbA",                "bbB",                "bb-ab-viola",         "ni-ab-viola", "default"};
  for (const std::string& a : instances)
    for (const std::string& b : instances) {
      CAPTURE(a, b);
      CHECK(sameSong(named(a), named(b)) == (a == b));
    }
}

TEST_CASE("whatever an instance is called, the human sees a name", "[live]") {
  for (const char* instance : {"default", "a", "-violinos", "ni-", "ni--violinos", "a.b_c", "-"}) {
    CAPTURE(instance);
    CHECK_FALSE(named(instance).title.empty());
    CHECK_FALSE(named(instance).keys.empty());
  }
}

TEST_CASE("a song that is named belongs to everybody who names it so", "[live]") {
  const Identity song = named("bbA", "Samuel");
  CHECK(song.title == "Samuel");
  CHECK(song.song == "Samuel");
  CHECK(song.part == "BbA");
  CHECK(sameSong(song, named("faraoni", " samuel ")));
  CHECK(sameSong(song, named("ni-samuel-violinos")));  // named by its instance alone
  CHECK(sameSong(song, named("ni-cordas-violinos", "Samuel")));
  CHECK(named("ni-cordas-violinos", "Samuel").part == "Violinos");
  CHECK(sameSong(named("a", "Canção do Mar"), named("b", "canção do mar")));
  CHECK(sameSong(named("a", "Canção do Mar"), named("b", "CANÇÃO DO MAR")));

  // The name counts, not the host: one that works on two songs, one after the other.
  CHECK_FALSE(sameSong(named("bbA", "Samuel"), named("bbA", "Campos")));
  CHECK_FALSE(sameSong(named("ni-samuel-violinos", "Campos"), named("ni-samuel-violinos")));

  // An instance that says no more than the song does is no part of it.
  CHECK(named("default", "Samuel").part.empty());
  CHECK(named("samuel", "Samuel").part.empty());
  CHECK(named("bbA", "  ").keys == named("bbA").keys);
}

TEST_CASE("naming the song keeps what is known of the project, not the songs before it", "[live]") {
  // The family has the name already: nothing changes, its other hosts are still found.
  const Identity family = live::withSong(named("ni-samuel-violinos"), "Samuel");
  CHECK(family.title == "Samuel");
  CHECK(family.part == "Violinos");
  CHECK(sameSong(family, named("ni-samuel-violas")));

  // One host for song after song: "bbA" is not what they are known by.
  const Identity first = live::withSong(named("bbA"), "Samuel");
  const Identity second = live::withSong(named("bbA"), "Campos");
  CHECK_FALSE(sameSong(first, second));
  CHECK_FALSE(sameSong(first, named("bbA")));

  // A project with a folder is this song under both names.
  const Identity project = live::identityOfProject(named("default"), files::fromUtf8("D:/Músicas/Mar"), "Mar");
  const Identity both = live::withSong(project, "Canção do Mar");
  CHECK(both.title == "Canção do Mar");
  CHECK(sameSong(both, project));
  CHECK(sameSong(both, named("bbA", "Canção do Mar")));

  const Identity unnamed = live::withSong(project, "");
  CHECK(unnamed.keys == project.keys);
  CHECK(unnamed.title == project.title);
}

TEST_CASE("a project that has a folder is known by it", "[live]") {
  const auto folder = files::fromUtf8("D:/Músicas/Coração");
  const Identity project = live::identityOfProject(named("ni-samuel-violinos"), folder, "Coração valente");
  CHECK(project.title == "Coração valente");
  CHECK(project.part.empty());
  CHECK(project.keys.front().rfind("project:", 0) == 0);
  CHECK(sameSong(project, live::identityOfProject(named("outra"), folder, "k")));
  CHECK_FALSE(sameSong(project, live::identityOfProject(named("outra"), files::fromUtf8("D:/Músicas/Outra"), "Coração valente")));
  CHECK(live::identityOfProject(named("outra"), folder, "").title == "Coração");
#if defined(_WIN32)
  CHECK(sameSong(project, live::identityOfProject(named("outra"), files::fromUtf8("d:/músicas/CORAÇÃO"), "")));
#endif

  // The instance is called after who works on what: "opus" is no song, and works on several.
  const Identity mist = live::identityOfProject(named("opus-neblina"), files::fromUtf8("D:/Músicas/Mar"), "Mar");
  CHECK_FALSE(sameSong(mist, named("opus-neblina")));
  CHECK_FALSE(sameSong(mist, live::identityOfProject(named("opus-neblina"), files::fromUtf8("D:/Músicas/Rio"), "Rio")));
  // Unless project or folder say the same, or the project says nothing.
  CHECK(sameSong(live::identityOfProject(named("ni-samuel-violinos"), folder, "SAMUEL - cordas"), named("ni-samuel-violas")));
  CHECK(sameSong(live::identityOfProject(named("ni-samuel-violinos"), files::fromUtf8("D:/samuel/cordas"), "Cordas"), named("ni-samuel-violas")));
  CHECK(sameSong(live::identityOfProject(named("ni-samuel-violinos"), folder, "k"), named("ni-samuel-violas")));
  // Then it is still the part that its instance is called after, unless all of the song is there.
  const auto strings = files::fromUtf8("D:/Samuel/cordas");
  CHECK(live::identityOfProject(named("ni-samuel-violinos"), strings, "Cordas").part == "Violinos");
  CHECK(live::identityOfProject(named("ni-samuel-violinos"), strings, "Cordas").title == "Samuel");
  CHECK(live::identityOfProject(named("ni-samuel-violinos"), strings, "Samuel").part.empty());
  CHECK(live::identityOfProject(named("ni-samuel-violinos"), files::fromUtf8("D:/Samuel"), "").part.empty());

  // Not saved yet, or the agent has said what it is: the name stays.
  CHECK(live::identityOfProject(named("bbA"), {}, "k").keys == named("bbA").keys);
  const Identity said = live::identityOfProject(named("bbA", "Samuel"), folder, "k");
  CHECK(said.keys == named("bbA", "Samuel").keys);
  CHECK(said.title == "Samuel");
}

TEST_CASE("a project is one song by whatever path it was opened", "[live]") {
  const LiveScope scope;
  const std::filesystem::path folder = scope.outside() / files::fromUtf8("Músicas") / "Mar";
  std::filesystem::create_directories(folder);
  REQUIRE(makeJunction(scope.outside() / "link", folder.parent_path()));
  const Identity project = live::identityOfProject(named("default"), folder, "Mar");
  CHECK(live::identityOfProject(named("outra"), scope.outside() / "link" / "Mar", "Mar").keys.front() == project.keys.front());
  // Also one whose folder is made only now.
  const std::string later = live::folderKey(scope.outside() / "link" / "Rio");
  std::filesystem::create_directories(folder.parent_path() / "Rio");
  CHECK(live::folderKey(folder.parent_path() / "Rio") == later);
  CHECK(live::folderKey(scope.outside() / "link" / "Rio") == later);
  CHECK(later != project.keys.front());

  // The host was started by a double-click, the agent wrote MAXDAW_DATA_DIR itself.
  const std::filesystem::path instances = scope.outside() / "Data" / "instances";
  std::filesystem::create_directories(instances);
  json status = hostStatus(1001, project);
  status["instances"] = files::toUtf8(instances);
  writeHost(status);
  CHECK(live::identityOf("default", instances, "").keys == project.keys);
#if defined(_WIN32)
  CHECK(live::identityOf("default", scope.outside() / "dATA" / "instances", "").keys == project.keys);
#endif
  CHECK(live::identityOf("default", scope.outside() / "Other" / "instances", "").keys != project.keys);
}

TEST_CASE("what a host says of itself counts, also when it has ended", "[live]") {
  const LiveScope scope;
  const auto instances = scope.outside() / files::fromUtf8("dados ção") / "instances";
  const auto elsewhere = scope.outside() / "other" / "instances";
  CHECK(live::identityOf("bbA", instances, "").keys == named("bbA").keys);

  const auto write = [&](long long pid, long long startedAt, const std::filesystem::path& where, const Identity& who) {
    json status = hostStatus(pid, who);
    status["startedAt"] = startedAt;
    status["instances"] = files::toUtf8(where);
    writeHost(status);
  };
  const auto project = [](const std::string& instance, const std::string& name) {
    return live::identityOfProject(named(instance), files::fromUtf8("D:/Músicas/" + name), name);
  };
  write(1003, 10, instances, project("bbA", "Mar"));
  write(1002, 20, instances, project("bbA", "Coração"));  // the one that started last
  write(1001, 30, instances, project("bbB", "Outra"));
  write(1004, 40, elsewhere, project("bbA", "De outro"));

  const Identity found = live::identityOf("bbA", instances, "");
  CHECK(found.title == "Coração");
  CHECK(found.keys == project("bbA", "Coração").keys);
  CHECK(live::identityOf("bbA", elsewhere, "").title == "De outro");
  // A name that is given wins.
  CHECK(live::identityOf("bbA", instances, "Samuel").keys == named("bbA", "Samuel").keys);
}

// --- files, settings, requests ----------------------------------------------------------------

TEST_CASE("a file of the live folder that says nothing is an empty object", "[live]") {
  const LiveScope scope;
  const auto file = live::directory() / "new" / "folder" / "a.json";
  CHECK(live::directory() == scope.path());
  CHECK(live::readObject(file) == json::object());
  CHECK(live::jsonFiles(live::directory() / "new").empty());

  live::writeObject(file, {{"nome", "Refrão"}, {"broken", "a\xff"}});
  CHECK(live::valueOr(live::readObject(file), "nome", std::string()) == "Refrão");  // the rest of it is not lost with one bad byte
  for (const char* content : {"", "{", "[1, 2]", "\"text\"", "{\"a\": 1", "\xff\xfe"}) {
    CAPTURE(content);
    files::writeTextAtomic(file, content);
    CHECK(live::readObject(file) == json::object());
  }

  const json object = {{"number", 3}, {"text", "x"}, {"null", nullptr}};
  CHECK(live::valueOr(object, "number", 0) == 3);
  CHECK(live::valueOr(object, "text", 7) == 7);
  CHECK(live::valueOr(object, "null", std::string("none")) == "none");
  CHECK(live::valueOr(object, "missing", true));
  CHECK(live::valueOr(json::array({1}), "number", 5) == 5);

  audioFile(live::directory() / "new", "b.json", "{}");
  audioFile(live::directory() / "new", "a.json", "{}");
  audioFile(live::directory() / "new", "c.json.tmp", "{}");
  const auto found = live::jsonFiles(live::directory() / "new");
  REQUIRE(found.size() == 2);
  CHECK(found.front().filename() == "a.json");
}

TEST_CASE("MaxDaw Live is on unless it is switched off", "[live]") {
  const LiveScope scope;
  CHECK(live::enabled());
  {
    const ScopedVariable off("MAXDAW_LIVE", "off");
    CHECK_FALSE(live::enabled());
  }
  const ScopedVariable unset("MAXDAW_LIVE", "");
  CHECK(live::enabled());
}

TEST_CASE("the user's live folder is the same by whatever name", "[live]") {
  const LiveScope scope;
  CHECK_FALSE(live::isUsersDirectory());
  {
    const ScopedVariable none("MAXDAW_LIVE_DIR", "");
    CHECK(live::isUsersDirectory());
    CHECK(live::shortcutFile().filename() == "MaxDaw Live.lnk");
  }
  // The window gets it like that from whoever starts it.
  const ScopedVariable given("MAXDAW_LIVE_DIR", files::toUtf8(userDataDirectory() / "other" / ".." / "live"));
  CHECK(live::isUsersDirectory());
}

#if defined(_WIN32)
TEST_CASE("the icon that opens the window is told from other files of its name", "[live]") {
  const LiveScope scope;
  const std::filesystem::path icon = scope.outside() / files::fromUtf8("área de trabalho") / "MaxDaw Live.lnk";
  std::filesystem::create_directories(icon.parent_path());
  std::filesystem::create_directories(live::directory());
  files::writeTextAtomic(live::openerFile(), "x");
  CHECK_FALSE(live::readShortcut(icon));
  CHECK_FALSE(live::removeShortcut(icon));

  for (int twice = 0; twice < 2; ++twice) {
    live::writeShortcut(icon, live::openerFile());
    const auto found = live::readShortcut(icon);
    REQUIRE(found);
    CHECK(std::filesystem::equivalent(found->program, live::openerFile()));  // its folder has an accent
    CHECK(found->taskbarId == live::taskbarId());
  }
  CHECK(live::removeShortcut(icon));
  CHECK_FALSE(std::filesystem::exists(icon));

  files::writeTextAtomic(icon, "x");
  CHECK_FALSE(live::readShortcut(icon));
  CHECK_FALSE(live::removeShortcut(icon));
  CHECK(std::filesystem::exists(icon));
  CHECK(expectError([&] { live::writeShortcut(scope.outside() / "nowhere" / "MaxDaw Live.lnk", live::openerFile()); }).code == errc::io);
}
#endif

TEST_CASE("the window's settings stay as the human left them", "[live]") {
  const LiveScope scope;
  CHECK(live::settings() == live::Settings{});
  CHECK(live::settings().automatic);
  CHECK_FALSE(live::settings().sound);  // no recording is heard before the human asks for it

  live::changeSettings([](live::Settings& now) {
    now.sound = true;
    now.withSong = true;
    now.bounds = "10 20 300 400";
  });
  live::changeSettings([](live::Settings& now) { now.closedAt = 5; });
  live::Settings expected;
  expected.sound = true;
  expected.withSong = true;
  expected.bounds = "10 20 300 400";
  expected.closedAt = 5;
  CHECK(live::settings() == expected);

  live::changeSettings([](live::Settings& now) { now.volume = 7; });
  CHECK(live::settings().volume == 1);
  // What this version does not know stays, and what an earlier one has not written is as before.
  json content = live::readObject(live::directory() / "settings.json");
  content["later"] = 5;
  content.erase("withSong");
  live::writeObject(live::directory() / "settings.json", content);
  live::Settings known;
  known.withSong = true;
  CHECK_FALSE(live::settings().withSong);
  CHECK(live::settings(known).withSong);
  live::changeSettings([](live::Settings& now) { now.volume = 0.5; });
  CHECK_FALSE(live::readObject(live::directory() / "settings.json").contains("withSong"));
  live::changeSettings([](live::Settings& now) { now.volume = 1; });
  live::changeSettings([](live::Settings& now) { now.onTop = !now.onTop; }, known);
  CHECK(live::settings().withSong);
  CHECK(live::readObject(live::directory() / "settings.json").at("later") == 5);
  live::changeSettings([](live::Settings& now) {
    now.withSong = false;
    now.onTop = !now.onTop;
  });

  // Edited by hand, and wrongly: what can be understood of it counts.
  const auto file = live::directory() / "settings.json";
  live::writeObject(file, {{"sound", "yes"}, {"volume", -3}, {"onTop", true}, {"automatic", nullptr}});
  expected = {};
  expected.volume = 0;
  expected.onTop = true;
  CHECK(live::settings() == expected);
  files::writeTextAtomic(file, "{\"sound\": tr");
  CHECK(live::settings() == live::Settings{});
}

TEST_CASE("two programs that change the settings at once lose nothing", "[live]") {
  const LiveScope scope;
  const auto count = [] {
    for (int i = 0; i < 20; ++i) live::changeSettings([](live::Settings& now) { ++now.closedAt; });
  };
  std::thread other(count);
  count();
  other.join();
  CHECK(live::settings().closedAt == 40);
}

TEST_CASE("the window runs while its process does", "[live]") {
  const LiveScope scope;
  CHECK_FALSE(live::viewerRuns());
  live::writeViewer(true);
  CHECK(live::viewerRuns());
  CHECK(live::readObject(live::directory() / "viewer.json").at("sound") == true);
  CHECK(live::viewerVersion() == kVersion);

  // It crashed, and Windows gave its number to another program.
  json content = live::readObject(live::directory() / "viewer.json");
  content["startedAt"] = content["startedAt"].get<long long>() + 1;
  live::writeObject(live::directory() / "viewer.json", content);
  CHECK_FALSE(live::viewerRuns());
  CHECK(live::viewerVersion().empty());
  files::writeTextAtomic(live::directory() / "viewer.json", "{");
  CHECK_FALSE(live::viewerRuns());

  live::writeViewer(false);
  CHECK(live::viewerRuns());
  live::removeViewer();
  CHECK_FALSE(live::viewerRuns());
  CHECK_NOTHROW(live::removeViewer());

  // Another live folder has a window of its own.
  const std::string lock = live::viewerLockName();
  const ScopedVariable folder("MAXDAW_LIVE_DIR", files::toUtf8(scope.outside() / "other"));
  CHECK(live::viewerLockName() != lock);
}

TEST_CASE("names of new files sort by time", "[live]") {
  Strings ids;
  for (int i = 0; i < 200; ++i) ids.push_back(live::newId());
  CHECK(std::set<std::string>(ids.begin(), ids.end()).size() == ids.size());
  const auto unsorted = std::is_sorted_until(ids.begin(), ids.end());
  CAPTURE(unsorted == ids.end() ? std::string("sorted") : *(unsorted - 1) + " before " + *unsorted);
  CHECK(unsorted == ids.end());
}

TEST_CASE("the window gets each request once, in the order of asking", "[live]") {
  const LiveScope scope;
  CHECK(live::takeRequests().empty());
  live::request({{"do", "show"}});
  live::request({{"do", "listen"}, {"what", "song"}, {"keys", {"song:canção"}}});
  audioFile(live::directory() / "requests", "0-damaged.json", "{\"do\": \"sto");
  audioFile(live::directory() / "requests", "readme.txt");

  const std::vector<json> asked = live::takeRequests();
  REQUIRE(asked.size() == 2);
  CHECK(asked[0] == json{{"do", "show"}});
  CHECK(asked[1].at("keys").at(0) == "song:canção");
  CHECK(live::takeRequests().empty());

  // Asked of a window that did not come up. Hours later nobody wants to hear it any more.
  live::request({{"do", "listen"}});
  for (const auto& file : live::jsonFiles(live::directory() / "requests")) makeOlder(file, 2min);
  CHECK(live::takeRequests().empty());
  CHECK(live::jsonFiles(live::directory() / "requests").empty());
}

// --- cleaning ----------------------------------------------------------------------------------

TEST_CASE("cleaning removes what is a week old and nothing else", "[live]") {
  const LiveScope scope;
  const auto exists = [&](const char* file) { return std::filesystem::exists(scope.path() / file); };
  const auto old = [&](const char* file) { makeOlder(scope.path() / file, kEightDays); };
  CHECK_NOTHROW(live::clean());  // no folder yet

  // Hosts: ended long ago, ended just now, and one that has been running for more than a week.
  for (const long long pid : {1001LL, 1002LL}) writeHost(hostStatus(pid, named("ni-samuel-violinos")));
  writeHost(runningHost(named("bbA")));
  const std::string self = std::to_string(currentProcessId()) + ".json";
  for (const std::string& name : {std::string("1001.json"), std::string("1002.json"), self}) live::writeObject(scope.path() / "projects" / name, {{"revision", 1}});
  old("hosts/1001.json");
  old(("hosts/" + self).c_str());

  toAgents(named("bbA"), "antiga");
  toAgents(named("bbA"), "nova");
  old("messages/m1.json");
  live::request({{"do", "show"}});
  live::writeObject(scope.path() / "requests" / "0.json", {{"do", "show"}});
  old("requests/0.json");
  live::changeSettings([](live::Settings& now) { now.sound = true; });
  old("settings.json");
  for (const char* folder : {"app/1", "app/2", "app/3", "listen"}) audioFile(scope.path() / folder, "MaxDaw Live.exe");
  makeOlder(scope.path() / "app/1", 2h);
  makeOlder(scope.path() / "app/2", 1h);

  live::clean();
  CHECK_FALSE(exists("hosts/1001.json"));
  CHECK_FALSE(exists("projects/1001.json"));
  CHECK(exists("hosts/1002.json"));
  CHECK(exists("projects/1002.json"));
  CHECK(exists(("hosts/" + self).c_str()));
  CHECK(exists(("projects/" + self).c_str()));
  CHECK(textsOf(live::messages()) == Strings{"nova"});
  CHECK(live::takeRequests().size() == 1);
  CHECK(live::settings().sound);
  CHECK_FALSE(exists("app/1"));  // the programs of the last two versions stay
  CHECK(exists("app/2/MaxDaw Live.exe"));
  CHECK(exists("app/3/MaxDaw Live.exe"));
  CHECK(exists("listen/MaxDaw Live.exe"));
}

TEST_CASE("cleaning removes old audio with what describes it, never a file of the agent's", "[live]") {
  if (!diskHasRoom()) SKIP("less than 6 GB free: audio goes whatever its age");
  const LiveScope scope;
  const Identity song = named("ni-samuel-violinos");
  const std::int64_t longAgo = live::nowMs() - std::chrono::duration_cast<std::chrono::milliseconds>(kEightDays).count();
  const auto own = audioFile(scope.outside() / "take", "violas.wav");

  const live::Said part = handOver(song, "Violas", own);
  const live::Said words = tells(said(song, "Gravando"));
  json content = live::readObject(live::directory() / "said" / (part.id + ".json"));
  content["at"] = longAgo;
  live::writeObject(live::directory() / "said" / (part.id + ".json"), content);

  const std::string fresh = keepRecording(song, "Violinos", live::nowMs());
  const std::string stale = keepRecording(song, "Violinos", longAgo);
  // A description that names a file outside the folder: only ever one of ours is meant.
  const auto outside = audioFile(scope.path(), "outside.wav");
  keepRecording(song, "Violinos", longAgo, {{"audio", "../outside.wav"}});
  keepRecording(song, "Violinos", longAgo, {{"audio", files::toUtf8(own)}});
  // One that is being recorded, and one whose host crashed in the middle of it.
  audioFile(live::recordingsDirectory(), "now.part");
  makeOlder(audioFile(live::recordingsDirectory(), "1766900000000-7-000001.part"), 2h);
  makeOlder(audioFile(live::directory() / "audio", "1766900000000-7-000002.wav"), 2h);
  // The folder can be one that somebody keeps music in.
  makeOlder(audioFile(live::recordingsDirectory(), "Voz da Ana - take 1.wav"), 2h);
  makeOlder(audioFile(live::directory() / "audio", "guitarra.wav"), 2h);

  live::clean();
  CHECK_FALSE(std::filesystem::exists(part.audio));
  CHECK_FALSE(std::filesystem::exists(live::directory() / "said" / (part.id + ".json")));
  CHECK(std::filesystem::exists(live::directory() / "said" / (words.id + ".json")));
  CHECK(std::filesystem::exists(live::recordingsDirectory() / (fresh + ".wav")));
  CHECK(std::filesystem::exists(live::recordingsDirectory() / (fresh + ".json")));
  CHECK_FALSE(std::filesystem::exists(live::recordingsDirectory() / (stale + ".wav")));
  CHECK_FALSE(std::filesystem::exists(live::recordingsDirectory() / (stale + ".json")));
  CHECK(std::filesystem::exists(live::recordingsDirectory() / "now.part"));
  CHECK_FALSE(std::filesystem::exists(live::recordingsDirectory() / "1766900000000-7-000001.part"));
  CHECK_FALSE(std::filesystem::exists(live::directory() / "audio" / "1766900000000-7-000002.wav"));
  CHECK(std::filesystem::exists(live::recordingsDirectory() / "Voz da Ana - take 1.wav"));
  CHECK(std::filesystem::exists(live::directory() / "audio" / "guitarra.wav"));
  CHECK(files::readText(own) == "RIFF");
  CHECK(std::filesystem::exists(outside));
}

TEST_CASE("cleaning leaves a new file alone that it cannot read just now", "[live]") {
  const LiveScope scope;
  const auto description = audioFile(live::directory() / "said", "1-2-3.json", "");
  const auto notes = audioFile(live::recordingsDirectory(), "notes.json", "{\"mine\": true}");
  live::clean();
  CHECK(std::filesystem::exists(description));
  CHECK(std::filesystem::exists(notes));

  // Its audio is not without an owner either, however old it is.
  const auto audio = audioFile(live::directory() / "audio", "1-2-3.wav");
  makeOlder(audio, 2h);
  live::clean();
  CHECK(std::filesystem::exists(audio));

  audioFile(live::directory() / "said", "1-2-3.json", "");
  makeOlder(description, kEightDays);
  live::clean();
  CHECK_FALSE(std::filesystem::exists(description));
}

TEST_CASE("above its limit the oldest audio goes first, and the newest mix of a song last", "[live]") {
  const LiveScope scope;
  const Identity samuel = named("ni-samuel-violinos");
  const Identity campos = named("ni-campos-violinos");
  const std::int64_t now = live::nowMs();
  constexpr std::uintmax_t kGigabyte = 1ull << 30;
  const auto keep = [&](const Identity& who, std::int64_t age, bool mix) {
    const std::string id = keepRecording(who, "x", now - age, {{"mix", mix}});
    makeHuge(live::recordingsDirectory() / (id + ".wav"), kGigabyte * 7 / 10);
    return id;
  };
  // 2 GB are kept: with the mixes of both songs there is room for none of the others.
  const std::string oldMix = keep(samuel, 6000, true);
  const std::string mix = keep(samuel, 5000, true);
  const std::string otherMix = keep(campos, 9000, true);
  const std::string take = keep(samuel, 1000, false);

  live::clean();
  const auto kept = [](const std::string& id) {
    const bool audio = std::filesystem::exists(live::recordingsDirectory() / (id + ".wav"));
    CHECK(audio == std::filesystem::exists(live::recordingsDirectory() / (id + ".json")));
    return audio;
  };
  CHECK(kept(mix));
  CHECK(kept(otherMix));
  CHECK_FALSE(kept(oldMix));
  CHECK_FALSE(kept(take));

  if (!diskHasRoom()) return;
  const std::string first = keepRecording(samuel, "x", now - 900);
  const std::string second = keepRecording(samuel, "x", now - 800);
  makeHuge(live::recordingsDirectory() / (first + ".wav"), kGigabyte / 2);
  makeHuge(live::recordingsDirectory() / (second + ".wav"), kGigabyte / 2);
  live::clean();
  CHECK(kept(second));
  CHECK_FALSE(kept(first));
}

// --- what an agent says ------------------------------------------------------------------------

TEST_CASE("what an agent says is written down for whoever looks", "[live]") {
  const LiveScope scope;
  live::Said what = said(named("ni-samuel-violinos"), "Vou gravar as cordas: \"refrão\"");
  what.next = "os metais";
  what.step = 3;
  what.of = 8;
  const std::int64_t before = live::nowMs();
  const live::Said told = tells(what);
  CHECK(told.at >= before);
  CHECK(told.audio.empty());

  const auto file = live::directory() / "said" / (told.id + ".json");
  const live::Said read = live::saidFromJson(told.id, live::readObject(file));
  CHECK(read.id == told.id);
  CHECK(read.at == told.at);
  CHECK(read.by == "composer");
  CHECK(read.keys == what.keys);
  CHECK(read.title == "Samuel");
  CHECK(read.text == what.text);
  CHECK(read.next == "os metais");
  CHECK(read.step == 3);
  CHECK(read.of == 8);
  CHECK(read.part.empty());
  CHECK_FALSE(read.mix);
  CHECK(read.audio.empty());
  CHECK_FALSE(std::filesystem::exists(live::directory() / "audio"));

  // Damaged, or from somebody who means harm: never a file outside the folder.
  const live::Said odd = live::saidFromJson("x", {{"at", "now"}, {"step", "three"}, {"keys", "song:a"}, {"audio", "../../secret.wav"}});
  CHECK(odd.at == 0);
  CHECK(odd.step == 0);
  CHECK(odd.keys.empty());
  CHECK(odd.audio == live::directory() / "audio" / "secret.wav");
}

TEST_CASE("audio that is handed over is copied, and a part given again replaces the one before", "[live]") {
  const LiveScope scope;
  const Identity samuel = named("ni-samuel-violas");
  const auto own = audioFile(scope.outside() / files::fromUtf8("gravações"), "refrão.WAV", "first");

  const live::Said first = handOver(samuel, "Violas", own);
  CHECK(first.source == files::toUtf8(own));
  CHECK(first.audio.parent_path() == live::directory() / "audio");
  CHECK(first.audio.extension() == ".WAV");
  CHECK(files::readText(first.audio) == "first");
  const live::Said cellos = handOver(samuel, "Violoncelos", own);
  const live::Said elsewhere = handOver(named("ni-campos-violas"), "Violas", own);
  const live::Said mix = handOver(samuel, "", own);

  files::writeTextAtomic(own, "second");
  const live::Said second = handOver(named("bb-samuel-tudo"), "Violas", own);  // by another host of the song
  handOver(samuel, "", own);
  std::filesystem::remove(own);
  CHECK(files::readText(second.audio) == "second");
  CHECK_FALSE(std::filesystem::exists(first.audio));
  CHECK_FALSE(live::readObject(live::directory() / "said" / (first.id + ".json")).contains("audio"));
  CHECK(std::filesystem::exists(cellos.audio));
  CHECK(std::filesystem::exists(elsewhere.audio));  // the violas of another song
  CHECK(files::readText(mix.audio) == "first");     // the human may want to compare
}

TEST_CASE("audio that is not there is an error, and nothing is said", "[live]") {
  const LiveScope scope;
  const auto missing = scope.outside() / files::fromUtf8("não existe.wav");
  const auto error = expectError([&] { handOver(named("bbA"), "Violas", missing); });
  CHECK(error.code == errc::notFound);
  CHECK(std::string(error.what()).find("não existe.wav") != std::string::npos);
  CHECK_FALSE(error.hint.empty());
  CHECK(expectError([&] { handOver(named("bbA"), "Violas", scope.outside()); }).code == errc::notFound);  // a folder
  CHECK(live::jsonFiles(live::directory() / "said").empty());
}

// --- what the human says ------------------------------------------------------------------------

TEST_CASE("a message is there until an agent has read it, and shows who did", "[live]") {
  const LiveScope scope;
  CHECK(live::messages().empty());
  const Identity song = named("ni-samuel-violinos");
  const live::Message sent = toAgents(song, "Os violinos estão agressivos demais");
  CHECK(sent.id == "m1");
  CHECK(sent.at > 0);

  const auto now = [&] {
    const auto all = live::messages(song.keys);
    REQUIRE(all.size() == 1);
    return all.front();
  };
  CHECK(now().text == "Os violinos estão agressivos demais");
  CHECK(now().byKind == "human");
  CHECK(now().title == "Samuel");
  CHECK(now().delivered == 0);
  CHECK(live::unread(live::messages(), "composer").size() == 1);

  live::markDelivered({"m1"}, "composer");
  const std::int64_t delivered = now().delivered;
  CHECK(delivered >= sent.at);
  CHECK(now().read == 0);  // it got it; whether it looked at it, only it can say
  CHECK(live::unread(live::messages(), "composer").size() == 1);

  live::markRead({"m1", "m99"}, "composer");
  CHECK(now().read >= delivered);
  CHECK(now().readBy == "composer");
  CHECK(now().delivered == delivered);
  CHECK(live::unread(live::messages(), "composer").empty());

  // Each agent reads it for itself; the first one is remembered as such.
  CHECK(live::unread(live::messages(), "mixer").empty());  // to who comes later it is settled
  CHECK(live::unread(live::messages(), "mixer", sent.at).size() == 1);
  CHECK(live::unread(live::messages(), "composer", sent.at).empty());
  live::markRead({"m1"}, "mixer");
  live::markRead({"m1"}, "mixer");
  live::markDelivered({"m1"}, "composer");
  CHECK(live::unread(live::messages(), "mixer", sent.at).empty());
  REQUIRE(now().readers.size() == 2);
  CHECK(now().readers[1].by == "mixer");
  CHECK(now().readBy == "composer");
  CHECK(now().delivered == delivered);
  CHECK(live::messages().size() == 1);  // no m99
}

TEST_CASE("an answer reads the message, and further ones are added", "[live]") {
  const LiveScope scope;
  const Identity song = named("bbA");
  toAgents(song, "Mais suave", /*stop=*/true);
  toAgents(song, "E mais lento");

  const live::Message answered = live::answer("m1", "composer", "Certo: regravo do compasso 5");
  CHECK(answered.read > 0);
  CHECK(answered.delivered > 0);
  CHECK(answered.readBy == "composer");
  live::answer("m1", "mixer", "E eu abaixo o volume");
  const auto all = live::messages(song.keys);
  REQUIRE(all.size() == 2);
  REQUIRE(all[0].replies.size() == 2);
  CHECK(all[0].replies[0].text == "Certo: regravo do compasso 5");
  CHECK(all[0].replies[0].by == "composer");
  CHECK(all[0].replies[0].at > 0);
  CHECK(all[0].replies[1].by == "mixer");
  CHECK(all[0].readBy == "composer");
  CHECK(all[0].stop);
  CHECK(textsOf(live::unread(all, "composer")) == Strings{"E mais lento"});

  for (const char* id : {"m3", "", "m", "x1", "../settings", "m1.json", "m1/../m1", "m-1", "m99999999999999999999"}) {
    CAPTURE(id);
    CHECK(expectError([&] { live::answer(id, "composer", "?"); }).code == errc::notFound);
  }
}

TEST_CASE("a message that waits too long can stop the agents, one that was read cannot", "[live]") {
  const LiveScope scope;
  const Identity song = named("bbA");
  toAgents(song, "Lida");
  toAgents(song, "Não lida");
  live::markRead({"m1"}, "composer");
  live::makeStop("m1");
  live::makeStop("m2");
  live::makeStop("m3");
  const auto all = live::messages();
  REQUIRE(all.size() == 2);
  CHECK_FALSE(all[0].stop);
  CHECK(all[1].stop);
  CHECK(all[1].read == 0);

  live::Message message = all[1];
  message.about = "Violas, compassos 5-8";
  const CommandError error = live::stopError(message, "composer");
  CHECK(error.code == errc::state);
  CHECK(std::string(error.what()).find("Não lida") != std::string::npos);
  CHECK(std::string(error.what()).find("Violas, compassos 5-8") != std::string::npos);
  CHECK(error.hint.find("--id m2") != std::string::npos);
}

TEST_CASE("a message that holds the agents does so until the human speaks again", "[live]") {
  const LiveScope scope;
  const Identity samuel = named("ni-samuel-violinos");
  const Identity campos = named("ni-campos-violinos");
  const auto hold = [](const Identity& who) {
    live::Message message;
    message.by = "Felipe";
    message.keys = who.keys;
    message.text = "Pare aqui e espere";
    message.hold = true;
    return live::send(message);
  };
  const auto holding = [] {
    Strings ids;
    for (const live::Message& message : live::messages())
      if (message.holds()) ids.push_back(message.id);
    return ids;
  };
  CHECK(hold(samuel).stop);
  hold(campos);
  live::markRead({"m1"}, "composer");
  live::answer("m1", "composer", "Parei");
  CHECK(holding() == Strings{"m1", "m2"});
  const CommandError error = live::stopError(live::messages()[0], "composer");
  CHECK(error.hint.find("live.messages --wait") != std::string::npos);
  CHECK(error.hint.find("--id m1 --goOn") != std::string::npos);

  // What another agent says is no answer of the human's.
  live::Message agent;
  agent.by = "mixer";
  agent.byKind = "agent";
  agent.keys = samuel.keys;
  agent.text = "Terminei";
  live::send(agent);
  CHECK(holding() == Strings{"m1", "m2"});
  toAgents(samuel, "Pode continuar, mais suave");
  CHECK(holding() == Strings{"m2"});
  // Nobody goes on before they know what the human has said.
  CHECK_FALSE(live::messages()[0].resumes);
  REQUIRE(live::messages().back().resumes);
  const CommandError word = live::stopError(live::messages().back(), "composer");
  CHECK(std::string(word.what()).find("has written after the stop") != std::string::npos);
  CHECK(word.hint.find("live.reply --id m4") != std::string::npos);
  CHECK_FALSE(toAgents(samuel, "E sem pressa").resumes);
  CHECK(live::messages()[0].hold);
  // Over, with a word that explains it: it is a stop to be read like any other.
  CHECK_FALSE(live::messages()[0].isSettled());
  CHECK(textsOf(live::unread(live::messages(samuel.keys), "mixer", 0)) == Strings{"Pare aqui e espere", "Pode continuar, mais suave", "E sem pressa"});
  const CommandError over = live::stopError(live::messages()[0], "mixer");
  CHECK(std::string(over.what()).find("said stop and wait") != std::string::npos);
  CHECK(over.hint.find("They have written again since") != std::string::npos);
  CHECK_FALSE(live::noticeJson({live::messages()[0]}, "mixer").at("messages").at(0).contains("hold"));

  // Let go without a word: there is nothing left to hear.
  live::release(campos.keys);
  CHECK(holding().empty());
  CHECK(live::messages()[1].isSettled());
  CHECK(live::unread(live::messages(campos.keys), "mixer", 0).empty());
}

TEST_CASE("every host of a song gets what is said about it, and no other", "[live]") {
  const LiveScope scope;
  // The window writes to the song as it knows it: under all the names of its hosts.
  Identity asShown = named("ni-samuel-violinos");
  asShown.keys.push_back("project:d:/músicas/samuel");
  toAgents(asShown, "Mais suave");
  toAgents(named("ni-campos-violas"), "Mais forte");
  toAgents(Identity{}, "Para ninguém");
  toAgents(named("default", "samuel"), "Pelo nome");

  const Strings both = {"Mais suave", "Pelo nome"};
  CHECK(textsOf(live::messages(named("ni-samuel-violinos").keys)) == both);
  CHECK(textsOf(live::messages(named("ni-samuel-trompas").keys)) == both);
  CHECK(textsOf(live::messages(named("bbA", "Samuel").keys)) == both);
  CHECK(textsOf(live::messages({"project:d:/músicas/samuel"})) == Strings{"Mais suave"});
  CHECK(textsOf(live::messages(named("ni-campos-violas").keys)) == Strings{"Mais forte"});
  CHECK(live::messages(named("faraoni").keys).empty());
  CHECK(live::messages().size() == 4);

  // What one of them has read is read: the other need not hear it again.
  live::markRead({"m1"}, "composer");
  CHECK(textsOf(live::unread(live::messages(named("ni-samuel-trompas").keys), "mixer")) == Strings{"Pelo nome"});
}

TEST_CASE("agents hear each other, and not themselves", "[live]") {
  const LiveScope scope;
  live::Message message;
  message.by = "composer";
  message.byKind = "agent";
  message.keys = named("bbA").keys;
  message.text = "As violas estão prontas";
  live::send(message);
  message.byKind = "human";  // a human may have the name of an agent
  message.text = "Ótimo";
  live::send(message);
  CHECK(textsOf(live::unread(live::messages(), "composer")) == Strings{"Ótimo"});
  CHECK(live::unread(live::messages(), "mixer").size() == 2);
}

TEST_CASE("a message for a song that nobody works on yet waits for the first host", "[live]") {
  const LiveScope scope;
  toAgents(named("default", "Samuel"), "Comece pelas cordas", /*stop=*/true);
  const live::View view = look();
  REQUIRE(view.songs.size() == 1);
  CHECK(view.songs[0].title == "Samuel");
  CHECK_FALSE(view.songs[0].running());
  CHECK(view.songs[0].hosts.empty());
  CHECK(view.songs[0].toListenTo().empty());

  writeHost(runningHost(named("ni-samuel-violinos")));
  const auto waiting = live::unread(live::messages(named("ni-samuel-violinos").keys), "composer");
  REQUIRE(waiting.size() == 1);
  CHECK(waiting[0].stop);
  const live::View later = look();
  REQUIRE(later.songs.size() == 1);
  CHECK(later.songs[0].hosts.size() == 1);
  CHECK(later.songs[0].messages.size() == 1);
}

TEST_CASE("message ids are never used twice, and sort as numbers", "[live]") {
  const LiveScope scope;
  const Identity song = named("bbA");
  std::vector<std::thread> senders;
  for (int i = 0; i < 3; ++i)
    senders.emplace_back([&song] {
      for (int j = 0; j < 4; ++j) toAgents(song, "x");
    });
  for (std::thread& sender : senders) sender.join();
  Strings ids;
  for (const auto& message : live::messages()) ids.push_back(message.id);
  CHECK(ids == Strings{"m1", "m2", "m3", "m4", "m5", "m6", "m7", "m8", "m9", "m10", "m11", "m12"});

  // Old ones are cleaned away: an agent that answers m12 must not answer another one.
  for (const auto& file : live::jsonFiles(live::directory() / "messages")) std::filesystem::remove(file);
  CHECK(toAgents(song, "x").id == "m13");
  std::filesystem::remove(live::directory() / "messages" / "last");
  CHECK(toAgents(song, "x").id == "m14");
}

TEST_CASE("damaged and foreign files among the messages are passed over", "[live]") {
  const LiveScope scope;
  const Identity song = named("bbA");
  toAgents(song, "Boa");
  const auto folder = live::directory() / "messages";
  audioFile(folder, "m2.json", "{\"at\": 5, \"text\": \"cort");
  audioFile(folder, "m3.json", "[]");
  audioFile(folder, "m4.json", "");
  live::writeObject(folder / "m5.json", {{"at", 5}, {"keys", 3}, {"text", 7}, {"stop", "yes"}, {"replies", "none"}});
  live::writeObject(folder / "m6.json", {{"at", 6}, {"keys", song.keys}, {"text", "Meia"}, {"replies", {1, {{"text", "sim"}}}}});
  live::writeObject(folder / "notes.json", {{"at", 1}, {"text", "mine"}, {"keys", song.keys}});
  live::writeObject(folder / "mx.json", {{"at", 1}, {"text", "mine"}, {"keys", song.keys}});
  audioFile(folder, "m7.txt", "x");

  CHECK(textsOf(live::messages(song.keys)) == Strings{"Boa", "Meia"});
  CHECK(live::messages().size() == 3);  // with m5, which is for nobody
  CHECK_NOTHROW(live::markRead({"m2", "m3", "m4"}, "composer"));
  CHECK(files::readText(folder / "m2.json") == "{\"at\": 5, \"text\": \"cort");
  CHECK(expectError([] { live::answer("m2", "composer", "?"); }).code == errc::notFound);
  CHECK(live::answer("m6", "composer", "Ok").replies.back().text == "Ok");
  CHECK(toAgents(song, "Depois").id == "m7");  // m2 to m4 were ids once
}

TEST_CASE("every change of a message is seen, also one in the same tick of the clock", "[live]") {
  const LiveScope scope;
  CHECK(live::messagesVersion() == 0);
  const Identity song = named("bbA");
  const auto folder = live::directory() / "messages";
  toAgents(song, "Pare", /*stop=*/true);

  // A host looks at the messages between two changes. An agent that read this one would else
  // stay stopped until somebody writes the next.
  const std::int64_t version = live::messagesVersion();
  const auto tick = std::filesystem::last_write_time(folder);
  live::markRead({"m1"}, "composer");
  std::filesystem::last_write_time(folder, tick);
  CHECK(live::messagesVersion() != version);

  // With nothing new for a while they are not read again and again.
  makeOlder(folder, 5s);
  CHECK(live::messagesVersion() == live::messagesVersion());
  const std::int64_t quiet = live::messagesVersion();
  toAgents(song, "Continue");
  CHECK(live::messagesVersion() != quiet);
}

TEST_CASE("the notice to an agent says what to do with it", "[live]") {
  live::Message first;
  first.id = "m4";
  first.text = "Mais suave";
  first.about = "Violas, compassos 5-8";
  first.stop = true;
  live::Message second;
  second.id = "m5";
  second.by = "mixer";
  second.byKind = "agent";
  second.text = "Pronto";
  second.comment = "n7";
  second.instance = "ni-samuel-violas";
  const json notice = live::noticeJson({first, second}, "composer");
  CHECK(notice.at("messages").at(0) == json{{"id", "m4"}, {"text", "Mais suave"}, {"about", "Violas, compassos 5-8"}, {"stop", true}});
  CHECK(notice.at("messages").at(1) == json{{"id", "m5"}, {"text", "Pronto"}, {"comment", "n7"}, {"instance", "ni-samuel-violas"}, {"by", "mixer"}});
  CHECK(notice.at("hint").get<std::string>().find("live.reply --id m4") != std::string::npos);

  // The human's word goes first; an agent's is not theirs.
  CHECK(live::noticeJson({second, first}, "composer").at("hint") == notice.at("hint"));
  const std::string other = live::noticeJson({second}, "composer").at("hint").get<std::string>();
  CHECK(other.find("The human follows") == std::string::npos);
  CHECK(other.find("mixer") != std::string::npos);
  CHECK(other.find("live.reply --id m5") != std::string::npos);

  // One that somebody of that name has read elsewhere asks for no second answer.
  first.readers = {{"composer", 1}};
  const json again = live::noticeJson({first}, "composer");
  CHECK(again.at("messages").at(0).at("readElsewhere") == true);
  CHECK(again.at("hint").get<std::string>().find("live.reply") == std::string::npos);
  CHECK(live::noticeJson({first, second}, "composer").at("hint").get<std::string>().find("--id m5") != std::string::npos);
}

TEST_CASE("what was said before there was a host for it is of the song that follows", "[live]") {
  const LiveScope scope;
  const Identity plain = named("default");
  Identity song = plain;
  song.keys = {"instance:default@77-1"};
  tells(said(plain, "Vou começar pelo baixo"));
  toAgents(plain, "Com calma");
  toAgents(named("ni-samuel-violinos"), "De outra música");
  const std::int64_t since = live::nowMs();
  live::adoptSaid(plain.keys, song.keys, since);  // too long ago
  live::adoptMessages(plain.keys, song.keys, since);
  CHECK(look().find(song.keys) == nullptr);
  live::adoptSaid(plain.keys, song.keys, since - 60000);
  live::adoptMessages(plain.keys, song.keys, since - 60000);
  const live::View view = look();
  REQUIRE(view.find(song.keys) != nullptr);
  CHECK(textsOf(view.find(song.keys)->feed) == Strings{"Vou começar pelo baixo", "Com calma"});
  CHECK(view.find(plain.keys) == nullptr);  // the name is free for the next song
  CHECK(view.songs.size() == 2);
}

// --- as the window reads it ----------------------------------------------------------------------

// A host whose agents have worked on its project between these moments.
json workedOn(const Identity& who, std::int64_t from, std::int64_t to) {
  json status = hostStatus(1001, who, to);
  status["worked"] = {from, to};
  return status;
}

// As `live.say --song` does it in a host with the project `beside`.
live::Said namesSong(const Identity& beside, const std::string& song, const std::string& text, const std::filesystem::path& audio = {}) {
  live::Said what = said(named(beside.instance, song), text);
  what.beside = beside.keys;
  what.instance = beside.instance;
  if (!audio.empty()) what.part = "Baixo";
  return tells(what, audio);
}

// Whose sentences those of `who` are.
Strings saidOf(const live::View& view, const Identity& who) {
  const live::Song* song = view.find(who.keys);
  return song == nullptr ? Strings() : textsOf(song->feed);
}

TEST_CASE("what comes after tells which project the agent has given a name to", "[live]") {
  const LiveScope scope;
  Identity mar = named("default");
  mar.keys = {"project:d:/músicas/mar"};
  mar.title = "Mar";
  Identity next = named("default");
  next.keys = {"instance:default@77-2"};
  next.title = "Neblina";
  const std::int64_t begin = live::nowMs();
  nextMoment();
  const json before = {{"keys", mar.keys}, {"title", mar.title}, {"worked", {begin, begin}}};
  const auto turned = [&](std::int64_t from) {
    json status = workedOn(next, from, from);
    status["instances"] = files::toUtf8(instancesDirectory());
    status["before"] = json::array({before});
    return status;
  };
  const auto onMar = [&](std::int64_t to) {
    json status = workedOn(mar, begin, to);
    status["instances"] = files::toUtf8(instancesDirectory());
    return status;
  };

  SECTION("nothing yet: the one that is open") {
    writeHost(onMar(begin));
    namesSong(mar, "Neblina", "Vou começar a Neblina");
    CHECK(saidOf(look(), mar) == Strings{"Vou começar a Neblina"});
    CHECK(look().songs.size() == 1);
  }
  SECTION("work on the one that was open: that") {
    namesSong(mar, "Neblina", "Agora o baixo da Neblina");
    writeHost(onMar(live::nowMs()));
    CHECK(saidOf(look(), mar) == Strings{"Agora o baixo da Neblina"});
  }
  SECTION("another one of that name: this, and the two are not one song") {
    namesSong(mar, "neblina", "Vou começar a Neblina");
    // The human answers in a window that still shows both as one.
    Identity both = mar;
    both.keys.push_back("song:neblina");
    toAgents(both, "Com calma");
    writeHost(turned(live::nowMs()));
    const live::View view = look();
    CHECK(saidOf(view, next) == Strings{"Vou começar a Neblina", "Com calma"});
    REQUIRE(view.find(next.keys) != nullptr);
    CHECK_FALSE(mar.shares(view.find(next.keys)->keys));
  }
  SECTION("another one of another name: neither") {
    next.title = "Cinzas";
    namesSong(mar, "Neblina", "Vou começar a Neblina");
    writeHost(turned(live::nowMs()));
    CHECK(saidOf(look(), next).empty());
    CHECK(saidOf(look(), named("default", "Neblina")) == Strings{"Vou começar a Neblina"});
  }
  SECTION("a part was made before it was handed over") {
    namesSong(mar, "Neblina", {}, audioFile(scope.outside(), "baixo.wav"));
    writeHost(turned(live::nowMs()));
    CHECK(saidOf(look(), next).empty());
    CHECK(saidOf(look(), named("default", "Neblina")).size() == 1);
  }
  SECTION("one of that name that was there before: this, and not the one that is open") {
    // The mix of the song before, or a word about it, when the next one is begun already.
    nextMoment();
    const std::int64_t later = live::nowMs();
    nextMoment();
    const bool mix = GENERATE(true, false);
    live::Said what = said(named("default", "Mar"), mix ? "" : "O Mar ficou pronto");
    what.beside = next.keys;
    what.instance = next.instance;
    what.mix = mix;
    tells(what, mix ? audioFile(scope.outside(), "mar.wav") : std::filesystem::path());
    const bool goesOn = GENERATE(true, false);
    json status = turned(later);
    if (goesOn) status["worked"] = {later, live::nowMs()};
    writeHost(status);
    keepRecording(mar, "Baixo", begin);
    const live::View view = look();
    REQUIRE(view.songs.size() == 2);
    CHECK(view.find(mar.keys)->mixes.size() == (mix ? 1 : 0));
    CHECK(saidOf(view, mar).size() == 1);
    CHECK(saidOf(view, next).empty());
  }
  SECTION("another instance has nothing to do with it") {
    namesSong(mar, "Cinzas", "Falta o fim");
    json other = turned(live::nowMs());
    other["instance"] = "outra";
    other.erase("before");
    writeHost(other);
    CHECK(saidOf(look(), next).empty());
    CHECK(saidOf(look(), mar) == Strings{"Falta o fim"});
  }
}

TEST_CASE("the hosts of the agents become songs", "[live]") {
  const LiveScope scope;
  CHECK(look().songs.empty());
  const std::int64_t now = live::nowMs();

  json violins = hostStatus(1001, named("ni-samuel-violinos"), now - 60000);
  violins["ended"] = now - 59000;
  violins["log"]["running"] = {{{"command", "render"}, {"text", "recording"}, {"by", "composer"}, {"since", now - 60000}}};
  writeHost(violins);
  json cellos = runningHost(named("ni-samuel-cellos"), now);
  cellos["window"] = true;
  cellos["dir"] = "D:/Músicas/k";
  cellos["log"]["running"] = {{{"command", "render"}, {"text", "recording"}, {"by", "composer"}, {"since", now - 100}},
                              {{"command", "plugin.scan"}, {"text", "looking for plugins"}, {"by", "mixer"}, {"since", now - 200}, {"fraction", 0.5}}};
  cellos["export"] = {{"by", "composer"}, {"fraction", 0.25}, {"startBeat", 0}, {"endBeat", 32}, {"beat", 8}};
  writeHost(cellos);
  writeHost(hostStatus(1003, named("ni-campos-violas"), now - 1000));

  live::View view = look();
  REQUIRE(view.songs.size() == 2);
  const live::Song& samuel = view.songs[0];  // worked on last
  CHECK(samuel.title == "Samuel");
  CHECK(samuel.running());
  CHECK(samuel.lastWork == now);
  REQUIRE(samuel.hosts.size() == 2);
  CHECK(samuel.hosts[0].part == "Cellos");
  CHECK(samuel.hosts[0].running);
  CHECK(samuel.hosts[0].window);
  CHECK(samuel.hosts[0].directory == files::fromUtf8("D:/Músicas/k"));
  CHECK_FALSE(samuel.hosts[1].running);

  REQUIRE(samuel.doing.size() == 2);  // what the host that ended was doing is over
  CHECK(samuel.doing[0].what == "Cellos");
  CHECK(samuel.doing[0].recording);
  CHECK(samuel.doing[0].fraction == 0.25);
  CHECK(samuel.doing[0].endBeat == 32);
  CHECK(samuel.doing[0].beat == 8);
  CHECK(samuel.doing[0].pid == currentProcessId());
  CHECK_FALSE(samuel.doing[1].recording);
  CHECK(samuel.doing[1].fraction == 0.5);

  CHECK(view.songs[1].title == "Campos");
  CHECK_FALSE(view.songs[1].running());
  CHECK(view.find(named("ni-campos-trompas").keys) == &view.songs[1]);
  CHECK(view.find(named("faraoni").keys) == nullptr);
}

TEST_CASE("a recording can be heard while it is made", "[live]") {
  const LiveScope scope;
  const std::int64_t now = live::nowMs();
  json status = runningHost(named("ni-samuel-vnl"), now);
  status["about"] = "Violinos";
  status["media"] = "E:/Mídia/Samuel";
  status["log"]["running"] = {{{"command", "render"}, {"text", "recording"}, {"by", "composer"}, {"since", now - 100}}};
  status["export"] = {{"by", "composer"}, {"fraction", 0.25}, {"startBeat", 8}, {"endBeat", 32}, {"beat", 14}, {"what", "Violinos"}, {"mix", false},
                      {"alone", true},    {"sounding", {"Violinos"}}, {"startSec", 4.0},  {"seconds", 12.0}, {"copy", "1798-7-000001"}};
  writeHost(status);

  live::View view = look();
  REQUIRE(view.songs.size() == 1);
  CHECK(view.songs[0].hosts.at(0).media == files::fromUtf8("E:/Mídia/Samuel"));
  REQUIRE(view.songs[0].doing.size() == 1);
  const live::Doing doing = view.songs[0].doing[0];
  CHECK(doing.what == "Violinos");
  CHECK(doing.sounding == Strings{"Violinos"});
  CHECK_FALSE(doing.ofSong);
  CHECK(doing.take.id == "1798-7-000001");
  CHECK(doing.take.growing);
  CHECK(doing.take.alone);
  CHECK(doing.take.kind == live::Take::Kind::Recording);
  CHECK(doing.take.file == live::recordingsDirectory() / "1798-7-000001.part");
  CHECK(doing.take.startSec == 4.0);
  CHECK(doing.take.seconds == 12.0);
  // It is not one of those that there are.
  CHECK(view.songs[0].together().empty());

  // From somebody who means harm: never a file outside the folder.
  status["export"]["copy"] = "../../secret";
  writeHost(status);
  view = look();
  CHECK(view.songs.at(0).doing.at(0).take.file == live::recordingsDirectory() / "secret.part");

  // No window ran when it began, so there is no copy.
  status["export"].erase("copy");
  writeHost(status);
  view = look();
  CHECK(view.songs.at(0).doing.at(0).take.id.empty());
  CHECK(view.songs[0].doing[0].recording);

  // Between two recordings it is about its instrument all the same.
  status.erase("export");
  status["log"]["running"] = {{{"command", "plugin.scan"}, {"text", "looking for plugins"}, {"by", "composer"}, {"since", now}}};
  writeHost(status);
  view = look();
  CHECK(view.songs.at(0).doing.at(0).what == "Violinos");
}

TEST_CASE("a mix that is being made is of the song, not of each of its instruments", "[live]") {
  LiveScope scope;
  const std::int64_t now = live::nowMs();
  std::string text;  // of live.status
  const auto doing = [&](const std::string& instance, const json& exported) {
    json status = runningHost(named(instance), now);
    status["log"]["running"] = {{{"command", "render"}, {"text", "recording"}, {"by", "composer"}, {"since", now - 100}}};
    status["export"] = {{"by", "composer"}, {"fraction", 0.25}, {"startBeat", 0}, {"endBeat", 32}, {"beat", 8}, {"what", "Violas and Cellos"}, {"alone", false}, {"sounding", {"Violas", "Cellos"}}, {"copy", "1798-7-000001"}};
    status["export"].update(exported);
    writeHost(status);
    const live::View view = look();
    REQUIRE(view.songs.size() == 1);
    REQUIRE(view.songs[0].doing.size() == 1);
    CHECK(view.songs[0].doing[0].recording);
    CHECK(view.songs[0].doing[0].take.what == status["export"]["what"].get<std::string>());
    text = live::viewText(view);
    return view.songs[0].doing[0];
  };
  const live::Doing mix = doing("samuel-final", {{"mix", true}, {"ofSong", true}});
  CHECK(mix.ofSong);
  CHECK(mix.text == "mixing the song");
  CHECK(mix.what.empty());
  CHECK(text == "Samuel: mixing the song 25%\n");
  CHECK(mix.take.kind == live::Take::Kind::Mix);
  CHECK(doing("ni-samuel-cordas", {{"mix", false}, {"ofSong", true}}).ofSong);  // the host knows best
  CHECK_FALSE(doing("samuel-final", {{"mix", true}, {"ofSong", false}}).ofSong);
  CHECK(text == "Samuel: recording Violas and Cellos 25%\n");
  // A MaxDaw of before said no more than that it is a mix.
  CHECK(doing("samuel-final", {{"mix", true}}).ofSong);
  CHECK_FALSE(doing("samuel-final", {{"mix", false}}).ofSong);
  CHECK_FALSE(doing("ni-samuel-cordas", {{"mix", true}}).ofSong);
  scope.speak("pt");
  CHECK(doing("samuel-final", {{"mix", true}}).text == "mixando a música");
}

TEST_CASE("a song is found by the first of its names that there is", "[live]") {
  live::View view;
  view.songs.resize(2);
  view.songs[0].keys = {"project:d:/neblina", "song:neblina"};
  view.songs[1].keys = {"project:d:/mar", "instance:default@1-1"};
  // As the window had it when the sentence about Neblina still counted for Mar.
  CHECK(view.find({"project:d:/mar", "instance:default@1-1", "song:neblina"}) == &view.songs[1]);
  CHECK(view.find({"project:d:/cinzas", "song:neblina"}) == &view.songs[0]);
  CHECK(view.find({"song:mar"}) == nullptr);
}

TEST_CASE("a host that crashed does not go on recording for ever", "[live]") {
  const LiveScope scope;
  json status = runningHost(named("ni-samuel-violinos"));
  status["startedAt"] = processStartTime(currentProcessId()) + 1;  // its number is another program's now
  status["window"] = true;
  status["log"]["running"] = {{{"command", "render"}, {"text", "recording"}, {"by", "composer"}, {"since", live::nowMs()}}};
  status["export"] = {{"by", "composer"}, {"fraction", 0.5}};
  writeHost(status);
  live::View view = look();
  REQUIRE(view.songs.size() == 1);
  CHECK_FALSE(view.songs[0].running());
  CHECK(view.songs[0].doing.empty());
  CHECK_FALSE(view.songs[0].hosts[0].window);
  CHECK(live::viewText(view) == "Samuel: nothing is running\n");
}

TEST_CASE("names that turn out to be one song bring everything together", "[live]") {
  const LiveScope scope;
  const std::int64_t now = live::nowMs();
  const auto known = [](const Strings& keys, const std::string& title) {
    Identity who;
    who.keys = keys;
    who.title = title;
    return who;
  };
  const Identity unsaved = known({"instance:default@1-1"}, "Sem nome");
  const Identity saved = known({"project:d:/mar"}, "Mar");
  const Identity both = known({"project:d:/mar", "instance:default@1-1"}, "Mar");

  SECTION("hosts") {
    writeHost(withEvents(hostStatus(1001, unsaved, now - 3000), {event("edit", "um", now - 3000)}));
    writeHost(withEvents(hostStatus(1002, saved, now - 2000), {event("edit", "dois", now - 2000)}));
    keepRecording(unsaved, "Violas", now - 2500);
    CHECK(look().songs.size() == 2);
    writeHost(withEvents(hostStatus(1003, both, now - 1000), {event("edit", "três", now - 1000)}));
    const live::View view = look();
    REQUIRE(view.songs.size() == 1);
    CHECK(view.songs[0].title == "Mar");
    CHECK(view.songs[0].hosts.size() == 3);
    CHECK(textsOf(view.songs[0].feed) == Strings{"um", "dois", "três"});
    CHECK(view.songs[0].recordings.size() == 1);
  }
  SECTION("but not what the human said to both") {
    toAgents(unsaved, "um");
    toAgents(saved, "dois");
    toAgents(both, "três");
    live::View view = look();
    REQUIRE(view.songs.size() == 2);
    CHECK(textsOf(view.find(unsaved.keys)->feed) == Strings{"um", "três"});
    CHECK(textsOf(view.find(saved.keys)->messages) == Strings{"dois", "três"});
    // With a host that knows them as one everything is there once.
    writeHost(hostStatus(1001, both));
    view = look();
    REQUIRE(view.songs.size() == 1);
    CHECK(textsOf(view.songs[0].feed) == Strings{"um", "dois", "três"});
    CHECK(textsOf(view.songs[0].messages) == Strings{"um", "dois", "três"});
  }
  SECTION("what the agents said") {
    tells(said(saved, "Começando"));
    live::Said step = said(unsaved, "Gravando as cordas");
    step.step = 2;
    tells(step);
    handOver(both, "Violas", audioFile(scope.outside(), "v.wav"));
    const live::View view = look();
    REQUIRE(view.songs.size() == 1);
    CHECK(view.songs[0].saidText == "Gravando as cordas");  // the last that was said
    CHECK(view.songs[0].step == 2);
    CHECK(namesOf(view.songs[0].parts) == Strings{"Violas"});
  }
  SECTION("a step or what comes next, without a sentence, leaves the last one") {
    live::Said first = said(saved, "As cordas respiram com a voz");
    first.step = 2;
    first.next = "Os metais";
    tells(first);
    live::Said next = said(saved, "");
    next.next = "As madeiras";
    tells(next);
    live::View view = look();
    REQUIRE(view.songs.size() == 1);
    CHECK(view.songs[0].saidText == "As cordas respiram com a voz");
    CHECK(view.songs[0].saidNext == "As madeiras");
    CHECK(view.songs[0].step == 2);
    const std::int64_t at = view.songs[0].saidAt;
    live::Said step = said(saved, "");
    step.step = 3;
    tells(step);
    view = look();
    CHECK(view.songs[0].saidText == "As cordas respiram com a voz");
    CHECK(view.songs[0].saidAt == at);
    CHECK(view.songs[0].saidNext.empty());  // that is what it does now
    CHECK(view.songs[0].step == 3);
  }
}

TEST_CASE("the feed tells everything about a song in the order in which it happened", "[live]") {
  const LiveScope scope;
  const Identity song = named("ni-samuel-violinos");
  const std::int64_t start = live::nowMs() - 100000;
  json edit = event("edit", "Violinos: 48 notes in bars 1-8", start);
  edit["count"] = 3;
  edit["tracks"] = {"t1"};
  edit["clips"] = {"c2"};
  json comment = event("comment", "Comment: mais suave", start + 1500, "Felipe");
  comment["byKind"] = "human";
  json byHuman = event("edit", "Violinos muted", start + 1700, "Felipe");
  byHuman["byKind"] = "human";
  writeHost(withEvents(hostStatus(1001, song), {edit, event("project", "Saved Violinos", start + 2000)}));
  writeHost(withEvents(hostStatus(1002, named("ni-samuel-violas")), {event("edit", "Violas: 12 notes in bar 1", start + 1000), comment, byHuman}));
  toAgents(song, "Mais suave");  // the comment again, as a message
  live::answer("m1", "composer", "Certo");
  nextMoment();
  tells(said(song, "Agora as violas"));
  handOver(song, "Violas", audioFile(scope.outside(), "v.wav"));

  const live::View view = look();
  REQUIRE(view.songs.size() == 1);
  const auto& feed = view.songs[0].feed;
  REQUIRE(textsOf(feed) == Strings{"Violinos: 48 notes in bars 1-8", "Violas: 12 notes in bar 1", "Violinos muted", "Saved Violinos", "Mais suave",
                                   "Certo", "Agora as violas", "Violas: ready"});
  CHECK(feed[0].count == 3);
  CHECK(feed[0].pid == 1001);
  CHECK(feed[0].tracks == Strings{"t1"});
  CHECK(feed[0].clips == Strings{"c2"});
  CHECK_FALSE(feed[0].human);
  CHECK(feed[2].human);
  CHECK(feed[4].kind == "message");
  CHECK(feed[4].human);
  CHECK(feed[4].message == "m1");
  CHECK(feed[5].kind == "reply");
  CHECK(feed[5].message == "m1");
  CHECK_FALSE(feed[5].human);
  CHECK(feed[7].take == view.songs[0].parts.at(0).id);
}

TEST_CASE("a long day leaves the newest lines in the feed", "[live]") {
  const LiveScope scope;
  const std::int64_t start = live::nowMs() - 1000000;
  std::int64_t at = start;
  for (long long pid = 1001; pid <= 1007; ++pid) {
    std::vector<json> events;
    for (int i = 0; i < 80; ++i, at += 1000) events.push_back(event("edit", std::to_string((at - start) / 1000), at));
    writeHost(withEvents(hostStatus(pid, named("ni-samuel-violinos"), at), events));
  }
  const live::View view = look();
  REQUIRE(view.songs.size() == 1);
  CHECK(view.songs[0].hosts.size() == 7);
  REQUIRE(view.songs[0].feed.size() == 400);
  CHECK(view.songs[0].feed.front().text == "160");
  CHECK(view.songs[0].feed.back().text == "559");
}

TEST_CASE("listening plays the newest mix, else all parts, else the last recording", "[live]") {
  const LiveScope scope;
  const Identity song = named("ni-samuel-violinos");
  const auto own = audioFile(scope.outside(), "take.wav");
  const std::int64_t now = live::nowMs();
  const auto toListenTo = [] {
    const live::View view = look();
    REQUIRE(view.songs.size() == 1);
    return view.songs[0].toListenTo();
  };

  const std::string older = keepRecording(song, "Violinos", now - 9000);
  keepRecording(song, "Violas", now - 8000, {{"seconds", 45.5}, {"soundFrom", 1.5}, {"soundTo", 40}, {"peak", 0.5}});
  std::vector<Take> takes = toListenTo();
  REQUIRE(takes.size() == 1);
  CHECK(takes[0].what == "Violas");
  CHECK(takes[0].kind == Take::Kind::Recording);
  CHECK(takes[0].ours);
  CHECK_FALSE(takes[0].handed);
  CHECK(takes[0].seconds == 45.5);
  CHECK(takes[0].soundFrom == 1.5);
  CHECK(takes[0].soundTo == 40);
  CHECK(takes[0].peak == 0.5);
  CHECK(look().songs[0].findTake(older) != nullptr);
  CHECK(look().songs[0].findTake("none") == nullptr);

  handOver(song, "Violas", own);
  handOver(song, "Violoncelos", own);
  const live::Said again = handOver(song, "Violas", own);
  takes = toListenTo();
  CHECK(namesOf(takes) == Strings{"Violoncelos", "Violas"});  // each once, in its newest version
  CHECK(takes[1].id == again.id);
  CHECK(takes[1].handed);
  CHECK(takes[1].file == again.audio);

  handOver(song, "", own);
  const live::Said mix = handOver(song, "", own);
  takes = toListenTo();
  REQUIRE(takes.size() == 1);
  CHECK(takes[0].id == mix.id);
  CHECK(takes[0].kind == Take::Kind::Mix);

  // A recording of the whole song is a mix too, and this one is newer.
  const std::string whole = keepRecording(song, "Samuel", live::nowMs() + 1000, {{"mix", true}});
  CHECK(toListenTo().at(0).id == whole);

  // Without its audio there is nothing to play.
  std::filesystem::remove(live::recordingsDirectory() / (whole + ".wav"));
  CHECK(toListenTo().at(0).id == mix.id);
}

TEST_CASE("the newest recordings of all instruments together are the song as it is", "[live]") {
  const LiveScope scope;
  const Identity violins = named("ni-samuel-violinos");
  const Identity violas = named("ni-samuel-violas");
  const std::int64_t now = live::nowMs();
  const auto keep = [&](const Identity& who, const std::string& what, std::int64_t age, double from, double to, bool alone = true) {
    return keepRecording(who, what, now - age, {{"alone", alone}, {"startBeat", from}, {"endBeat", to}});
  };
  const auto together = [] {
    Strings ids;
    for (const Take& take : look().songs.at(0).together()) ids.push_back(take.id);
    std::sort(ids.begin(), ids.end());
    return ids;
  };
  keep(violins, "Violinos", 9000, 0, 128);
  const std::string whole = keep(violins, "Violinos", 8000, 0, 124);
  keep(violins, "Violinos", 7000, 32, 128);  // a passage
  keep(violins, "Violinos", 6000, 0, 40);    // its beginning only
  const std::string other = keep(violas, "Violas", 5000, 0, 96);
  keep(violas, "Trompas", 4000, 0, 16);                                       // a try of a sound
  keep(violas, "Violinos e Violas", 3000, 0, 128, /*alone=*/false);  // would be heard twice
  CHECK(together() == Strings{whole, other});
  std::vector<Take> takes = look().songs[0].toListenTo();
  CHECK(takes.size() == 2);
  CHECK(look().songs[0].changedAt() == now - 5000);

  SECTION("a part that is called otherwise than its track is not heard twice") {
    const auto file = audioFile(scope.outside(), "Take.wav");
    Identity host = named("ni-samuel-violoncelos");
    if (GENERATE(true, false)) host.part.clear();
    keepRecording(host, "Solo", now - 2000,
                  {{"alone", true}, {"startBeat", 0}, {"endBeat", 128}, {"part", host.part}, {"source", files::toUtf8(scope.outside() / "take.WAV")}});
    CHECK(together().size() == 3);
    // By the name of its host, or else by the file that it was made of.
    const live::Said part = handOver(host, "Violoncelos", host.part.empty() ? file : audioFile(scope.outside(), "mastered.wav"));
    Strings all = {whole, other, part.id};
    std::sort(all.begin(), all.end());
    CHECK(together() == all);
    return;
  }
  // What the agent hands over counts instead of what its host recorded.
  const live::Said handed = handOver(violas, "VIOLAS", audioFile(scope.outside(), "take.wav"));
  Strings expected = {whole, handed.id};
  std::sort(expected.begin(), expected.end());
  CHECK(together() == expected);
  handOver(violas, "", audioFile(scope.outside(), "take.wav"));
  CHECK(look().songs[0].toListenTo().size() == 1);  // the mix
  CHECK(together() == expected);                      // which can be older than they are
}

TEST_CASE("without a copy the agent's own file is played, while it is still that take", "[live]") {
  const LiveScope scope;
  const std::int64_t now = live::nowMs();
  const auto folder = scope.outside() / files::fromUtf8("gravações");
  const auto good = audioFile(folder, "violinos.wav");
  const auto rewritten = audioFile(folder, "k.wav");
  const Identity song = named("ni-samuel-violinos");
  writeHost(withEvents(hostStatus(1001, song), {recorded("Violinos: recorded 0:45", now - 90000, rewritten),
                                                recorded("Violinos: recorded 0:46", now - 40000, folder / "deleted.wav"),
                                                recorded("Violinos: recorded 0:47", now, good)}));
  live::View view = look();
  REQUIRE(view.songs.size() == 1);
  const live::Song& shown = view.songs[0];
  REQUIRE(shown.recordings.size() == 1);
  CHECK(shown.recordings[0].file == good);
  CHECK(shown.recordings[0].what == "Violinos");
  CHECK_FALSE(shown.recordings[0].ours);
  REQUIRE(shown.feed.size() == 3);
  CHECK(shown.feed[0].take.empty());
  CHECK(shown.feed[1].take.empty());
  CHECK(shown.feed[2].take == shown.recordings[0].id);

  // With a copy of ours it is not needed.
  const std::string copy = keepRecording(song, "Violinos", now + 20, {{"source", files::toUtf8(good)}});
  view = look();
  REQUIRE(view.songs[0].recordings.size() == 1);
  CHECK(view.songs[0].recordings[0].id == copy);
  CHECK(view.songs[0].feed[2].take == copy);
}

TEST_CASE("an export in which nothing sounds is told, and never played as the song", "[live]") {
  const LiveScope scope;
  const std::int64_t now = live::nowMs();
  json silent = recorded("Samuel: exported 0:45, but it is silent", now, audioFile(scope.outside(), "mix.wav"));
  silent["silent"] = true;
  silent["mix"] = true;
  json good = recorded("Cordas: recorded 0:45", now - 10, audioFile(scope.outside(), "cordas.wav"));
  good["what"] = "Violinos e violas";
  writeHost(withEvents(hostStatus(1001, named("ni-samuel")), {good, silent}));
  const live::View view = look();
  REQUIRE(view.songs.size() == 1);
  CHECK(view.songs[0].mixes.empty());
  CHECK(namesOf(view.songs[0].toListenTo()) == Strings{"Violinos e violas"});
  REQUIRE(view.songs[0].feed.size() == 2);
  CHECK(view.songs[0].feed[1].take.empty());
}

TEST_CASE("two instruments in one file of the agent's are not one part of the song", "[live]") {
  const LiveScope scope;
  const std::int64_t now = live::nowMs();
  json both = recorded("Cordas: recorded 0:45", now, audioFile(scope.outside(), "cordas.wav"));
  both["what"] = "Violinos and Violas";
  json old = recorded("Cordas: recorded 0:45", now, audioFile(scope.outside(), "antiga.wav"));  // of a host that does not say
  writeHost(withEvents(hostStatus(1001, named("ni-samuel-cordas")), {both, old}));
  const live::View view = look();
  REQUIRE(view.songs.at(0).recordings.size() == 2);
  for (const Take& take : view.songs[0].recordings) CHECK(take.alone == (take.what == "Cordas"));
}

TEST_CASE("a take that was written over at once is offered once, as the newest", "[live]") {
  const LiveScope scope;
  const std::int64_t now = live::nowMs();
  const auto file = audioFile(scope.outside(), "k.wav");
  writeHost(withEvents(hostStatus(1001, named("ni-samuel-violinos")),
                       {recorded("Violinos: recorded 0:05", now - 8000, file), recorded("Violinos: recorded 0:06", now, file)}));
  const live::View view = look();
  REQUIRE(view.songs.size() == 1);
  REQUIRE(view.songs[0].recordings.size() == 1);
  CHECK(view.songs[0].recordings[0].at == now);
}

TEST_CASE("a line of the feed plays the recording it tells of, with several hosts at work", "[live]") {
  const LiveScope scope;
  const std::int64_t now = live::nowMs();
  const Identity violins = named("ni-samuel-violinos");
  const Identity violas = named("ni-samuel-violas");
  const auto first = audioFile(scope.outside(), "violinos.wav");
  const auto second = audioFile(scope.outside(), "violas.wav");
  writeHost(withEvents(hostStatus(1001, violins), {recorded("Violinos: recorded 0:45", now - 1000, first)}));
  writeHost(withEvents(hostStatus(1002, violas), {recorded("Violas: recorded 0:45", now - 500, second)}));

  const auto check = [] {
    const live::View view = look();
    REQUIRE(view.songs.size() == 1);
    const live::Song& song = view.songs[0];
    REQUIRE(song.recordings.size() == 2);
    REQUIRE(textsOf(song.feed) == Strings{"Violinos: recorded 0:45", "Violas: recorded 0:45"});
    for (const live::FeedLine& line : song.feed) {
      CAPTURE(line.text);
      const Take* take = song.findTake(line.take);
      REQUIRE(take != nullptr);
      CHECK(line.text.rfind(take->what + ":", 0) == 0);
    }
  };
  SECTION("their own files") { check(); }
  SECTION("our copies") {
    keepRecording(violins, "Violinos", now - 990, {{"source", files::toUtf8(first)}});
    keepRecording(violas, "Violas", now - 490, {{"source", files::toUtf8(second)}});
    check();
  }
}

TEST_CASE("damaged and foreign files in the live folder never hide the good ones", "[live]") {
  const LiveScope scope;
  const Identity song = named("ni-samuel-violinos");
  writeHost(withEvents(hostStatus(1001, song), {event("edit", "boa", live::nowMs())}));
  keepRecording(song, "Violinos", live::nowMs());
  tells(said(song, "Olá"));

  for (const char* folder : {"hosts", "said", "recordings", "messages"}) {
    int number = 0;
    for (const char* content : {"", "{", "[]", "null", "{\"pid\": \"x\", \"keys\": 5, \"at\": [], \"audio\": {}}", "{\"pid\": 7, \"keys\": [1, 2]}", "\xff\xfe{}"})
      audioFile(scope.path() / folder, "x" + std::to_string(++number) + ".json", content);
    audioFile(scope.path() / folder, "leia-me.txt", "nada");
    files::createDirectories(scope.path() / folder / "folder.json");
  }
  // Right names with wrong things in them.
  json odd = hostStatus(1002, song);
  odd["log"] = {{"events", 5}, {"running", {{"a", "b"}}}, {"lastAgentWork", "now"}, {"revision", -1.5}};
  odd["export"] = "yes";
  writeHost(odd);
  odd = hostStatus(1003, song);
  odd["log"] = "none";
  writeHost(odd);
  odd = withEvents(hostStatus(1004, song), {json(nullptr), json(3), json{{"kind", 5}, {"text", {1}}, {"file", 9}}});
  writeHost(odd);

  live::View view;
  REQUIRE_NOTHROW(view = look());
  REQUIRE(view.songs.size() == 1);
  CHECK(view.songs[0].hosts.size() == 4);
  CHECK(view.songs[0].recordings.size() == 1);
  CHECK(view.songs[0].saidText == "Olá");
  const Strings texts = textsOf(view.songs[0].feed);
  CHECK(std::count(texts.begin(), texts.end(), "boa") == 1);
  CHECK_NOTHROW(live::viewJson(view).dump());
}

TEST_CASE("a file that is being replaced leaves what was there, one that is gone does not", "[live]") {
  const LiveScope scope;
  const Identity song = named("ni-samuel-violinos");
  writeHost(withEvents(hostStatus(1001, song), {event("edit", "boa", live::nowMs())}));
  const live::Said words = tells(said(song, "Olá"));
  live::LiveReader reader;
  CHECK(reader.read().songs.size() == 1);

  files::writeTextAtomic(live::directory() / "hosts" / "1001.json", "{\"pid\": 10");
  files::writeTextAtomic(live::directory() / "said" / (words.id + ".json"), "");
  const live::View view = reader.read();
  REQUIRE(view.songs.size() == 1);
  CHECK(view.songs[0].title == "Samuel");
  CHECK(textsOf(view.songs[0].feed).size() == 2);

  writeHost(withEvents(hostStatus(1001, song), {event("edit", "nova", live::nowMs())}));
  CHECK(reader.read().songs.at(0).feed.back().text == "nova");
  std::filesystem::remove(live::directory() / "hosts" / "1001.json");
  std::filesystem::remove(live::directory() / "said" / (words.id + ".json"));
  CHECK(reader.read().songs.empty());
}

TEST_CASE("the window reads again when something has changed, and only then", "[live]") {
  const LiveScope scope;
  const Identity song = named("ni-samuel-violinos");
  live::LiveReader reader;
  CHECK(reader.changed());  // it has not looked yet
  writeHost(hostStatus(1001, song));
  toAgents(song, "x");
  tells(said(song, "x"));
  keepRecording(song, "x", live::nowMs());

  const auto changedBy = [&](const std::function<void()>& change) {
    for (const char* folder : {"hosts", "said", "messages", "recordings"}) makeOlder(scope.path() / folder, 5s);
    reader.read();
    const bool quiet = !reader.changed();
    change();
    return quiet && reader.changed();
  };
  CHECK_FALSE(changedBy([] {}));
  CHECK(changedBy([&] { writeHost(hostStatus(1001, song)); }));
  CHECK(changedBy([&] { writeHost(hostStatus(1002, song)); }));
  CHECK(changedBy([&] { std::filesystem::remove(live::directory() / "hosts" / "1002.json"); }));
  CHECK(changedBy([&] { toAgents(song, "y"); }));
  CHECK(changedBy([&] { live::answer("m1", "composer", "z"); }));
  CHECK(changedBy([&] { tells(said(song, "y")); }));
  CHECK(changedBy([&] { keepRecording(song, "y", live::nowMs()); }));
}

TEST_CASE("a change in the same tick of the clock as the window's look is not missed", "[live]") {
  const LiveScope scope;
  const Identity song = named("ni-samuel-violinos");
  live::LiveReader reader;
  tells(said(song, "Gravando"));
  REQUIRE(reader.read().songs.size() == 1);
  const auto tick = std::filesystem::last_write_time(live::directory() / "said");
  tells(said(song, "Pronto"));
  std::filesystem::last_write_time(live::directory() / "said", tick);
  // At once or a moment later, but without waiting for the next change.
  const auto deadline = std::chrono::steady_clock::now() + 1s;
  bool noticed = reader.changed();
  while (!noticed && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::yield();
    noticed = reader.changed();
  }
  CHECK(noticed);
}

TEST_CASE("the project of a host is shown as it was last written", "[live]") {
  const LiveScope scope;
  Project project = smallProject("Refrão");
  addNotes(project, addTrack(project, "Violas"), 0, 32, 48);
  const auto file = live::directory() / "projects" / "1001.json";
  live::LiveReader reader;
  CHECK(reader.project(1001) == nullptr);

  live::writeObject(file, {{"revision", 1}, {"project", projectToJson(project)}});
  makeOlder(file, 10s);
  const auto first = reader.project(1001);
  REQUIRE(first != nullptr);
  CHECK(sameContent(*first, project));
  CHECK(reader.project(1001) == first);  // not read again
  CHECK(reader.project(1002) == nullptr);

  // Half a file, or one of a newer MaxDaw: the last one that could be read stays.
  files::writeTextAtomic(file, "{\"project\": {");
  CHECK(reader.project(1001) == first);
  live::writeObject(file, {{"project", {{"tracks", "none"}}}});
  CHECK(reader.project(1001) == first);

  project.name = "Outro";
  live::writeObject(file, {{"revision", 2}, {"project", projectToJson(project)}});
  REQUIRE(reader.project(1001) != nullptr);
  CHECK(reader.project(1001)->name == "Outro");
}

TEST_CASE("live.status says in a line what goes on in a song", "[live]") {
  const LiveScope scope;
  CHECK(live::viewText(look()) == "No agent has worked in the last days.\n");
  const Identity song = named("ni-samuel-violinos");
  json status = runningHost(song);
  writeHost(status);
  CHECK(live::viewText(look()) == "Samuel: the agent is thinking\n");

  status["log"]["running"] = {{{"command", "render"}, {"text", "recording"}, {"by", "composer"}, {"since", live::nowMs()}}};
  status["export"] = {{"by", "composer"}, {"fraction", 0.25}};
  writeHost(status);
  live::Said step = said(song, "Gravando as cordas");
  step.step = 3;
  step.of = 8;
  tells(step);
  const auto own = audioFile(scope.outside(), "a.wav");
  handOver(song, "Violas", own);
  CHECK(live::viewText(look()) == "Samuel: recording Violinos 25%; step 3/8; \"Gravando as cordas\"; 1 part\n");
  live::Said then = step;
  then.next = "os metais";
  tells(then);
  CHECK(live::viewText(look()) == "Samuel: recording Violinos 25%; step 3/8; \"Gravando as cordas\"; then \"os metais\"; 1 part\n");
  CHECK(live::viewJson(look()).at("songs").at(0).at("said").at("next") == "os metais");
  tells(step);  // what came next is over when the next sentence does not say it again
  handOver(song, "Trompas", own);
  toAgents(song, "Mais suave");
  toAgents(song, "Mais lento");
  live::markRead({"m1"}, "composer");

  const live::View view = look();
  CHECK(live::viewText(view) == "Samuel: recording Violinos 25%; step 3/8; \"Gravando as cordas\"; 2 parts\n");
  const json row = live::viewJson(view).at("songs").at(0);
  CHECK(row.at("song") == "Samuel");
  CHECK(row.at("running") == true);
  CHECK(row.at("doing") == json::array({{{"text", "recording Violinos"}, {"by", "composer"}, {"fraction", 0.25}}}));
  CHECK(row.at("said").at("step") == 3);
  CHECK(row.at("said").at("of") == 8);
  CHECK(row.at("parts") == json::array({"Violas", "Trompas"}));
  CHECK(row.at("unreadMessages") == 1);
  CHECK_FALSE(row.contains("mixAt"));
  CHECK(live::viewJson(view).at("window") == false);
}

TEST_CASE("live.status speaks Portuguese to who does", "[live]") {
  LiveScope scope;
  scope.speak("pt");
  CHECK(live::viewText(look()) == "Nenhum agente trabalhou nos últimos dias.\n");
  const Identity song = named("ni-samuel-violinos");
  writeHost(runningHost(song));
  live::Said step = said(song);
  step.step = 2;
  tells(step);
  const auto own = audioFile(scope.outside(), "a.wav");
  handOver(song, "Violas", own);
  handOver(song, "", own);
  const live::View view = look();
  REQUIRE(view.songs.size() == 1);
  CHECK(live::viewText(view).rfind("Samuel: o agente está pensando; etapa 2; 1 parte", 0) == 0);
  CHECK(textsOf(view.songs[0].feed) == Strings{"Violas: parte pronta", "Mixagem pronta"});
  CHECK(live::viewJson(view).at("songs").at(0).at("mixAt") == view.songs[0].mixes.at(0).at);
}
