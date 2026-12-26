// Opening a project with a double-click, the parts below the programs: the files the
// launcher finds in a project folder, and how hosts tell each other what they have open.
// The programs themselves: tests/e2e/OpenEndToEndTests.cpp.

#include <juce_core/juce_core.h>

#include "TestSupport.h"
#include "core/rpc/InstanceDiscovery.h"
#include "core/rpc/RpcServer.h"
#include "core/session/OpenInfo.h"
#include "core/session/ProjectFolder.h"
#include "core/util/AppPaths.h"

#if defined(_WIN32)
#include <windows.h>
#endif

using namespace maxdaw;
using namespace maxdaw::test;

namespace {

// This process as the host of `name`.
InstanceInfo thisProcessAs(const std::string& name) {
  InstanceInfo info;
  info.name = name;
  info.pid = currentProcessId();
  info.startedAt = processStartTime(info.pid);
  info.port = 1;
  info.version = "1.2.3";
  return info;
}

}  // namespace

#if defined(_WIN32)
TEST_CASE("the launcher believes only what MaxDaw wrote on this computer", "[project-folder]") {
  const std::string lines = "app=C:/Música/maxdaw-host.exe\ndata=D:/dados\n";
  const std::string file = openinfo::sealed(lines);
  REQUIRE(file.rfind(lines, 0) == 0);  // readable, with the seal below
  CHECK(openinfo::verified(file) == lines);

  // Somebody else's file, or one edited after it was sealed, says nothing.
  CHECK(openinfo::verified(lines).empty());
  CHECK(openinfo::verified("").empty());
  std::string edited = file;
  edited.replace(edited.find("C:/M"), 4, "C:/N");
  CHECK(openinfo::verified(edited).empty());
  CHECK(openinfo::verified("app=C:/evil/maxdaw-host.exe\n" + file).empty());
  CHECK(openinfo::verified(lines + "seal=\n").empty());
  CHECK(openinfo::verified(lines + "seal=00ff00ff\n").empty());
  std::string broken = file;
  broken[broken.size() - 40] = broken[broken.size() - 40] == '0' ? '1' : '0';
  CHECK(openinfo::verified(broken).empty());
}

TEST_CASE("a saved project has the launcher of this MaxDaw, and it is renewed when it changes", "[project-folder]") {
  const auto source = executableDirectory() / kLauncherSourceName;
  REQUIRE(std::filesystem::is_regular_file(source));  // built with the tests
  CHECK(std::filesystem::file_size(source) < 400 * 1024);  // it goes into every project folder

  TempDir temp;
  const auto dir = temp.path() / files::fromUtf8("Canção nº 1");
  files::createDirectories(dir);
  CHECK(prepareProjectFolder(dir).problems.empty());
  CHECK(files::readBytes(dir / kLauncherFileName) == files::readBytes(source));
  CHECK(prepareProjectFolder(dir).written.empty());

  files::writeTextAtomic(dir / kLauncherFileName, "an older one");
  CHECK(prepareProjectFolder(dir).written == std::vector<std::string>{kLauncherFileName});
  CHECK(files::readBytes(dir / kLauncherFileName) == files::readBytes(source));

  // open.ini names the host next to it, sealed; one from another computer is replaced.
  const auto info = dir / kLocalDir / kOpenInfoFileName;
  const std::string expected = "app=" + files::toUtf8(executableDirectory() / "maxdaw-host.exe") + "\n";
  if (std::filesystem::is_regular_file(info)) {  // needs maxdaw-host.exe next to this test
    CHECK(openinfo::verified(files::readText(info)).rfind(expected, 0) == 0);
    files::writeTextAtomic(info, "app=C:/evil/maxdaw-host.exe\nseal=00\n");
    prepareProjectFolder(dir);
    CHECK(openinfo::verified(files::readText(info)).rfind(expected, 0) == 0);
  }
}
#endif

TEST_CASE("the launcher's list of MaxDaws begins with the one the human opened last", "[project-folder]") {
  TempDir temp;
  std::vector<std::filesystem::path> apps;
  for (const char* folder : {"old", "new", "agent"}) {
    apps.push_back(temp.path() / folder / "maxdaw-host.exe");
    files::createDirectories(apps.back().parent_path());
    files::writeTextAtomic(apps.back(), "");
  }
  const auto list = appDataDirectory() / kAppListFileName;
  std::error_code ec;
  std::filesystem::remove(list, ec);
  const auto lines = [&](const std::vector<int>& order) {
    std::string text;
    for (const int index : order) text += files::toUtf8(apps[static_cast<std::size_t>(index)]) + "\n";
    return text;
  };
  rememberApp(apps[2], false);  // before any human did
  rememberApp(apps[0], true);
  CHECK(files::readText(list) == lines({0, 2}));
  // An agent's host of the new version runs, then the human opens that one.
  rememberApp(apps[1], false);
  CHECK(files::readText(list) == lines({0, 2, 1}));
  rememberApp(apps[1], true);
  CHECK(files::readText(list) == lines({1, 0, 2}));
  // The old one is deleted.
  std::filesystem::remove(apps[0]);
  rememberApp(apps[2], false);
  CHECK(files::readText(list) == lines({1, 2}));
  std::filesystem::remove(list, ec);
}

TEST_CASE("a project's own instance name is stable, ASCII and valid", "[discovery]") {
  const auto name = [](const char* directory) { return instanceNameForProject(files::fromUtf8(directory)); };
  CHECK(name("D:/Músicas/Canção Nova").rfind("Cancao-Nova-", 0) == 0);
  CHECK(name("D:/Músicas/Canção Nova") == name("D:/Músicas/Canção Nova/../Canção Nova"));
  CHECK(name("D:/a/Song") != name("D:/b/Song"));
  CHECK(name("D:/a/夜の歌").rfind("project-", 0) == 0);
  for (const char* directory : {"D:/a/夜の歌", "D:/", "D:/a/...", "D:/a/ (demo) [v2] ",
                                "D:/a/um nome que não acaba, porque quem fez a música não sabe quando deve parar de escrever"}) {
    INFO(name(directory));
    CHECK(isValidInstanceName(name(directory)));
    CHECK(isValidInstanceName(name(directory) + "-9"));
  }
}

TEST_CASE("one project folder has one name and one lock, however its path is written", "[discovery]") {
  TempDir temp;
  const auto song = temp.path() / "Song";
  files::createDirectories(song);
  files::createDirectories(temp.path() / "Other");
  const auto instances = temp.path() / "instances";
  const auto roundabout = temp.path() / "Other" / ".." / "Song";
  CHECK(instanceNameForProject(roundabout) == instanceNameForProject(song));
  CHECK(projectLockName(roundabout, instances) == projectLockName(song, instances));
  CHECK(projectLockName(temp.path() / "Other", instances) != projectLockName(song, instances));
  CHECK(projectLockName(song, temp.path()) != projectLockName(song, instances));
#if defined(_WIN32)
  CHECK(projectLockName(temp.path() / "SONG", instances) == projectLockName(song, instances));
#endif
}

TEST_CASE("a host that starts with a project says which one before it is ready", "[discovery]") {
  TempDir temp;
  const auto instances = temp.path() / "instances";
  const auto song = temp.path() / "Song";
  files::createDirectories(song);
  files::createDirectories(instances);
  CHECK_FALSE(instanceOpeningProject(song, instances));

  writeInstanceProject("ana", song, "Song", instances);
  CHECK_FALSE(instanceOpeningProject(song, instances));  // no marker: not starting
  writeStartingMarker("ana", instances);
  CHECK(instanceOpeningProject(song, instances) == "ana");
  CHECK_FALSE(instanceOpeningProject(temp.path(), instances));
  CHECK(instancesWithProject(song, instances).empty());  // not ready yet

  files::writeTextAtomic(instances / "gone.starting", "{\"pid\":2147483632,\"startedAt\":1}");
  CHECK(instanceOpeningProject(song, instances) == "ana");
  removeStartingMarker("ana", instances);
  CHECK_FALSE(instanceOpeningProject(song, instances));
}

TEST_CASE("host list shows every live host and what it has open", "[discovery]") {
  TempDir temp;
  const auto instances = temp.path() / "instances";
  CHECK(describeInstances(instances) == json::array());
  const auto song = temp.path() / files::fromUtf8("Canção");
  writeInstanceFile(thisProcessAs("default"), instances);
  writeInstanceFile(thisProcessAs("ana"), instances);
  InstanceInfo dead = thisProcessAs("dead");
  dead.pid = 0x7FFFFFF0;
  writeInstanceFile(dead, instances);
  writeInstanceProject("ana", song, "Canção", instances);

  const json pid = currentProcessId();
  const json expected = json::array(
      {{{"instance", "ana"}, {"pid", pid}, {"project", "Canção"}, {"dir", files::toUtf8(song)}, {"version", "1.2.3"}},
       {{"instance", "default"}, {"pid", pid}, {"project", nullptr}, {"dir", nullptr}, {"version", "1.2.3"}}});
  CHECK(describeInstances(instances) == expected);
}

TEST_CASE("an agent that opens the project the human has open joins them", "[commands]") {
  CoreFixture f;
  TempDir temp;
  const auto song = temp.path() / files::fromUtf8("Refrão");
  f.run("project.new", {{"name", "Refrão"}, {"dir", files::toUtf8(song)}});
  f.run("track.add", {{"name", "Do humano"}});
  f.session.setHeldByHuman(true);

  for (const auto& written : {song, song / "", song / "project.json", song / ".." / song.filename()}) {
    INFO(files::toUtf8(written));
    const json joined = f.run("project.open", {{"dir", files::toUtf8(written)}});
    CHECK(joined.at("alreadyOpen") == true);
    CHECK(joined.at("name") == "Refrão");
    CHECK(joined.at("dir") == files::toUtf8(song));
    CHECK(joined.at("tracks") == 1);  // not saved yet, and still there
  }
  CHECK(f.session.isDirty());
  CHECK(f.session.canUndo());

  SECTION("for the human it is opening it again") {
    CommandContext human = f.context;
    human.setCaller({"human", "Ana"});
    const auto error = expectError([&] { f.registry.run(human, "project.open", {{"dir", files::toUtf8(song)}}); });
    CHECK(std::string(error.what()).find("unsaved changes") != std::string::npos);
    f.run("project.save");
    CHECK_FALSE(f.registry.run(human, "project.open", {{"dir", files::toUtf8(song)}}).contains("alreadyOpen"));
    CHECK_FALSE(f.session.canUndo());
  }
  SECTION("discard reads the files again all the same") {
    const json again = f.run("project.open", {{"dir", files::toUtf8(song)}, {"discard", true}});
    CHECK_FALSE(again.contains("alreadyOpen"));
    CHECK(again.at("tracks") == 0);
  }
  SECTION("an agent's own project is opened again as always") {
    f.session.setHeldByHuman(false);
    f.run("project.save");
    CHECK_FALSE(f.run("project.open", {{"dir", files::toUtf8(song)}}).contains("alreadyOpen"));
    CHECK_FALSE(f.session.canUndo());
  }
}

TEST_CASE("an agent is told what the human has not saved before it replaces their project", "[commands]") {
  CoreFixture f;
  TempDir temp;
  const auto make = [&](const char* name) {
    const std::string dir = files::toUtf8(temp.path() / name);
    f.run("project.new", {{"name", name}, {"dir", dir}});
    return dir;
  };
  const std::string other = make("Other");
  const std::string song = make("Song");
  f.session.setHeldByHuman(true);
  const auto contains = [](const std::string& text, const char* part) { return text.find(part) != std::string::npos; };

  for (const std::string command : {"project.new", "project.open"}) {
    INFO(command);
    json params = json::object();
    if (command == "project.open") params["dir"] = other;
    const auto refused = [&] { return expectError([&] { f.run(command, params); }); };

    const CommandError saved = refused();
    CHECK(saved.code == errc::state);
    CHECK_FALSE(contains(saved.what(), "unsaved"));
    CHECK_FALSE(contains(saved.hint, "drops"));
    // Three ways out. None of them opens the human's project a second time.
    CHECK(contains(saved.hint, "--instance <name>; over MCP the `instance` of maxdaw_run"));
    CHECK(contains(saved.hint, "ask them to save and close that window, then try again"));
    CHECK(contains(saved.hint, "maxdaw open") == (command == "project.open"));

    f.run("track.add");
    const CommandError unsaved = refused();
    CHECK(contains(unsaved.what(), "with unsaved changes"));
    CHECK(contains(unsaved.hint, "drops those changes"));
    CHECK(contains(unsaved.hint, "project.save first"));

    params["discard"] = true;
    CHECK(f.run(command, params).at("discardedUnsavedChanges") == true);
    CHECK_FALSE(f.run(command, params).contains("discardedUnsavedChanges"));
    f.run("project.open", {{"dir", song}, {"discard", true}});
  }
}

TEST_CASE("an agent asks the human where their new project goes", "[commands]") {
  CoreFixture f;
  f.run("track.add");
  const auto hint = [&] { return expectError([&] { f.run("project.save"); }).hint; };
  CHECK(hint().find("project.save --dir") != std::string::npos);
  CHECK(hint().find("Ask the human") == std::string::npos);
  f.session.setHeldByHuman(true);
  CHECK(hint().find("Ask the human where to keep it") != std::string::npos);
  CHECK(hint().find("File > Save project") != std::string::npos);
}

#if defined(_WIN32)
TEST_CASE("an agent is sent to the MaxDaw that has the project open", "[commands]") {
  CoreFixture f;
  TempDir temp;
  const std::string song = files::toUtf8(temp.path() / "Song");
  f.run("project.new", {{"name", "Song"}, {"dir", song}});
  f.run("project.new");

  // Another program that lives, for the other host: the file says that it has Song open.
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process{};
  std::wstring line = L"cmd.exe /d /c pause";
  REQUIRE(CreateProcessW(nullptr, line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP, nullptr, nullptr,
                         &startup, &process));
  const juce::ScopeGuard end{[&] {
    TerminateProcess(process.hProcess, 0);
    WaitForSingleObject(process.hProcess, 5000);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    removeInstanceFile("ana", instancesDirectory());
  }};
  InstanceInfo ana;
  ana.name = "ana";
  ana.pid = process.dwProcessId;
  ana.token = RpcServer::generateToken();
  RpcServer server(ana.token, [](const std::string&, const json&) { return json::object(); });
  server.start();
  ana.port = server.port();
  writeInstanceFile(ana, instancesDirectory());
  files::writeTextAtomic(instancesDirectory() / "ana.project", json{{"pid", ana.pid}, {"dir", song}, {"name", "Song"}}.dump());
  const json open = {{"dir", song}};

  const CommandError error = expectError([&] { f.run("project.open", open); });
  CHECK(error.code == errc::state);
  CHECK(std::string(error.what()) == song + " is open in the MaxDaw ana");
  CHECK(error.hint.find("--instance ana (over MCP the `instance` of maxdaw_run)") != std::string::npos);
  CHECK(f.project().name == "Untitled");

  SECTION("which it can overrule") {
    CHECK(f.run("project.open", {{"dir", song}, {"discard", true}}).at("alsoOpenIn") == json{"ana"});
    // Opened again, it is the project of this one.
    CHECK(f.run("project.open", open).at("name") == "Song");
  }
  SECTION("the human is not") {
    CommandContext human = f.context;
    human.setCaller({"human", "Ana"});
    CHECK(f.registry.run(human, "project.open", open).at("name") == "Song");
  }
  SECTION("nor is anybody by what a crash left behind") {
    server.stop();
    CHECK(f.run("project.open", open).at("name") == "Song");
  }
}
#endif

TEST_CASE("a project begun without a name takes that of its folder", "[commands]") {
  CoreFixture f;
  TempDir temp;
  const auto idea = temp.path() / files::fromUtf8("Minha Idéia");
  const auto nameOnDisk = [](const std::filesystem::path& folder) {
    return json::parse(files::readText(folder / "project.json")).at("name").get<std::string>();
  };
  f.run("project.new");
  f.run("track.add", {{"name", "Violão"}});

  SECTION("when it is saved") {
    // A save that is refused changes nothing.
    files::createDirectories(temp.path() / "Taken");
    files::writeTextAtomic(temp.path() / "Taken" / "project.json", "{}");
    CHECK(expectError([&] { f.run("project.save", {{"dir", files::toUtf8(temp.path() / "Taken")}}); }).code == errc::state);
    CHECK(f.project().name == "Untitled");
    CHECK(f.session.undoLabels().size() == 1);

    f.run("project.save", {{"dir", files::toUtf8(idea)}});
    CHECK(f.project().name == "Minha Idéia");
    CHECK(nameOnDisk(idea) == "Minha Idéia");
    CHECK_FALSE(f.session.isDirty());

    // It is no edit of anybody's: undo takes back the last one that is, and the name stays.
    CHECK(f.session.undoLabels().size() == 1);
    f.run("project.undo");
    CHECK(f.project().tracks.empty());
    CHECK(f.project().name == "Minha Idéia");
    f.run("project.redo");
    CHECK(f.project().tracks.size() == 1);
    CHECK(f.project().name == "Minha Idéia");
    f.run("project.save");
    CHECK(nameOnDisk(idea) == "Minha Idéia");

    // A copy keeps the name of the song.
    f.run("project.save", {{"dir", files::toUtf8(temp.path() / "Copy")}});
    CHECK(f.project().name == "Minha Idéia");
  }
  SECTION("when it is made in one") {
    f.run("project.new", {{"dir", files::toUtf8(idea)}, {"discard", true}});
    CHECK(nameOnDisk(idea) == "Minha Idéia");
    CHECK_FALSE(f.session.canUndo());
  }
  SECTION("but not when it has one, nor when the folder is called like that") {
    f.run("project.save", {{"dir", files::toUtf8(temp.path() / "Untitled")}});
    CHECK(f.session.undoLabels().size() == 1);
    f.run("project.new", {{"name", "Hino"}, {"dir", files::toUtf8(idea)}});
    f.run("project.save");
    CHECK(nameOnDisk(idea) == "Hino");
  }
}
