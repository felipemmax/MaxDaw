#include <map>
#include <set>

#if defined(_WIN32)
// clang-format off: this order
#include <windows.h>
#include <tlhelp32.h>
// clang-format on
#endif

#include "TestSupport.h"
#include "core/commands/Services.h"
#include "core/model/ProjectJson.h"
#include "core/rpc/InstanceDiscovery.h"
#include "core/session/MediaFolder.h"
#include "core/util/AppPaths.h"
#include "core/util/AppSettings.h"

using namespace maxdaw;
using namespace maxdaw::test;

namespace fs = std::filesystem;

namespace {

// A session that takes its media root from the settings, as the host's does.
struct MediaFixture : CoreFixture {
  TempDir temp;
  fs::path song = temp.path() / files::fromUtf8("Canção");

  MediaFixture() {
    std::error_code ec;
    fs::remove(appDataDirectory() / "settings.json", ec);
    media::configureRoot({});  // forgets the roots of the test before
    session.setMediaRootSource([] { return media::configuredRoot().path; });
  }

  // A saved project whose tracks play these files.
  void open(const std::vector<std::string>& clips) {
    Project project;
    project.name = "Canção";
    for (const auto& file : clips) {
      Track track;
      track.id = project.allocId(idPrefix::track);
      Clip clip;
      clip.id = project.allocId(idPrefix::clip);
      clip.type = ClipType::Audio;
      clip.length = 4;
      clip.file = file;
      track.clips.push_back(clip);
      project.tracks.push_back(track);
    }
    session.newProject(project, song);
  }
  std::string text(const fs::path& file) const { return files::readText(file); }
  json set(const fs::path& root) { return run("media.set", {{"root", files::toUtf8(root)}}); }
};

void write(const fs::path& file, const std::string& content) {
  files::createDirectories(file.parent_path());
  files::writeTextAtomic(file, content);
}

}  // namespace

TEST_CASE("media.set chooses the folder for this computer and proves it can be written", "[media][commands]") {
  MediaFixture f;
  f.open({"audio/vox.wav"});
  write(f.song / "audio" / "vox.wav", std::string(3 << 20, 'v'));

  const auto root = f.temp.path() / files::fromUtf8("Mídia");
  const json result = f.set(root);
  CHECK(result["root"] == files::toUtf8(root));
  CHECK(result["dir"] == files::toUtf8(f.session.mediaDirectory()));
  CHECK(f.session.mediaDirectory().parent_path() == root);
  CHECK(result["toMoveMb"] == 3.0);
  CHECK(result["freeGb"].is_number());
  CHECK(result["warnings"].is_array());
  CHECK(fs::is_directory(root));
  // The probe is gone; there is only the project's folder, marked as its own.
  CHECK(std::distance(fs::directory_iterator(root), fs::directory_iterator()) == 1);
  CHECK(fs::exists(f.session.mediaDirectory() / media::kMarkerFileName));
  CHECK(media::configuredRoot().path == root);
  CHECK(media::configuredRoot().source == "settings");
  // Nothing moved; the clip still finds its file.
  CHECK(f.session.resolvePath("audio/vox.wav") == f.session.directory() / "audio" / "vox.wav");
  CHECK(f.run("project.save")["media"] == files::toUtf8(f.session.mediaDirectory()));

  const json info = f.run("media.info");
  CHECK(info["root"] == files::toUtf8(root));
  CHECK(info["source"] == "settings");
  CHECK(info["available"] == true);
  CHECK(info["audioMb"] == 0.0);
  CHECK(info["inProjectMb"] == 3.0);
  CHECK(info["toMoveMb"] == 3.0);
  CHECK(info["drive"]["totalGb"].get<double>() > 0);
  CHECK_FALSE(info["drives"].empty());
  CHECK(info["recommended"].is_string());
  CHECK(info["text"].get<std::string>().find("media.move") != std::string::npos);

  SECTION("needs exactly one of root and inProject") {
    CHECK(expectError([&] { f.run("media.set"); }).code == errc::invalid);
    CHECK(expectError([&] { f.run("media.set", {{"root", files::toUtf8(root)}, {"inProject", true}}); }).code == errc::invalid);
  }
  SECTION("half a path is refused") {
    CHECK(expectError([&] { f.run("media.set", {{"root", "media"}}); }).code == errc::invalid);
    CHECK(expectError([&] { f.run("media.set", {{"root", "E:media"}}); }).code == errc::invalid);
    CHECK_FALSE(fs::exists("media"));
  }
  SECTION("a file, or a folder that would be moved into itself, is refused and nothing changes") {
    write(f.temp.path() / "file.txt", "x");
    CHECK(expectError([&] { f.set(f.temp.path() / "file.txt"); }).code == errc::invalid);
    CHECK(expectError([&] { f.set(f.song / "audio" / "media"); }).code == errc::invalid);
    CHECK(media::configuredRoot().path == root);
  }
  SECTION("inside the project folder, or a Git repository, is only a warning") {
    CHECK(f.set(f.song / "media")["warnings"].dump().find("inside this project") != std::string::npos);
    files::createDirectories(f.temp.path() / "repo" / ".git");
    CHECK(f.set(f.temp.path() / "repo" / "media")["warnings"].dump().find("Git repository") != std::string::npos);
  }
  SECTION("other settings survive, also in a file with a typo") {
    writeAppSetting("other", 7);
    f.set(f.temp.path() / "second");
    CHECK(readAppSettings()["other"] == 7);
    files::writeTextAtomic(appDataDirectory() / "settings.json", "{ oops");
    f.set(f.temp.path() / "third");
    CHECK(files::readText(appDataDirectory() / "settings.json.broken") == "{ oops");
    CHECK(media::configuredRoot().path == f.temp.path() / "third");
  }
  SECTION("a drive that is away is said, not hidden") {
    fs::remove_all(root);
    f.session.mediaMoved();
    const json away = f.run("media.info");
    CHECK(away["available"] == false);
    CHECK(away["warnings"].dump().find("not there") != std::string::npos);
    CHECK(expectError([&] { f.run("media.move"); }).code == errc::io);
    CHECK(fs::exists(f.song / "audio" / "vox.wav"));
    CHECK_FALSE(fs::exists(root));
  }
}

TEST_CASE("the environment variable wins over media.set", "[media][commands]") {
  MediaFixture f;
#if defined(_WIN32)
  _wputenv_s(L"MAXDAW_MEDIA_DIR", (f.temp.path() / "env").c_str());
  const auto error = expectError([&] { f.set(f.temp.path() / "other"); });
  const auto root = media::configuredRoot();
  _wputenv_s(L"MAXDAW_MEDIA_DIR", L"");
  CHECK(error.code == errc::state);
  CHECK(root.source == "env");
  CHECK(root.path == f.temp.path() / "env");
#endif
  CHECK_FALSE(fs::exists(f.temp.path() / "other"));
}

TEST_CASE("media.info without a project or a media folder still helps to choose", "[media][commands]") {
  MediaFixture f;
  const json info = f.run("media.info");
  CHECK(info["root"].is_null());
  CHECK(info["dir"].is_null());
  CHECK(info["available"] == true);
  CHECK_FALSE(info["drives"].empty());
  CHECK(info["warnings"].dump().find("No media folder is set") != std::string::npos);
  CHECK(expectError([&] { f.run("media.move"); }).code == errc::state);

  f.open({});
  const json open = f.run("media.info");
  CHECK(open["dir"] == files::toUtf8(f.session.directory()));
  CHECK(open["toMoveMb"] == 0.0);
  const auto error = expectError([&] { f.run("media.move"); });
  CHECK(error.code == errc::state);
  CHECK(error.hint.find("media.set") != std::string::npos);
}

TEST_CASE("media.move takes the audio out of the project folder, without losing a file", "[media][commands]") {
  MediaFixture f;
  f.open({"audio/Refrão.wav", "audio/takes/2.wav"});
  write(f.song / "audio" / files::fromUtf8("Refrão.wav"), "refrao");
  write(f.song / "audio" / "takes" / "2.wav", "take 2");
  write(f.song / "renders" / files::fromUtf8("Canção.wav"), "export");
  write(f.song / "history" / files::fromUtf8("Canção 2026-01-01 10-00-00.wav"), "older");
  write(f.song / "notes.txt", "mine");
  f.session.transact("rename", [](Project& p) { p.name = "Not saved"; });
  f.set(f.temp.path() / "media");

  const json dry = f.run("media.move", {{"dryRun", true}});
  CHECK(dry["movedFiles"] == 4);
  CHECK(dry["dryRun"] == true);
  CHECK(fs::exists(f.song / "audio" / files::fromUtf8("Refrão.wav")));
  CHECK_FALSE(fs::exists(f.session.mediaDirectory() / "audio"));

  struct Listener : Session::Listener {
    int calls = 0;
    void projectChanged(const ChangeSet& changes, const Project&) override {
      ++calls;
      CHECK(changes.clips.size() == 2);
    }
  } listener;
  f.session.addListener(&listener);
  const json moved = f.run("media.move");
  f.session.removeListener(&listener);
  CHECK(moved["movedFiles"] == 4);
  CHECK(moved["kept"].empty());
  CHECK(listener.calls == 1);  // the engine looks its files up again

  const fs::path media = f.session.mediaDirectory();
  CHECK(f.text(media / "audio" / files::fromUtf8("Refrão.wav")) == "refrao");
  CHECK(f.text(media / "audio" / "takes" / "2.wav") == "take 2");
  CHECK(f.text(media / "renders" / files::fromUtf8("Canção.wav")) == "export");
  CHECK(f.text(media / "history" / files::fromUtf8("Canção 2026-01-01 10-00-00.wav")) == "older");
  CHECK_FALSE(fs::exists(f.song / "audio"));
  CHECK_FALSE(fs::exists(f.song / "renders"));
  CHECK(f.text(f.song / "notes.txt") == "mine");
  CHECK(f.session.resolvePath("audio/Refrão.wav") == media / "audio" / files::fromUtf8("Refrão.wav"));

  // Edits not saved stay so, but the file knows its media folder: the project folder can
  // be renamed and still finds the only copies.
  const Project onDisk = parseProject(f.text(f.song / "project.json"));
  CHECK(onDisk.name == "Canção");
  CHECK(onDisk.media == files::toUtf8(media.filename()));
  CHECK(f.session.isDirty());
  f.session.newProject();
  fs::rename(f.song, f.temp.path() / "Renamed");
  f.session.load(f.temp.path() / "Renamed");
  CHECK(f.text(f.session.resolvePath("audio/Refrão.wav")) == "refrao");

  CHECK(f.run("media.move") == json{{"movedFiles", 0}, {"movedMb", 0.0}, {"kept", json::array()}});
}

TEST_CASE("media.move leaves both files when the media folder has another take of that name", "[media][commands]") {
  MediaFixture f;
  f.open({"audio/vox.wav"});
  f.set(f.temp.path() / "media");
  write(f.song / "audio" / "vox.wav", "in the project");
  write(f.session.mediaDirectory() / "audio" / "vox.wav", "in the media folder");
  const auto played = f.session.resolvePath("audio/vox.wav");
  const json result = f.run("media.move");
  CHECK(result["movedFiles"] == 0);
  REQUIRE(result["kept"].size() == 1);
  CHECK(result["kept"][0]["file"] == files::toUtf8(f.song / "audio" / "vox.wav"));
  CHECK(f.text(f.song / "audio" / "vox.wav") == "in the project");
  CHECK(f.session.resolvePath("audio/vox.wav") == played);  // it sounds the same
}

TEST_CASE("a file a clip names by its full path is not moved away from it", "[media][commands]") {
  MediaFixture f;
  const auto named = f.song / "audio" / "named.wav";
  f.open({files::toUtf8(named), "audio/other.wav"});
  write(named, "named");
  write(f.song / "audio" / "other.wav", "other");
  f.set(f.temp.path() / "media");
  const json result = f.run("media.move");
  CHECK(result["movedFiles"] == 1);
  REQUIRE(result["kept"].size() == 1);
  CHECK(f.text(named) == "named");
}

TEST_CASE("choosing another media folder loses sight of nothing", "[media][commands]") {
  MediaFixture f;
  f.open({"audio/vox.wav", "audio/new.wav"});
  const auto first = f.temp.path() / "first";
  const auto second = f.temp.path() / "second";
  f.set(first);
  f.run("project.save");
  const auto before = f.session.mediaDirectory();
  write(before / "audio" / "vox.wav", "vox");
  write(before / "renders" / files::fromUtf8("Canção.wav"), "export");

  const json set = f.set(second);
  CHECK(set["toMoveMb"].is_number());
  CHECK(f.session.mediaDirectory().parent_path() == second);
  CHECK(f.session.resolvePath("audio/vox.wav") == before / "audio" / "vox.wav");
  // A project that is opened later finds its files too.
  Session other;
  other.setMediaRootSource([] { return media::configuredRoot().path; });
  other.load(f.song);
  CHECK(other.resolvePath("audio/vox.wav") == before / "audio" / "vox.wav");
  // ... and where new files belong is the new folder.
  CHECK(f.session.resolvePath("audio/new.wav").parent_path().parent_path().parent_path() == second);

  SECTION("media.move takes them along") {
    const json moved = f.run("media.move");
    CHECK(moved["movedFiles"] == 2);
    CHECK(f.text(f.session.mediaDirectory() / "audio" / "vox.wav") == "vox");
    CHECK_FALSE(fs::exists(before));
    CHECK(fs::exists(first));  // the root is the user's folder
  }
  SECTION("back into the project folder: used where it is until it is moved") {
    write(f.song / "audio" / "loop.wav", "loop");
    f.run("media.set", {{"inProject", true}});
    CHECK(media::configuredRoot().path.empty());
    CHECK(f.session.mediaDirectory() == before);
    CHECK(f.session.resolvePath("audio/vox.wav") == before / "audio" / "vox.wav");
    f.run("project.save");

    const json moved = f.run("media.move");
    CHECK(moved["movedFiles"] == 2);
    CHECK(f.session.mediaDirectory() == f.session.directory());
    CHECK(f.text(f.song / "audio" / "vox.wav") == "vox");
    CHECK(f.text(f.song / "audio" / "loop.wav") == "loop");
    CHECK(f.text(f.song / "renders" / files::fromUtf8("Canção.wav")) == "export");
    CHECK_FALSE(fs::exists(before));
  }
  SECTION("back into a project folder that has another file of that name: refused") {
    write(f.song / "audio" / "vox.wav", "an older take");
    f.run("media.set", {{"inProject", true}});
    const auto error = expectError([&] { f.run("media.move"); });
    CHECK(error.code == errc::state);
    CHECK(f.text(before / "audio" / "vox.wav") == "vox");
    CHECK(f.text(f.song / "audio" / "vox.wav") == "an older take");
    CHECK(f.session.resolvePath("audio/vox.wav") == before / "audio" / "vox.wav");
  }
  SECTION("back into the project folder while something is imported") {
    f.run("media.set", {{"inProject", true}});
    bool imported = false;
    f.context.setProgressSink([&](double, const std::string&) {
      if (!std::exchange(imported, true)) write(before / "audio" / "new.wav", "imported meanwhile");
    });
    CHECK(expectError([&] { f.run("media.move"); }).code == errc::state);
    CHECK(f.text(f.session.resolvePath("audio/new.wav")) == "imported meanwhile");
    CHECK(f.text(before / "audio" / "vox.wav") == "vox");
    CHECK(f.run("media.move")["movedFiles"] == 3);
    CHECK(f.text(f.song / "audio" / "new.wav") == "imported meanwhile");
  }
  SECTION("the first folder again") {
    f.set(first);
    CHECK(f.session.mediaDirectory() == before);
    CHECK(media::formerRoots() == std::vector<fs::path>{second});
  }
}

namespace {

// An engine that does nothing but claim that an export runs.
struct ExportingEngine : EngineServices, RenderService {
  std::atomic<bool> exporting{false};
  PluginService* plugins() override { return nullptr; }
  TransportService* transport() override { return nullptr; }
  RenderService* renderer() override { return this; }
  DeviceService* devices() override { return nullptr; }
  json render(const json&) override { return {}; }
  ExportStatus exportStatus() const override {
    ExportStatus status;
    status.active = exporting;
    return status;
  }
};

}  // namespace

TEST_CASE("what replaces the project or moves its files waits for an export", "[media][version][commands]") {
  MediaFixture f;
  f.open({"audio/vox.wav"});
  write(f.song / "audio" / "vox.wav", "vox");
  f.set(f.temp.path() / "media");
  ExportingEngine engine;
  CommandContext context(f.session, f.registry, &engine);
  const std::string dir = files::toUtf8(f.song);

  engine.exporting = true;
  const std::vector<std::pair<const char*, json>> locked = {
      {"project.new", json{{"name", "x"}}}, {"project.open", json{{"dir", dir}}},      {"project.reload", json::object()},
      {"project.undo", json::object()},     {"project.redo", json::object()},          {"media.set", json{{"inProject", true}}},
      {"media.move", json::object()},       {"version.restore", json{{"commit", "a"}}}};
  for (const auto& [name, params] : locked) {
    INFO(name);
    CHECK(expectError([&] { f.registry.run(context, name, params); }).code == errc::state);
  }
  CHECK_NOTHROW(f.registry.run(context, "project.save", json::object()));
  CHECK_NOTHROW(f.registry.run(context, "media.info", json::object()));

  // One that began while the files were being copied reads the originals to its end.
  engine.exporting = false;
  bool waited = false;
  bool wholeWhileWaiting = false;
  context.setProgressSink([&](double, const std::string& message) {
    if (message.find("copying") == 0) engine.exporting = true;
    if (message.find("waiting") != 0) return;
    waited = true;
    wholeWhileWaiting = f.text(f.song / "audio" / "vox.wav") == "vox";
    engine.exporting = false;
  });
  CHECK(f.registry.run(context, "media.move", json::object())["movedFiles"] == 1);
  CHECK(waited);
  CHECK(wholeWhileWaiting);
  CHECK_FALSE(fs::exists(f.song / "audio" / "vox.wav"));
}

TEST_CASE("media.move stops when another project was opened meanwhile", "[media][commands]") {
  MediaFixture f;
  f.open({"audio/vox.wav"});
  write(f.song / "audio" / "vox.wav", "vox");
  f.set(f.temp.path() / "media");
  // The message thread is visited to look, and again when the copies are ready.
  int visits = 0;
  f.session.setMainThreadDispatcher([&](const std::function<void()>& job) {
    if (++visits == 2) f.session.newProject();
    job();
  });
  const auto error = expectError([&] { f.run("media.move"); });
  CHECK(error.code == errc::state);
  CHECK(f.text(f.song / "audio" / "vox.wav") == "vox");
}

TEST_CASE("a host that is quitting stops media.move, with every original in place", "[media][commands]") {
  MediaFixture f;
  f.open({"audio/vox.wav"});
  write(f.song / "audio" / "vox.wav", "vox");
  f.set(f.temp.path() / "media");
  f.session.commentFeed().shutdown();
  CHECK(expectError([&] { f.run("media.move"); }).code == errc::cancelled);
  CHECK(f.text(f.song / "audio" / "vox.wav") == "vox");
}

TEST_CASE("saving a copy never replaces the recordings of a project that was there", "[media][session]") {
  MediaFixture f;
  f.open({"audio/vox.wav"});
  write(f.song / "audio" / "vox.wav", "mine");
  const auto target = f.temp.path() / "Other song";
  write(target / "audio" / "vox.wav", "theirs");

  SECTION("in the project folders") {
    f.run("project.save", {{"dir", files::toUtf8(target)}});
    CHECK(f.text(target / "audio" / "vox.wav") == "mine");
    CHECK(f.text(target / "audio" / "vox-2.wav") == "theirs");
    f.run("project.save", {{"dir", files::toUtf8(f.song)}, {"overwrite", true}});  // and back: the same content is no conflict
    CHECK(f.text(f.song / "audio" / "vox.wav") == "mine");
    CHECK_FALSE(fs::exists(f.song / "audio" / "vox-2.wav"));
  }
  SECTION("with a media folder the copy gets one nobody has used") {
    f.set(f.temp.path() / "media");
    f.run("project.save");
    const auto first = f.session.mediaDirectory();
    f.run("project.save", {{"dir", files::toUtf8(target)}});
    const auto second = f.session.mediaDirectory();
    CHECK(second != first);
    CHECK(f.text(f.session.resolvePath("audio/vox.wav")) == "mine");
    CHECK(f.text(target / "audio" / "vox.wav") == "theirs");
    write(second / "audio" / "vox.wav", "of that copy");
    f.run("project.save", {{"dir", files::toUtf8(f.temp.path() / "third")}});
    CHECK(f.session.mediaDirectory() != second);
    CHECK(f.text(second / "audio" / "vox.wav") == "of that copy");
  }
  SECTION("without the drive of the media folder there is no silent copy") {
    f.set(f.temp.path() / "media");
    f.run("project.save");
    fs::remove_all(f.temp.path() / "media");
    CHECK(expectError([&] { f.run("project.save", {{"dir", files::toUtf8(f.temp.path() / "copy")}}); }).code == errc::io);
    CHECK_FALSE(fs::exists(f.temp.path() / "copy"));
  }
}

TEST_CASE("a copy of a project says which audio it could not take along", "[media][session]") {
  MediaFixture f;
  f.open({"audio/vox.wav", "audio/lost.wav"});
  write(f.song / "audio" / "vox.wav", "vox");
  const auto copy = f.temp.path() / "copy";

  SECTION("a file that is nowhere is reported") {
    const json saved = f.run("project.save", {{"dir", files::toUtf8(copy)}});
    CHECK(saved["missing"] == json{"audio/lost.wav"});
    CHECK(f.text(copy / "audio" / "vox.wav") == "vox");
    CHECK_FALSE(f.run("project.save").contains("missing"));
  }
  SECTION("with the drive of an earlier media folder away, nothing is written unless asked to") {
    const auto first = f.temp.path() / "first";
    f.set(first);
    f.run("project.save");
    write(f.session.mediaDirectory() / "audio" / "lost.wav", "on the first drive");
    f.set(f.temp.path() / "second");
    fs::rename(first, f.temp.path() / "unplugged");
    const auto error = expectError([&] { f.run("project.save", {{"dir", files::toUtf8(copy)}}); });
    CHECK(error.code == errc::io);
    CHECK(std::string(error.what()).find("audio/lost.wav") != std::string::npos);
    CHECK(std::string(error.what()).find(files::toUtf8(first)) != std::string::npos);
    CHECK(error.hint.find("allowMissing") != std::string::npos);
    CHECK_FALSE(fs::exists(copy));
    CHECK(f.session.directory() == f.song);

    const json saved = f.run("project.save", {{"dir", files::toUtf8(copy)}, {"allowMissing", true}});
    CHECK(saved["missing"] == json{"audio/lost.wav"});
    CHECK(f.text(f.session.resolvePath("audio/vox.wav")) == "vox");
  }
  SECTION("with the present media folder away, what there is goes into the project folder") {
    const auto media = f.temp.path() / "media";
    f.set(media);
    f.run("project.save");
    fs::rename(media, f.temp.path() / "unplugged");
    CHECK(expectError([&] { f.run("project.save", {{"dir", files::toUtf8(copy)}}); }).code == errc::io);
    CHECK_FALSE(fs::exists(copy));
    const json saved = f.run("project.save", {{"dir", files::toUtf8(copy)}, {"allowMissing", true}});
    CHECK(saved["missing"] == json{"audio/lost.wav"});
    CHECK(f.text(copy / "audio" / "vox.wav") == "vox");
    CHECK(f.text(f.session.resolvePath("audio/vox.wav")) == "vox");
    CHECK_FALSE(fs::exists(media));
  }
}

TEST_CASE("a new file never takes the name of audio that cannot be found now", "[media][session]") {
  MediaFixture f;
  f.open({"audio/vox.wav"});
  const auto source = f.temp.path() / "Desktop";
  write(source / "vox.wav", "another take");
  write(source / "VOX.wav.tmp", "x");

  SECTION("its drive is away") {
    CHECK(f.session.storeAudio(source / "vox.wav") == "audio/vox-2.wav");
    CHECK(f.text(f.song / "audio" / "vox-2.wav") == "another take");
  }
  SECTION("only undo still knows it, in other letters") {
    f.session.transact("delete", [](Project& p) { p.tracks[0].clips[0].file = "audio/Refrão.wav"; });
    f.session.transact("delete", [](Project& p) { p.tracks.clear(); });
    write(source / files::fromUtf8("REFRÃO.wav"), "r");
    CHECK(f.session.storeAudio(source / files::fromUtf8("REFRÃO.wav")) == "audio/REFRÃO-2.wav");
    CHECK(f.session.storeAudio(source / "vox.wav") == "audio/vox-2.wav");
  }
  SECTION("the file itself, there again, keeps its name") {
    write(f.song / "audio" / "vox.wav", "another take");
    CHECK(f.session.storeAudio(source / "vox.wav") == "audio/vox.wav");
    CHECK(f.session.storeAudio(f.song / "audio" / "vox.wav") == "audio/vox.wav");
  }
}

TEST_CASE("clip.add names the file it was given, not another one", "[media][commands]") {
  MediaFixture f;
  f.open({});
  f.set(f.temp.path() / "media");
  f.run("project.save");
  f.run("track.add", {{"name", "Audio"}});
  const std::string track = f.project().tracks[0].id;
  const auto add = [&](const fs::path& file) {
    f.run("clip.add", {{"track", track}, {"type", "audio"}, {"length", 4}, {"file", files::toUtf8(file)}});
    return f.project().tracks[0].clips.back().file;
  };
  const fs::path media = f.session.mediaDirectory();
  write(f.song / "audio" / "a.wav", "in the project folder");
  write(f.song / "audio" / "b.wav", "only here");
  write(media / "audio" / "a.wav", "in the media folder");

  CHECK(add(media / "audio" / "a.wav") == "audio/a.wav");
  CHECK(add(f.song / "audio" / "b.wav") == "audio/b.wav");
  CHECK(add(f.song / "audio" / "a.wav") == files::toUtf8(f.song / "audio" / "a.wav"));

  // An export: the next one of that name replaces it, or moves it to history/.
  write(media / "renders" / "Bounce.wav", "first export");
  CHECK(add(media / "renders" / "Bounce.wav") == "audio/Bounce.wav");
  write(media / "renders" / "Bounce.wav", "second export");
  CHECK(f.text(f.session.resolvePath("audio/Bounce.wav")) == "first export");
  CHECK(add(media / "renders" / "Bounce.wav") == "audio/Bounce-2.wav");
}

TEST_CASE("going back into the project folder never changes what a clip plays, exports included", "[media][commands]") {
  MediaFixture f;
  f.open({"renders/Bounce.wav"});  // as a project of an earlier MaxDaw may name it
  f.set(f.temp.path() / "media");
  f.run("project.save");
  const fs::path media = f.session.mediaDirectory();
  write(media / "renders" / "Bounce.wav", "what the clip plays");
  write(media / "renders" / "Mix.wav", "an export");
  write(f.song / "renders" / "Bounce.wav", "an older export");
  write(f.song / "renders" / "Mix.wav", "an older mix");
  f.run("media.set", {{"inProject", true}});
  const auto error = expectError([&] { f.run("media.move"); });
  CHECK(error.code == errc::state);
  CHECK(std::string(error.what()).find("Bounce.wav") != std::string::npos);
  CHECK(f.text(f.session.resolvePath("renders/Bounce.wav")) == "what the clip plays");

  fs::remove(f.song / "renders" / "Bounce.wav");
  f.run("media.move");
  CHECK(f.text(f.session.resolvePath("renders/Bounce.wav")) == "what the clip plays");
  CHECK(f.text(f.song / "renders" / "Mix.wav") == "an older mix");
  CHECK(f.text(f.song / "renders" / "Mix-2.wav") == "an export");  // no clip plays it: another name will do
}

TEST_CASE("media.move takes samples along with the samplers that play them", "[media][commands]") {
  // The state of the built-in sampler, as the engine keeps it.
  struct Samplers : PluginStateStore {
    std::map<std::string, json> live;
    std::optional<std::vector<std::uint8_t>> captureState(const PluginSlot& slot) override {
      const auto it = live.find(slot.id);
      if (it == live.end()) return std::nullopt;
      const std::string text = it->second.dump();
      return std::vector<std::uint8_t>(text.begin(), text.end());
    }
    void restoreState(const PluginSlot& slot, const std::vector<std::uint8_t>& state) override {
      live[slot.id] = json::parse(state.begin(), state.end());
    }
  } samplers;
  MediaFixture f;
  f.open({"audio/vox.wav"});
  for (const char* name : {"vox", "kick", "snare", "gone"}) write(f.song / "audio" / (std::string(name) + ".wav"), name);
  write(f.song / "audio" / "kit" / "1.wav", "one");
  f.session.setPluginStateStore(&samplers);
  const auto addSampler = [&](const char* key, const fs::path& path) {
    std::string id;
    f.session.transact("sampler", [&](Project& p) {
      Track track;
      track.id = p.allocId(idPrefix::track);
      id = p.allocId(idPrefix::pluginSlot);
      track.instrument = PluginSlot{id, "builtin:sampler", false, "", "", json::object()};
      p.tracks.push_back(track);
    });
    samplers.live[id] = {{"device", "sampler"}, {"file", ""}, {"folder", ""}, {"params", {{"gain", 1}}}};
    samplers.live[id][key] = files::toUtf8(path);
    return id;
  };
  const std::string kick = addSampler("file", f.song / "audio" / "kick.wav");
  const std::string kit = addSampler("folder", f.song / "audio" / "kit");
  const std::string gone = addSampler("file", f.song / "audio" / "gone.wav");
  f.run("project.save");
  f.session.transact("delete", [&](Project& p) { p.tracks.pop_back(); });  // undo can bring it back
  samplers.live.erase(gone);
  f.set(f.temp.path() / "media");
  const json moved = f.run("media.move");
  const fs::path media = f.session.mediaDirectory();

  CHECK(moved["movedFiles"] == 3);  // vox, kick, snare
  CHECK(moved["kept"].size() == 2);
  CHECK(moved["kept"].dump().find("a sampler") != std::string::npos);
  CHECK(samplers.live[kick]["file"] == files::toUtf8(media / "audio" / "kick.wav"));
  CHECK(samplers.live[kick]["params"]["gain"] == 1);
  CHECK(f.text(media / "audio" / "kick.wav") == "kick");
  CHECK(fs::exists(f.song / "audio" / "kit" / "1.wav"));
  CHECK(fs::exists(f.song / "audio" / "gone.wav"));

  // Closed without saving, the project still finds the sample when it is opened again; and
  // the change of the state file is no news for project.save.
  const json onDisk = json::parse(f.text(f.song / "plugin-state" / (kick + ".bin")));
  CHECK(onDisk["file"] == files::toUtf8(media / "audio" / "kick.wav"));
  CHECK_NOTHROW(f.run("project.save"));
  f.session.setPluginStateStore(nullptr);
}

TEST_CASE("project.prepare readies folders without opening them", "[project-folder][commands]") {
  CoreFixture f;
  TempDir temp;
  CHECK(expectError([&] { f.run("project.prepare"); }).code == errc::state);

  const auto project = [&](const fs::path& dir) { write(dir / "project.json", serializeProject(Project{})); };
  project(temp.path() / files::fromUtf8("Álbum") / files::fromUtf8("1 Início"));
  project(temp.path() / files::fromUtf8("Álbum") / "2 Fim");
  project(temp.path() / ".git" / "not me");
  project(temp.path() / files::fromUtf8("Álbum") / files::fromUtf8("1 Início") / "audio" / "nor me");
  write(temp.path() / "site" / "project.json", "{\"name\": \"a web page\"}");
  write(temp.path() / files::fromUtf8("Álbum") / "2 Fim" / ".gitignore", "mine\n");
#if defined(_WIN32)
  project(temp.path() / "hidden");
  SetFileAttributesW((temp.path() / "hidden").c_str(), FILE_ATTRIBUTE_HIDDEN);
#endif

  const auto one = files::toUtf8(temp.path() / files::fromUtf8("Álbum") / files::fromUtf8("1 Início"));
  CHECK(f.run("project.prepare", {{"dir", one}}) == json{{"prepared", 1}, {"folders", {one}}});
  CHECK(fs::exists(temp.path() / files::fromUtf8("Álbum") / files::fromUtf8("1 Início") / ".gitignore"));
  CHECK(expectError([&] { f.run("project.prepare", {{"dir", temp.utf8()}}); }).code == errc::notFound);
  CHECK(expectError([&] { f.run("project.prepare", {{"dir", files::toUtf8(temp.path() / "nowhere")}}); }).code == errc::notFound);

  const json all = f.run("project.prepare", {{"dir", temp.utf8()}, {"recursive", true}});
  CHECK(all["folders"] == json({one, files::toUtf8(temp.path() / files::fromUtf8("Álbum") / "2 Fim")}));
  CHECK_FALSE(all.contains("problems"));
  CHECK(files::readText(temp.path() / files::fromUtf8("Álbum") / "2 Fim" / ".gitignore") == "mine\n");
  CHECK_FALSE(fs::exists(temp.path() / "site" / ".gitignore"));
}

#if defined(_WIN32)
namespace {

long long parentProcess() {
  const HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  PROCESSENTRY32W entry{};
  entry.dwSize = sizeof entry;
  long long parent = 0;
  for (BOOL more = Process32FirstW(all, &entry); more; more = Process32NextW(all, &entry))
    if (entry.th32ProcessID == GetCurrentProcessId()) parent = entry.th32ParentProcessID;
  CloseHandle(all);
  return parent;
}

}  // namespace
#endif

TEST_CASE("project.open says where else a project is open", "[project-folder][commands]") {
  CoreFixture f;
  TempDir temp;
  const std::string dir = files::toUtf8(temp.path() / "Song");
  f.run("project.new", {{"name", "Song"}, {"dir", dir}});
  const auto announce = [&](const char* name, long long pid) {
    InstanceInfo info;
    info.name = name;
    info.pid = pid;
    info.port = 1;
    writeInstanceFile(info, instancesDirectory());
    // As the host does it, for another process.
    files::writeTextAtomic(instancesDirectory() / (std::string(name) + ".project"),
                           json{{"pid", pid}, {"dir", dir}, {"name", "Song"}}.dump());
  };
  announce("me", currentProcessId());
  CHECK_FALSE(f.run("project.open", {{"dir", dir}}).contains("alsoOpenIn"));
#if defined(_WIN32)
  // Any other live process: the one that started this test.
  const long long pid = parentProcess();
  if (!isProcessAlive(pid)) SKIP("what started this test is gone, so nobody can stand in for another host");
  announce("ana", pid);
  CHECK(f.run("project.open", {{"dir", dir}})["alsoOpenIn"] == json{"ana"});
#endif
}
