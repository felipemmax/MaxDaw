// Saving and opening when something else had its hands on the files: Git, another MaxDaw,
// another computer, or whoever wrote the project.

#include <map>

#include "TestSupport.h"
#include "core/model/ProjectJson.h"
#include "core/session/MediaFolder.h"
#include "core/session/ProjectFolder.h"

using namespace maxdaw;
using namespace maxdaw::test;

namespace fs = std::filesystem;

namespace {

void write(const fs::path& file, const std::string& content) {
  files::createDirectories(file.parent_path());
  files::writeTextAtomic(file, content);
}

struct FakeStore : PluginStateStore {
  std::map<std::string, std::string> live;
  std::optional<std::vector<std::uint8_t>> captureState(const PluginSlot& slot) override {
    const auto it = live.find(slot.id);
    if (it == live.end()) return std::nullopt;
    return std::vector<std::uint8_t>(it->second.begin(), it->second.end());
  }
  void restoreState(const PluginSlot& slot, const std::vector<std::uint8_t>& state) override {
    live[slot.id] = std::string(state.begin(), state.end());
  }
};

struct SavingFixture : CoreFixture {
  TempDir temp;
  fs::path song = temp.path() / files::fromUtf8("Canção");
  SavingFixture() { run("project.new", {{"name", "Song"}, {"dir", files::toUtf8(song)}}); }

  void rename(const std::string& name) {
    session.transact("rename", [&](Project& p) { p.name = name; });
  }
  // What `git pull` does: the file changes, MaxDaw is not told.
  void pull(const std::function<void(Project&)>& change) const {
    Project theirs = parseProject(files::readText(song / "project.json"));
    change(theirs);
    write(song / "project.json", serializeProject(theirs));
  }
  Project onDisk() const { return parseProject(files::readText(song / "project.json")); }
  std::string addPlugin() {
    std::string id;
    session.transact("plugin", [&](Project& p) {
      Track track;
      track.id = p.allocId(idPrefix::track);
      id = p.allocId(idPrefix::pluginSlot);
      track.instrument = PluginSlot{id, "builtin:synth", false, "", "", json::object()};
      p.tracks.push_back(track);
    });
    return id;
  }
};

}  // namespace

TEST_CASE("project.save does not write over what changed on disk meanwhile", "[session][io]") {
  SavingFixture f;
  f.rename("Mine");
  f.pull([](Project& p) { p.name = "Theirs"; });

  const auto error = expectError([&] { f.run("project.save"); });
  CHECK(error.code == errc::state);
  CHECK(error.hint.find("project.reload") != std::string::npos);
  CHECK(error.hint.find("overwrite") != std::string::npos);
  CHECK(f.onDisk().name == "Theirs");
  CHECK(f.session.isDirty());

  SECTION("project.reload takes theirs, and undo still has mine") {
    f.run("project.reload");
    CHECK(f.project().name == "Theirs");
    f.run("project.undo");
    CHECK(f.project().name == "Mine");
    CHECK_NOTHROW(f.run("project.save"));
    CHECK(f.onDisk().name == "Mine");
  }
  SECTION("overwrite keeps mine, once") {
    f.run("project.save", {{"overwrite", true}});
    CHECK(f.onDisk().name == "Mine");
    CHECK_NOTHROW(f.run("project.save"));
    f.pull([](Project& p) { p.name = "Theirs again"; });
    CHECK(expectError([&] { f.run("project.save"); }).code == errc::state);
  }
  SECTION("a reload inside a batch that fails is no reload") {
    CHECK_THROWS_AS(f.session.transact("batch",
                                       [&](Project&) {
                                         f.session.reloadFromDisk();
                                         throw CommandError(errc::invalid, "no");
                                       }),
                    CommandError);
    CHECK(f.project().name == "Mine");
    CHECK(expectError([&] { f.run("project.save"); }).code == errc::state);
    f.session.transact("batch", [&](Project&) { f.session.reloadFromDisk(); });
    CHECK_NOTHROW(f.run("project.save"));
    CHECK(f.onDisk().name == "Theirs");
  }
  SECTION("somewhere else it may be saved") {
    CHECK_NOTHROW(f.run("project.save", {{"dir", files::toUtf8(f.temp.path() / "elsewhere")}}));
    CHECK(f.onDisk().name == "Theirs");
  }
}

TEST_CASE("the same project in another layout, or no file at all, is no change", "[session][io]") {
  SavingFixture f;
  f.rename("Mine");
  SECTION("line ends and spaces") {
    std::string text = files::readText(f.song / "project.json"), crlf;
    for (const char c : text) crlf += c == '\n' ? std::string("\r\n") : std::string(1, c);
    write(f.song / "project.json", crlf);
  }
  SECTION("deleted") { fs::remove(f.song / "project.json"); }
  CHECK_NOTHROW(f.run("project.save"));
  CHECK(f.onDisk().name == "Mine");
}

TEST_CASE("a plugin's sound that changed on disk is not written over, and project.reload plays it", "[session][io]") {
  SavingFixture f;
  FakeStore store;
  f.session.setPluginStateStore(&store);
  const std::string slot = f.addPlugin();
  const std::string other = f.addPlugin();
  store.live[slot] = "first sound";
  store.live[other] = "first sound";
  f.run("project.save");
  const fs::path file = f.song / "plugin-state" / (slot + ".bin");
  REQUIRE(files::readText(file) == "first sound");
  CHECK_NOTHROW(f.run("project.save"));

  store.live[other] = "turned a knob in its window";
  write(file, "sound from the other computer");
  const auto error = expectError([&] { f.run("project.save"); });
  CHECK(error.code == errc::state);
  CHECK(std::string(error.what()).find(slot) != std::string::npos);
  CHECK(files::readText(file) == "sound from the other computer");

  f.run("project.reload");
  CHECK(store.live[slot] == "sound from the other computer");
  CHECK(store.live[other] == "turned a knob in its window");
  CHECK_NOTHROW(f.run("project.save"));
  CHECK(files::readText(file) == "sound from the other computer");
  f.session.setPluginStateStore(nullptr);
}

TEST_CASE("a save that failed halfway can simply be tried again", "[session][io]") {
  SavingFixture f;
  FakeStore store;
  f.session.setPluginStateStore(&store);
  const std::string slot = f.addPlugin();
  store.live[slot] = "one";
  f.run("project.save");
  store.live[slot] = "two";
  f.rename("Two");
  // The sound can be written, project.json cannot.
  files::createDirectories(f.song / "project.json.tmp");
  CHECK(expectError([&] { f.run("project.save"); }).code == errc::io);
  CHECK(f.onDisk().name == "Song");
  fs::remove(f.song / "project.json.tmp");
  CHECK_NOTHROW(f.run("project.save"));
  CHECK(f.onDisk().name == "Two");
  CHECK(files::readText(f.song / "plugin-state" / (slot + ".bin")) == "two");
  f.session.setPluginStateStore(nullptr);
}

TEST_CASE("project.save to the folder of another project asks first", "[session][io]") {
  SavingFixture f;
  const fs::path theirs = f.temp.path() / "Theirs";
  Project other;
  other.name = "Theirs";
  write(theirs / "project.json", serializeProject(other));
  const std::string before = files::readText(theirs / "project.json");

  for (const fs::path& dir : {theirs, theirs / "", theirs / "project.json"}) {
    INFO(files::toUtf8(dir));
    const auto error = expectError([&] { f.run("project.save", {{"dir", files::toUtf8(dir)}}); });
    CHECK(error.code == errc::state);
    CHECK(error.hint.find("overwrite") != std::string::npos);
    CHECK(expectError([&] { f.run("project.new", {{"dir", files::toUtf8(dir)}, {"discard", true}}); }).code == errc::state);
  }
  CHECK(files::readText(theirs / "project.json") == before);
  CHECK(f.session.directory() == f.song);
  f.run("project.save", {{"dir", files::toUtf8(theirs)}, {"overwrite", true}});
  CHECK(parseProject(files::readText(theirs / "project.json")).name == "Song");
}

TEST_CASE("the project's own folder, written in another way, is no other place", "[session][io]") {
  SavingFixture f;
  TempDir media;
  f.session.setMediaRootSource([&] { return media.path(); });
  f.run("project.save");
  const fs::path folder = f.session.mediaDirectory();
  const std::string id = f.project().media;
  std::string upper = files::toUtf8(f.temp.path());
  upper[0] = upper[0] == 'd' || upper[0] == 'D' ? (upper[0] == 'd' ? 'D' : 'd') : upper[0];
  for (const std::string& dir : {files::toUtf8(f.song) + "/", files::toUtf8(f.song) + "\\", upper + "/" + files::toUtf8(f.song.filename()) + "/.",
                                 files::toUtf8(f.song / "project.json")}) {
    INFO(dir);
    f.rename("again " + dir.substr(0, 1));
    f.run("project.save", {{"dir", dir}});
    CHECK(f.session.directory() == f.song);
    CHECK(f.project().media == id);
    CHECK(f.session.mediaDirectory() == folder);
  }
  Session other;
  other.setMediaRootSource([&] { return media.path(); });
  other.load(files::fromUtf8(files::toUtf8(f.song) + "/"));
  CHECK(other.directory() == f.song);
  CHECK(other.mediaDirectory() == folder);
}

TEST_CASE("a project cannot name files outside its folder", "[session][io]") {
  TempDir temp;
  const fs::path evil = temp.path() / "evil";
  write(temp.path() / "secret.bin", "secret");
  Project project;
  Track track;
  track.id = project.allocId(idPrefix::track);
  track.instrument = PluginSlot{project.allocId(idPrefix::pluginSlot), "builtin:synth", false, "../secret.bin", "", json::object()};
  const std::string slotId = track.instrument->id;
  std::vector<std::string> names = {"../secret.bin", "audio/../../secret.bin", "C:secret.bin", "/secret.bin"};
  for (const auto& name : names) {
    Clip clip;
    clip.id = project.allocId(idPrefix::clip);
    clip.type = ClipType::Audio;
    clip.length = 1;
    clip.file = name;
    track.clips.push_back(clip);
  }
  project.tracks.push_back(track);
  write(evil / "project.json", serializeProject(project));

  CoreFixture f;
  const json opened = f.run("project.open", {{"dir", files::toUtf8(evil)}});
  CHECK(opened["warnings"].size() == names.size());
  for (const auto& name : names) {
    INFO(name);
    CHECK_FALSE(fs::exists(f.session.resolvePath(name)));
  }
  CHECK_FALSE(f.session.readPluginState(*f.project().tracks[0].instrument));

  const fs::path copy = temp.path() / "deep" / "er" / "copy";
  const json saved = f.run("project.save", {{"dir", files::toUtf8(copy)}});
  CHECK(saved["missing"].size() == names.size());
  CHECK_FALSE(fs::exists(temp.path() / "deep" / "er" / "secret.bin"));
  CHECK_FALSE(fs::exists(temp.path() / "deep" / "secret.bin"));
  CHECK_FALSE(fs::exists(copy / "plugin-state" / (slotId + ".bin")));

  for (const char* bad : {"", "..", "../x", "a/../../x", "/x", "C:/x", "C:x", "//server/share/x", ".. /x", "a/..."}) {
    INFO(bad);
    CHECK_FALSE(files::staysInside(bad));
  }
  for (const char* good : {"audio/vox.wav", "./x", "audio/.hidden", "audio/a..b.wav", "audio/take 1..wav"}) {
    INFO(good);
    CHECK(files::staysInside(good));
  }
}

TEST_CASE("listeners hear of a project before it is read, and when that fails", "[session][io]") {
  struct Listener : Session::Listener {
    std::vector<std::string> heard;
    void projectChanged(const ChangeSet& changes, const Project&) override {
      if (changes.reset) heard.push_back("changed");
    }
    void projectWillLoad(const fs::path& directory) override { heard.push_back("will load " + files::toUtf8(directory.filename())); }
    void projectLoadFailed(const fs::path& directory) override { heard.push_back("failed " + files::toUtf8(directory.filename())); }
  } listener;
  TempDir temp;
  Session session;
  session.addListener(&listener);
  session.newProject(Project{}, temp.path() / "a");
  CHECK(listener.heard == std::vector<std::string>{"will load a", "changed"});
  listener.heard.clear();
  session.load(temp.path() / "a" / "project.json");
  CHECK(listener.heard == std::vector<std::string>{"will load a", "changed"});
  listener.heard.clear();
  write(temp.path() / "b" / "project.json", "{ broken");
  CHECK_THROWS_AS(session.load(temp.path() / "b"), CommandError);
  CHECK(listener.heard == std::vector<std::string>{"will load b", "failed b"});
  CHECK(session.directory() == temp.path() / "a");
  session.removeListener(&listener);
}

TEST_CASE("an agent does not take the project away that the human has open", "[session][commands]") {
  SavingFixture f;
  const fs::path other = f.temp.path() / "other";
  write(other / "project.json", serializeProject(Project{}));
  f.session.setHeldByHuman(true);
  for (const char* command : {"project.open", "project.new"}) {
    INFO(command);
    const json params = std::string(command) == "project.open" ? json{{"dir", files::toUtf8(other)}} : json::object();
    const auto error = expectError([&] { f.run(command, params); });
    CHECK(error.code == errc::state);
    CHECK(error.hint.find("--instance") != std::string::npos);
    CHECK(error.hint.find("`instance` of maxdaw_run") != std::string::npos);
    // It opens a project that exists, so it is no way to make a new one.
    CHECK((error.hint.find("maxdaw open") != std::string::npos) == (std::string(command) == "project.open"));
    CHECK(f.session.directory() == f.song);
  }
  SECTION("unless it insists") {
    f.run("project.open", {{"dir", files::toUtf8(other)}, {"discard", true}});
    CHECK(f.session.directory() == other);
  }
  SECTION("the human may") {
    CommandContext human = f.context;
    human.setCaller({"human", "Ana"});
    f.registry.run(human, "project.open", {{"dir", files::toUtf8(other)}});
    CHECK(f.session.directory() == other);
  }
  SECTION("nor does it move the human to a copy of it") {
    const fs::path backup = f.temp.path() / "Backup";
    const auto error = expectError([&] { f.run("project.save", {{"dir", files::toUtf8(backup)}}); });
    CHECK(error.code == errc::state);
    CHECK(error.hint.find("project.open") != std::string::npos);
    CHECK(f.session.directory() == f.song);
    CHECK_FALSE(fs::exists(backup));
    // Its own folder, however it is written, is no other one.
    CHECK_NOTHROW(f.run("project.save"));
    CHECK_NOTHROW(f.run("project.save", {{"dir", files::toUtf8(f.song / "." / "")}}));
    CommandContext human = f.context;
    human.setCaller({"human", "Ana"});
    f.registry.run(human, "project.save", {{"dir", files::toUtf8(backup)}});
    CHECK(f.session.directory() == backup);
  }
  SECTION("and nobody is in the way when the human is gone") {
    f.session.setHeldByHuman(false);
    CHECK_NOTHROW(f.run("project.new"));
  }
}

TEST_CASE("an agent may give the human's new project its folder", "[session][commands]") {
  CoreFixture f;
  TempDir temp;
  f.session.setHeldByHuman(true);
  CHECK_NOTHROW(f.run("project.save", {{"dir", files::toUtf8(temp.path() / "New")}}));
}

TEST_CASE("project.save says what it could not write next to the project", "[session][commands]") {
  SavingFixture f;
  CHECK_FALSE(f.run("project.save").contains("problems"));
  // Something in the way of the launcher, or no launcher to copy: other platforms have none.
  fs::remove(f.song / ".gitignore");
  fs::remove(f.song / kLauncherFileName);
  files::createDirectories(f.song / ".gitignore.tmp" / "in the way");
  const json saved = f.run("project.save");
  REQUIRE(saved.contains("problems"));
  CHECK(saved["problems"].size() == 1);
  CHECK(saved["problems"].dump().find(".gitignore") != std::string::npos);
}
