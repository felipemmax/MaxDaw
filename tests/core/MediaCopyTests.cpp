// Whose media folder is whose: a project folder can be copied, renamed, cloned, moved to
// another computer or replaced by a new project, all behind MaxDaw's back. None of it may
// let one project write into, or take files from, the media folder of another.

#include <map>
#include <optional>
#include <set>

#include <catch2/generators/catch_generators.hpp>

#include "TestSupport.h"
#include "core/model/ProjectJson.h"
#include "core/session/MediaFolder.h"
#include "core/session/ProjectFolder.h"
#include "core/util/AppPaths.h"
#include "core/util/FolderIdentity.h"
#include "core/util/Git.h"

using namespace maxdaw;
using namespace maxdaw::test;

namespace fs = std::filesystem;

namespace {

void write(const fs::path& file, const std::string& content) {
  files::createDirectories(file.parent_path());
  files::writeTextAtomic(file, content);
}

std::string read(const fs::path& file) { return files::readText(file); }

// One MaxDaw: its own session and commands, with the media root from the settings.
struct Daw : CoreFixture {
  Daw() {
    session.setMediaRootSource([] { return media::configuredRoot().path; });
  }
  void open(const fs::path& dir) { run("project.open", {{"dir", files::toUtf8(dir)}}); }
  fs::path media() const { return session.mediaDirectory(); }
  std::string plays(const std::string& file) const { return read(session.resolvePath(file)); }
  // What an export does: writes into renders/ of the media folder.
  void render(const std::string& content) const { write(media() / "renders" / "Song.wav", content); }
  // What audio.import does: a copy in the project, and a clip on a track of its own that plays it.
  std::string import(const fs::path& file) {
    const std::string stored = session.storeAudio(file);
    session.transact("import", [&](Project& p) {
      Track track;
      track.id = p.allocId(idPrefix::track);
      Clip clip;
      clip.id = p.allocId(idPrefix::clip);
      clip.type = ClipType::Audio;
      clip.length = 4;
      clip.file = stored;
      track.clips.push_back(clip);
      p.tracks.push_back(track);
    });
    return stored;
  }
};

// The built-in samplers of one project, as the engine keeps them.
struct Samplers : PluginStateStore {
  std::map<std::string, json> live;
  std::optional<std::vector<std::uint8_t>> captureState(const PluginSlot& slot) override {
    const auto it = live.find(slot.id);
    if (it == live.end()) return std::nullopt;
    const std::string text = it->second.dump();
    return std::vector<std::uint8_t>(text.begin(), text.end());
  }
  void restoreState(const PluginSlot& slot, const std::vector<std::uint8_t>& state) override {
    const json saved = json::parse(state.begin(), state.end());
    live[slot.id] = {{"device", "sampler"}, {"file", saved.at("file")}, {"folder", saved.value("folder", "")}, {"gain", saved.value("gain", 0)}};
  }
  std::string file(const std::string& slot) { return live.at(slot).at("file"); }
};

// A MaxDaw whose samplers can be looked at.
struct SamplerDaw : Daw {
  Samplers samplers;
  SamplerDaw() { session.setPluginStateStore(&samplers); }
  ~SamplerDaw() { session.setPluginStateStore(nullptr); }
  std::string add(const fs::path& sample) {
    std::string id;
    session.transact("sampler", [&](Project& p) {
      Track track;
      track.id = p.allocId(idPrefix::track);
      id = p.allocId(idPrefix::pluginSlot);
      track.instrument = PluginSlot{id, "builtin:sampler", false, "", "", json::object()};
      p.tracks.push_back(track);
    });
    samplers.live[id] = {{"device", "sampler"}, {"file", files::toUtf8(sample)}, {"folder", ""}, {"gain", 0}};
    return id;
  }
  // What the project's folder says about it.
  fs::path stateFile(const std::string& slot) const { return session.directory() / "plugin-state" / (slot + ".bin"); }
};

struct Folders {
  TempDir temp;
  fs::path songs = temp.path() / "songs";
  fs::path root = temp.path() / "ssd";

  Folders() {
    std::error_code ec;
    fs::remove(appDataDirectory() / "settings.json", ec);
    media::configureRoot({});  // forgets the roots of the test before
    fs::create_directories(songs);
  }
  void useRoot() {
    files::createDirectories(root);
    media::configureRoot(root);
  }
  // songs/Song: one clip on audio/vox.wav, saved, with an export.
  fs::path makeSong(Daw& daw, const std::string& vox = "the take") {
    Project project;
    project.name = "Song";
    Track track;
    track.id = project.allocId(idPrefix::track);
    Clip clip;
    clip.id = project.allocId(idPrefix::clip);
    clip.type = ClipType::Audio;
    clip.length = 4;
    clip.file = "audio/vox.wav";
    track.clips.push_back(clip);
    project.tracks.push_back(track);
    daw.session.newProject(project, songs / "Song");
    write(daw.media() / "audio" / "vox.wav", vox);
    daw.render("export of the original");
    return songs / "Song";
  }
};

void explorerCopy(const fs::path& from, const fs::path& to) {
  fs::copy(from, to, fs::copy_options::recursive);
}

std::string idIn(const fs::path& project) { return parseProject(read(project / "project.json")).media; }

// A project as 0.3.0 saved it: no media id anywhere.
void forgetId(const fs::path& project) {
  Project content = parseProject(read(project / "project.json"));
  content.media.clear();
  write(project / "project.json", serializeProject(content));
  std::error_code ec;
  fs::remove(project / ".maxdaw" / "media.json", ec);
}

// The tests' Git knows no user.
const Git::Environment kSomebody = {
    {"GIT_AUTHOR_NAME", "x"}, {"GIT_AUTHOR_EMAIL", "x@x"}, {"GIT_COMMITTER_NAME", "x"}, {"GIT_COMMITTER_EMAIL", "x@x"}};

// The state of a sampler as it was saved before it had the name in the project.
void forgetOwnName(const fs::path& stateFile) {
  json content = json::parse(read(stateFile));
  REQUIRE(content.erase("own") == 1);
  write(stateFile, content.dump());
}

}  // namespace

TEST_CASE("a project folder copied in Explorer leaves the original's media alone", "[media][copy]") {
  Folders f;
  f.useRoot();
  Daw original;
  const fs::path song = f.makeSong(original);
  const fs::path copy = f.songs / "Song copy";
  explorerCopy(song, copy);
  const std::string json = read(copy / "project.json");

  Daw other;
  other.open(copy);
  CHECK(read(copy / "project.json") == json);  // opening is not a change that Git would see
  CHECK_FALSE(other.session.isDirty());
  CHECK(other.plays("audio/vox.wav") == "the take");
  CHECK(other.media() != original.media());
  CHECK(other.media().parent_path() == f.root);

  other.render("export of the copy");
  CHECK(read(original.media() / "renders" / "Song.wav") == "export of the original");

  const auto info = other.run("media.info");
  CHECK(info["copyOf"] == files::toUtf8(song));
  CHECK(info["borrowedFiles"] == 1);
  CHECK(info["warnings"].dump().find("copy of") != std::string::npos);
  CHECK_FALSE(original.run("media.info").contains("copyOf"));

  SECTION("opened again it uses the same folder, without a word in project.json") {
    const auto own = other.media();
    Daw later;
    later.open(copy);
    CHECK(later.media() == own);
    CHECK(read(later.media() / "renders" / "Song.wav") == "export of the copy");
    CHECK(read(copy / "project.json") == json);
    original.open(song);
    CHECK(read(original.media() / "renders" / "Song.wav") == "export of the original");
    // Even when the git-ignored files are gone (git clean).
    fs::remove_all(copy / kLocalDir);
    Daw cleaned;
    cleaned.open(copy);
    CHECK(cleaned.media() == own);
  }
  SECTION("its next save brings the audio over, so that it survives the original") {
    other.run("project.save");
    CHECK(read(other.media() / "audio" / "vox.wav") == "the take");
    CHECK(other.run("media.info")["borrowedFiles"] == 0);
    CHECK(idIn(copy) == idIn(song));  // the identity of the song travels in Git
    fs::remove_all(original.media());
    fs::remove_all(song);
    Daw later;
    later.open(copy);
    CHECK(later.plays("audio/vox.wav") == "the take");
  }
  SECTION("media.move copies what it uses and takes nothing away") {
    const auto moved = other.run("media.move");
    CHECK(moved["copiedFiles"] == 1);
    CHECK(read(other.media() / "audio" / "vox.wav") == "the take");
    CHECK(original.plays("audio/vox.wav") == "the take");
    CHECK(read(original.media() / "renders" / "Song.wav") == "export of the original");
  }
  SECTION("back to the project folders: nothing leaves the original's folder either") {
    other.run("media.set", {{"inProject", true}});
    other.run("media.move");
    CHECK(read(copy / "audio" / "vox.wav") == "the take");
    CHECK(read(copy / "renders" / "Song.wav") == "export of the copy");
    CHECK(other.media() == other.session.directory());
    original.open(song);
    CHECK(original.plays("audio/vox.wav") == "the take");
    CHECK(read(f.root / files::fromUtf8(idIn(song)) / "renders" / "Song.wav") == "export of the original");
  }
}

TEST_CASE("a copy also takes along what its samplers play", "[media][copy]") {
  struct Sampler : PluginStateStore {
    json state = {{"file", ""}};
    std::optional<std::vector<std::uint8_t>> captureState(const PluginSlot&) override {
      const std::string text = state.dump();
      return std::vector<std::uint8_t>(text.begin(), text.end());
    }
    void restoreState(const PluginSlot&, const std::vector<std::uint8_t>& bytes) override {
      state = json::parse(bytes.begin(), bytes.end());
    }
  } sampler, copied;
  Folders f;
  f.useRoot();
  Daw original;
  const fs::path song = f.makeSong(original);
  write(original.media() / "audio" / "kick.wav", "kick");
  sampler.state["file"] = files::toUtf8(original.media() / "audio" / "kick.wav");
  original.session.setPluginStateStore(&sampler);
  original.session.transact("sampler", [](Project& p) {
    p.tracks[0].instrument = PluginSlot{p.allocId(idPrefix::pluginSlot), "builtin:sampler", false, "", "", json::object()};
  });
  original.run("project.save");
  explorerCopy(song, f.songs / "Copy");

  Daw other;
  other.session.setPluginStateStore(&copied);
  other.open(f.songs / "Copy");
  CHECK(copied.state["file"] == sampler.state["file"]);
  CHECK(other.run("media.info")["borrowedFiles"] == 2);
  const bool byMove = GENERATE(true, false);
  INFO("media.move: " << byMove);
  if (byMove) {
    CHECK(other.run("media.move")["copiedFiles"] == 2);
  } else {
    write(other.media() / "audio" / "kick.wav", "another kick");
    other.run("project.save");
    CHECK(read(other.media() / "audio" / "kick.wav") == "another kick");
  }
  const std::string file = copied.state["file"];
  CHECK(file.rfind(files::toUtf8(other.media()), 0) == 0);
  const json saved = json::parse(read(f.songs / "Copy" / "plugin-state" / (other.session.project().tracks[0].instrument->id + ".bin")));
  CHECK(saved["file"] == file);
  CHECK(saved["own"] == "audio/" + files::toUtf8(files::fromUtf8(file).filename()));
  CHECK(read(files::fromUtf8(file)) == "kick");
  CHECK(other.run("media.info")["borrowedFiles"] == 0);
  CHECK(sampler.state["file"] == files::toUtf8(original.media() / "audio" / "kick.wav"));
  CHECK(read(original.media() / "audio" / "kick.wav") == "kick");
  original.session.setPluginStateStore(nullptr);
  other.session.setPluginStateStore(nullptr);
}

TEST_CASE("a copy's sampler gets what a clip plays too, whatever path it names it by", "[media][copy]") {
  Folders f;
  f.useRoot();
  SamplerDaw original;
  const fs::path song = f.makeSong(original);
  // Two paths lead to the recording that the clip plays.
  REQUIRE(makeJunction(f.temp.path() / "link", f.root));
  const fs::path throughLink = f.temp.path() / "link" / files::fromUtf8(idIn(song)) / "audio" / "vox.wav";
  REQUIRE(fs::equivalent(throughLink, original.media() / "audio" / "vox.wav"));
  const std::string sampler = original.add(throughLink);
  original.run("project.save");
  explorerCopy(song, f.songs / "Copy");

  SamplerDaw other;
  other.open(f.songs / "Copy");
  CHECK(other.samplers.file(sampler) == files::toUtf8(throughLink));
  CHECK(other.run("media.info")["borrowedFiles"] == 1);
  if (GENERATE(true, false))
    CHECK(other.run("media.move")["copiedFiles"] == 1);
  else
    other.run("project.save");
  CHECK(other.samplers.file(sampler) == files::toUtf8(other.media() / "audio" / "vox.wav"));
  CHECK(other.run("media.info")["borrowedFiles"] == 0);
  CHECK(read(other.media() / "audio" / "vox.wav") == "the take");
  CHECK(read(throughLink) == "the take");

  // Nothing depends on the original any more, also when the copy is opened again.
  other.open(f.songs / "Copy");
  CHECK(other.samplers.file(sampler) == files::toUtf8(other.media() / "audio" / "vox.wav"));
}

TEST_CASE("a copy of a copy does not share the media folder it names", "[media][copy]") {
  Folders f;
  f.useRoot();
  Daw original;
  const fs::path song = f.makeSong(original);
  explorerCopy(song, f.songs / "B");
  Daw b;
  b.open(f.songs / "B");
  b.run("project.save");
  write(b.media() / "audio" / "only in b.wav", "of B");
  b.render("export of B");
  explorerCopy(f.songs / "B", f.songs / "C");  // with B's .maxdaw

  Daw c;
  c.open(f.songs / "C");
  CHECK(c.media() != b.media());
  CHECK(c.media() != original.media());
  CHECK(c.plays("audio/vox.wav") == "the take");
  CHECK(c.plays("audio/only in b.wav") == "of B");
  c.render("export of C");
  CHECK(read(b.media() / "renders" / "Song.wav") == "export of B");
}

TEST_CASE("a renamed project folder keeps its media folder, wherever it goes", "[media][copy]") {
  Folders f;
  f.useRoot();
  fs::path media;
  {
    Daw daw;
    f.makeSong(daw);
    media = daw.media();
  }
  const fs::path renamed = f.temp.path() / files::fromUtf8("Canções") / "Song v1";
  fs::create_directories(renamed.parent_path());
  fs::rename(f.songs / "Song", renamed);
  const std::string json = read(renamed / "project.json");
  Daw daw;
  daw.open(renamed);
  CHECK(daw.media() == media);
  CHECK(read(renamed / "project.json") == json);

  // The folder now is this project's: a copy of it is a copy.
  explorerCopy(renamed, f.songs / "Song");
  Daw copy;
  copy.open(f.songs / "Song");
  CHECK(copy.media() != media);
}

TEST_CASE("a new project where a renamed one was gets a media folder of its own", "[media][copy]") {
  Folders f;
  const bool withRoot = GENERATE(true, false);
  INFO("media root: " << withRoot);
  f.useRoot();
  Daw first;
  first.run("project.new", {{"name", "Beat"}, {"dir", files::toUtf8(f.songs / "Beat")}});
  first.render("export of the first");
  const fs::path media = first.media();
  first.run("project.new");
  fs::rename(f.songs / "Beat", f.songs / "Beat-v1");
  if (!withRoot) media::configureRoot({});  // its folder is now below a former root

  Daw second;
  second.run("project.new", {{"name", "Beat"}, {"dir", files::toUtf8(f.songs / "Beat")}});
  CHECK(second.media() != media);
  if (!withRoot) CHECK(second.media() == second.session.directory());
  second.render("export of the second");
  first.open(f.songs / "Beat-v1");
  CHECK(first.media() == media);
  CHECK(read(first.media() / "renders" / "Song.wav") == "export of the first");
}

TEST_CASE("two git worktrees of one song keep apart what they export", "[media][copy][version]") {
  Folders f;
  f.useRoot();
  Daw main;
  const fs::path song = f.makeSong(main);
  std::optional<Git> git;
  try {
    git.emplace(song);
  } catch (const CommandError& e) {
    SKIP(e.what());
  }
  main.run("version.save", {{"message", "First"}});
  const fs::path tree = f.songs / "Song-tree";
  git->require({"worktree", "add", "--quiet", "-b", "idea", files::toUtf8(tree)});

  Daw idea;
  idea.open(tree);
  CHECK(idea.plays("audio/vox.wav") == "the take");
  CHECK(idea.media() != main.media());
  idea.render("export of the idea");
  CHECK(read(main.media() / "renders" / "Song.wav") == "export of the original");

  // Neither opening nor working and saving touches the identity of the song: what Git
  // shows is the edit and nothing else.
  idea.session.transact("edit", [](Project& p) { p.key = "D minor"; });
  idea.run("version.save", {{"message", "Idea"}});
  CHECK(idIn(tree) == idIn(song));
  const std::string patch = Git(tree).require({"show", "--format=", "--unified=0", "--", "project.json"});
  CHECK(patch.find("media") == std::string::npos);
  CHECK(Git(tree).require({"status", "--porcelain"}).empty());
  main.open(song);
  CHECK(read(main.media() / "renders" / "Song.wav") == "export of the original");

  // A worktree that is made again at the same place finds its folder again.
  const fs::path media = idea.media();
  idea.session.newProject();
  git->require({"worktree", "remove", "--force", files::toUtf8(tree)});
  git->require({"worktree", "add", "--quiet", files::toUtf8(tree), "idea"});
  idea.open(tree);
  CHECK(idea.media() == media);
}

TEST_CASE("nothing is decided about a media folder while its drive is away", "[media][copy]") {
  Folders f;
  f.useRoot();
  Daw original;
  const fs::path song = f.makeSong(original);
  const fs::path copy = f.songs / "Song copy";
  explorerCopy(song, copy);
  const fs::path away = f.temp.path() / "unplugged";
  fs::rename(f.root, away);

  Daw other;
  other.open(copy);
  CHECK(expectError([&] { media::requireAvailable(other.media()); }).code == errc::io);
  other.session.transact("edit", [](Project& p) { p.key = "D minor"; });
  CHECK_NOTHROW(other.run("project.save"));
  CHECK_FALSE(fs::exists(f.root));

  // It comes back while the project is open.
  fs::rename(away, f.root);
  CHECK(other.media() != original.media());
  other.render("export of the copy");
  CHECK(read(original.media() / "renders" / "Song.wav") == "export of the original");
  CHECK(other.plays("audio/vox.wav") == "the take");
}

TEST_CASE("a media folder that comes from another computer goes on with the project", "[media][copy]") {
  Folders f;
  f.useRoot();
  std::string id;
  {
    Daw daw;
    id = idIn(f.makeSong(daw));
  }
  // The other computer kept the project at a path that means nothing here. The project
  // came over Git, the media folder on the SSD.
  const fs::path marker = f.root / files::fromUtf8(id) / media::kMarkerFileName;
  json content = json::parse(read(marker));
  content["project"] = "Q:/Musicas/Song";
  content["folder"] = "0123456789abcdef:00000000000000000000000000000000";
  content["computer"] = "ANOTHER-COMPUTER";
  write(marker, content.dump());
  fs::rename(f.songs / "Song", f.songs / "Cloned");
  std::error_code ec;
  fs::remove_all(f.songs / "Cloned" / kLocalDir, ec);

  Daw daw;
  daw.open(f.songs / "Cloned");
  CHECK(daw.media() == f.root / files::fromUtf8(id));
  CHECK(daw.plays("audio/vox.wav") == "the take");
  CHECK(json::parse(read(marker))["project"] == files::toUtf8(f.songs / "Cloned"));
}

TEST_CASE("the original on a drive that is not connected still owns its media folder", "[media][copy]") {
  Folders f;
  f.useRoot();
  Daw daw;
  const std::string id = idIn(f.makeSong(daw));
  const fs::path marker = f.root / files::fromUtf8(id) / media::kMarkerFileName;
  daw.run("project.new");
  json content = json::parse(read(marker));
  content.erase("folder");  // where the file system numbers its folders, that alone would tell
  std::string drive;
  for (const char* letter : {"Q:/", "R:/", "S:/", "T:/"})
    if (std::error_code ec; !fs::exists(letter, ec)) drive = letter;
  if (drive.empty()) SKIP("no unused drive letter");

  SECTION("another folder: the copy keeps away from it") {
    content["project"] = drive + "Songs/Song";
    write(marker, content.dump());
    daw.open(f.songs / "Song");
    CHECK(daw.media() != f.root / files::fromUtf8(id));
    CHECK(daw.plays("audio/vox.wav") == "the take");
  }
  SECTION("the same folder under another letter: it is that very drive") {
    // Whoever typed the path may have written it in another case.
    const fs::path path = (f.songs / "Song").relative_path();
    content["project"] = drive + (GENERATE(false, true) ? files::nameKey(path) : files::toUtf8(path));
    write(marker, content.dump());
    daw.open(f.songs / "Song");
    CHECK(daw.media() == f.root / files::fromUtf8(id));
  }
}

TEST_CASE("a project of 0.3.0, which has no media id, is not guessed about", "[media][copy]") {
  Folders f;
  Daw daw;
  const fs::path song = f.makeSong(daw);
  daw.run("project.new");
  forgetId(song);
  const std::string before = read(song / "project.json");
  f.useRoot();
  // What an earlier build derived from the path belongs to somebody else by now.
  const fs::path derived = f.root / files::fromUtf8(media::idForDirectory(fs::absolute(song).lexically_normal()));
  write(derived / "audio" / "vox.wav", "somebody else's");

  daw.open(song);
  CHECK(daw.plays("audio/vox.wav") == "the take");
  CHECK(daw.media() != derived);
  CHECK(read(song / "project.json") == before);

  // An export made without saving is still this project's the next time.
  daw.render("exported, never saved");
  const auto media = daw.media();
  daw.open(song);
  CHECK(daw.media() == media);
  CHECK(read(song / "project.json") == before);

  // Copied now, before it ever got an id: the copy does not take the folder over.
  explorerCopy(song, f.songs / "Song copy");
  Daw copy;
  copy.open(f.songs / "Song copy");
  CHECK(copy.media() != media);

  daw.run("project.save");
  CHECK(idIn(song) == files::toUtf8(media.filename()));
  CHECK(daw.media() == media);
  // What a copy calls the song is not the name of its own folder.
  copy.run("project.save");
  CHECK(idIn(f.songs / "Song copy") == idIn(song));
  CHECK(files::toUtf8(copy.media().filename()) == idIn(song) + "-2");

  SECTION("without a media root nothing is kept elsewhere") {
    media::configureRoot({});
    Daw plain;
    const fs::path fresh = f.songs / "Fresh";
    plain.run("project.new", {{"dir", files::toUtf8(fresh)}});
    CHECK(plain.media() == plain.session.directory());
  }
}

TEST_CASE("clones of a song without a media folder agree on its id when they choose one", "[media][copy]") {
  Folders f;
  Daw daw;
  const fs::path song = f.makeSong(daw);
  const std::string id = idIn(song);
  CHECK_FALSE(id.empty());
  daw.run("project.save");
  CHECK(idIn(song) == id);
  explorerCopy(song, f.songs / "clone");
  fs::remove_all(f.songs / "clone" / ".maxdaw");  // Git does not carry it
  daw.run("media.set", {{"root", files::toUtf8(f.root)}});
  Daw clone;
  clone.open(f.songs / "clone");
  for (Daw* each : {&daw, &clone}) {
    each->run("media.move");
    each->run("project.save");
    CHECK(each->plays("audio/vox.wav") == "the take");
  }
  CHECK(idIn(song) == id);
  CHECK(idIn(f.songs / "clone") == id);
  CHECK(daw.media() != clone.media());
}

TEST_CASE("clones of a song that was in Git without an id give it the same one", "[media][copy][version]") {
  Folders f;
  Daw daw;
  const fs::path song = f.makeSong(daw);
  daw.run("project.new");
  forgetId(song);
  const bool collection = GENERATE(false, true);
  const fs::path repo = collection ? f.songs : song;
  const fs::path clone = f.temp.path() / "another computer";
  try {
    const Git git(repo);
    git.require({"init", "--quiet"});
    git.require({"add", "--force", collection ? "Song/project.json" : "project.json"});
    git.require({"commit", "--quiet", "--message=0.3.0"}, {}, kSomebody);
    write(song / "project.json", read(song / "project.json") + "\n");
    git.require({"commit", "--quiet", "--all", "--message=later"}, {}, kSomebody);
    explorerCopy(repo, clone);  // as git clone makes it
  } catch (const CommandError& e) {
    SKIP(e.what());
  }
  const fs::path cloned = collection ? clone / "Song" : clone;
  if (GENERATE(false, true)) f.useRoot();
  for (const auto& project : {song, cloned}) {
    daw.open(project);
    daw.run("project.save");
  }
  const std::string id = idIn(song);
  CHECK(id.rfind("Song-", 0) == 0);
  CHECK(idIn(cloned) == id);
  // A new song in the same place is another one.
  daw.run("project.new");
  fs::remove_all(song / ".maxdaw");
  fs::remove(song / "project.json");
  daw.run("project.new", {{"name", "Song"}, {"dir", files::toUtf8(song)}});
  CHECK(idIn(song) != id);
}

TEST_CASE("a version from before the project had a media id still finds its audio", "[media][copy]") {
  Folders f;
  Daw daw;
  const fs::path song = f.makeSong(daw);
  daw.run("project.new");
  forgetId(song);
  daw.open(song);
  const std::string old = read(song / "project.json");
  daw.run("media.set", {{"root", files::toUtf8(f.root)}});
  daw.run("media.move");
  daw.run("project.save");
  const fs::path media = daw.media();
  REQUIRE(media.parent_path() == f.root);

  write(song / "project.json", old);  // git checkout
  Daw later;
  later.open(song);
  CHECK(later.media() == media);
  CHECK(later.plays("audio/vox.wav") == "the take");

  // Another project in this folder is another song.
  write(song / "project.json", serializeProject([] { Project p; p.media = "Other-123456"; return p; }()));
  later.open(song);
  CHECK(later.media() == f.root / "Other-123456");
}

TEST_CASE("a media folder below a former root that belongs to another project is only read", "[media][copy]") {
  Folders f;
  f.useRoot();
  Daw original;
  const fs::path song = f.makeSong(original);
  const fs::path former = original.media();
  const fs::path copy = f.songs / "Song copy";
  explorerCopy(song, copy);
  // Another drive is chosen, and the copy is the first to be opened there.
  const fs::path second = f.temp.path() / "second";
  Daw other;
  other.run("media.set", {{"root", files::toUtf8(second)}});
  other.open(copy);
  CHECK(other.plays("audio/vox.wav") == "the take");
  other.run("media.move");
  CHECK(read(former / "audio" / "vox.wav") == "the take");
  CHECK(read(former / "renders" / "Song.wav") == "export of the original");
  CHECK(read(other.media() / "audio" / "vox.wav") == "the take");

  original.open(song);
  CHECK(original.media() != other.media());
  CHECK(original.run("media.move")["movedFiles"] == 2);
  CHECK(original.plays("audio/vox.wav") == "the take");
  CHECK(read(original.media() / "renders" / "Song.wav") == "export of the original");
}

TEST_CASE("a project.json from somebody else cannot claim a project's media folder", "[media][copy]") {
  Folders f;
  f.useRoot();
  Daw victim;
  const std::string id = idIn(f.makeSong(victim));
  Project project;
  project.media = id;
  const fs::path evil = f.songs / "evil";
  write(evil / "project.json", serializeProject(project));
  write(evil / kLocalDir / "media.json", json{{"id", id}, {"reads", {"../../x", id}}}.dump());

  Daw daw;
  daw.open(evil);
  CHECK(daw.media().parent_path() == f.root);
  CHECK(daw.media() != victim.media());
  daw.render("foreign");
  daw.run("media.move");
  CHECK(read(victim.media() / "renders" / "Song.wav") == "export of the original");
}

TEST_CASE("a project plays its own file before another one's of the same name", "[media][copy]") {
  Folders f;
  f.useRoot();
  SECTION("two clones, each with audio in its project folder, one of which moves its own") {
    Daw a;
    const fs::path song = f.makeSong(a, "of A");
    a.run("media.set", {{"inProject", true}});
    a.run("media.move");
    REQUIRE(read(song / "audio" / "vox.wav") == "of A");
    explorerCopy(song, f.songs / "B");
    write(f.songs / "B" / "audio" / "vox.wav", "of B");
    a.run("media.set", {{"root", files::toUtf8(f.temp.path() / "new")}});
    a.run("media.move");

    Daw b;
    b.open(f.songs / "B");
    CHECK(b.plays("audio/vox.wav") == "of B");
    b.run("project.save");
    CHECK(b.plays("audio/vox.wav") == "of B");
    CHECK(b.run("media.move")["kept"].empty());
    CHECK(read(b.media() / "audio" / "vox.wav") == "of B");
    CHECK(a.plays("audio/vox.wav") == "of A");
  }
  SECTION("a copy whose own folder is below an earlier media root") {
    Daw original;
    const fs::path song = f.makeSong(original, "the first take");
    fs::remove(original.media() / "audio" / "vox.wav");
    explorerCopy(song, f.songs / "Song v2");
    Daw copy;
    copy.open(f.songs / "Song v2");
    write(copy.media() / "audio" / "vox.wav", "of v2");
    const fs::path second = f.temp.path() / "second";
    original.run("media.set", {{"root", files::toUtf8(second)}});
    write(original.media() / "audio" / "vox.wav", "of the original");

    copy.open(f.songs / "Song v2");
    CHECK(copy.media().parent_path() == second);
    CHECK(copy.plays("audio/vox.wav") == "of v2");
    copy.run("project.save");
    copy.run("media.move");
    CHECK(read(copy.media() / "audio" / "vox.wav") == "of v2");
    CHECK(original.plays("audio/vox.wav") == "of the original");
  }
}

TEST_CASE("what was recorded in a git worktree is there after merging it", "[media][copy][version]") {
  Folders f;
  f.useRoot();
  Daw main;
  const fs::path song = f.makeSong(main);
  std::optional<Git> git;
  try {
    git.emplace(song);
  } catch (const CommandError& e) {
    SKIP(e.what());
  }
  main.run("version.save", {{"message", "First"}});
  const fs::path tree = f.songs / "idea";
  git->require({"worktree", "add", "--quiet", "-b", "idea", files::toUtf8(tree)});
  Daw idea;
  idea.open(tree);
  const fs::path desktop = f.temp.path() / "desktop";
  write(desktop / "solo.wav", "solo of the idea");
  const std::string solo = idea.import(desktop / "solo.wav");
  idea.run("version.save", {{"message", "Solo"}});
  const bool removed = GENERATE(false, true);
  INFO("worktree removed: " << removed);

  SECTION("a file of the same name in both") {
    write(desktop / "main" / "solo.wav", "solo of main");
    const std::string mine = main.session.storeAudio(desktop / "main" / "solo.wav");
    CHECK(mine != solo);  // so nobody ever plays the other's
    CHECK(main.plays(mine) == "solo of main");
  }
  git->require({"merge", "--quiet", "idea"});
  if (removed) {
    idea.session.newProject();
    git->require({"worktree", "remove", "--force", files::toUtf8(tree)});
  }
  main.run("project.reload");
  CHECK(main.plays(solo) == "solo of the idea");
  const auto info = main.run("media.info");
  CHECK_FALSE(info.contains("copyOf"));  // it is the original
  CHECK(info["borrowedFiles"] == 1);
  CHECK(info["text"].get<std::string>().find("media.move") != std::string::npos);

  // The next save makes it this project's own; the other folder is only read.
  main.run("project.save");
  CHECK(read(main.media() / files::fromUtf8(solo)) == "solo of the idea");
  CHECK(main.run("media.info")["borrowedFiles"] == 0);
  const fs::path theirs = f.root / files::fromUtf8(idIn(song) + "-2") / files::fromUtf8(solo);
  CHECK(read(theirs) == "solo of the idea");
}

TEST_CASE("without a media folder the worktrees of a repository find each other's audio", "[media][copy][version]") {
  Folders f;
  SamplerDaw main;
  // The song is the repository, or one of the songs in it.
  const bool collection = GENERATE(false, true);
  INFO("in a collection: " << collection);
  const fs::path song = f.makeSong(main);
  write(song / "audio" / "kick.wav", "kick");
  const std::string sampler = main.add(song / "audio" / "kick.wav");
  const fs::path tree = f.temp.path() / "idea";
  const fs::path songInTree = collection ? tree / "Song" : tree;
  std::optional<Git> git;
  try {
    git.emplace(collection ? f.songs : song);
    if (collection) git->require({"init", "--quiet", "--initial-branch=main"});
    main.run("version.save", {{"message", "First"}});
  } catch (const CommandError& e) {
    if (e.code == errc::unsupported) SKIP(e.what());
    throw;
  }
  git->require({"worktree", "add", "--quiet", "-b", "idea", files::toUtf8(tree)});

  // What the main folder has plays in the worktree, and is copied when that is saved.
  SamplerDaw idea;
  CHECK_FALSE(idea.run("project.open", {{"dir", files::toUtf8(songInTree)}}).contains("warnings"));
  CHECK(idea.plays("audio/vox.wav") == "the take");
  write(f.temp.path() / "desktop" / "solo.wav", "solo of the idea");
  const std::string solo = idea.import(f.temp.path() / "desktop" / "solo.wav");
  const std::string snare = idea.add(songInTree / files::fromUtf8(solo));
  idea.run("version.save", {{"message", "Solo"}});
  CHECK(read(songInTree / "audio" / "vox.wav") == "the take");
  // The sampler of before still names the main folder, where the worktree's changes end up.
  CHECK(idea.samplers.file(sampler) == files::toUtf8(song / "audio" / "kick.wav"));
  const std::string changed = Git(tree).require({"show", "--format=", "--name-only"});
  CHECK(changed.find(sampler + ".bin") == std::string::npos);

  SECTION("two worktrees") {
    const fs::path third = f.temp.path() / "third";
    git->require({"worktree", "add", "--quiet", "-b", "third", files::toUtf8(third), "idea"});
    Daw other;
    other.open(collection ? third / "Song" : third);
    CHECK(other.plays(solo) == "solo of the idea");
    CHECK(other.plays("audio/vox.wav") == "the take");
  }
  SECTION("a folder that is none of its worktrees any more is not looked into") {
    fs::remove_all(tree);
    write(songInTree / files::fromUtf8(solo), "somebody else's");
    git->require({"merge", "--quiet", "idea"});
    main.run("project.reload");
    CHECK_FALSE(fs::exists(main.session.resolvePath(solo)));
  }
  SECTION("merged") {
    const bool withRoot = GENERATE(false, true);
    INFO("a media root was set meanwhile, and nothing moved yet: " << withRoot);
    if (withRoot) f.useRoot();
    git->require({"merge", "--quiet", "idea"});
    CHECK_FALSE(main.run("project.reload").contains("warnings"));
    CHECK(main.plays(solo) == "solo of the idea");
    CHECK(read(files::fromUtf8(main.samplers.file(snare))) == "solo of the idea");
    const auto info = main.run("media.info");
    CHECK(info["borrowedFiles"] == 1);
    CHECK_FALSE(info.contains("copyOf"));

    // This makes the take the main folder's own, so that the worktree can go.
    if (GENERATE(false, true))
      CHECK(main.run("media.move")["copiedFiles"] == 1);
    else
      main.run("project.save");
    CHECK(read(songInTree / files::fromUtf8(solo)) == "solo of the idea");
    CHECK(read(main.media() / files::fromUtf8(solo)) == "solo of the idea");
    CHECK(main.run("media.info")["borrowedFiles"] == 0);
    git->require({"worktree", "remove", "--force", files::toUtf8(tree)});
    main.open(song);
    CHECK(main.plays(solo) == "solo of the idea");
    CHECK(main.samplers.file(snare) == files::toUtf8(main.media() / files::fromUtf8(solo)));
    CHECK(read(files::fromUtf8(main.samplers.file(sampler))) == "kick");
  }
}

TEST_CASE("the worktrees of a repository agree on the song's media id", "[media][copy][version]") {
  Folders f;
  Daw main, idea;
  const fs::path song = f.makeSong(main);  // no media root yet, so no id
  const fs::path tree = f.songs / "idea";
  std::optional<Git> git;
  try {
    main.run("version.save", {{"message", "First"}});
    git.emplace(song);
  } catch (const CommandError& e) {
    if (e.code == errc::unsupported) SKIP(e.what());
    throw;
  }
  const auto addTree = [&] { git->require({"worktree", "add", "--quiet", "-b", "idea", files::toUtf8(tree)}); };
  const std::string order = GENERATE("made before media.move", "made after it", "known to the main folder only", "opened first", "saved first");
  INFO(order);
  if (order != "made after it") addTree();
  if (order == "opened first" || order == "saved first") {
    // The agent gets there before the main folder has found its media folder.
    main.run("project.new");
    f.useRoot();
    idea.open(tree);
    CHECK(idea.plays("audio/vox.wav") == "the take");
    if (order == "saved first") idea.run("project.save");
    CHECK_FALSE(main.run("project.open", {{"dir", files::toUtf8(song)}}).contains("warnings"));
    main.run("media.move");
  } else {
    f.useRoot();
    main.open(song);
    if (order == "known to the main folder only")
      main.render("exported, never saved");
    else
      main.run("media.move");
  }
  if (order == "made after it") addTree();

  // What was recorded before plays in the worktree, and each has a folder of its own.
  CHECK_FALSE(idea.run("project.open", {{"dir", files::toUtf8(tree)}}).contains("warnings"));
  CHECK(idea.plays("audio/vox.wav") == "the take");
  CHECK(main.plays("audio/vox.wav") == "the take");
  CHECK(idea.media() != main.media());
  CHECK(idea.media().parent_path() == f.root);
  CHECK(idea.run("media.info")["borrowedFiles"] == (order == "saved first" ? 0 : 1));  // a save copied it
  CHECK_FALSE(main.run("media.info").contains("copyOf"));  // whoever named the song
  idea.render("export of the idea");
  CHECK(read(main.media() / "renders" / "Song.wav") != "export of the idea");

  // Both sides write the same line, so Git has nothing to ask.
  idea.session.transact("edit", [](Project& p) { p.loop.end = 32; });
  idea.run("version.save", {{"message", "Idea"}});
  main.session.transact("edit", [](Project& p) { p.tracks[0].name = "Vocals"; });
  main.run("version.save", {{"message", "Main"}});
  CHECK_FALSE(idIn(song).empty());
  CHECK(idIn(tree) == idIn(song));
  CHECK_NOTHROW(git->require({"merge", "--quiet", "--no-edit", "idea"}, {}, kSomebody));
  CHECK_FALSE(main.run("project.reload").contains("warnings"));
  CHECK(main.session.project().loop.end == 32);
  CHECK(main.session.project().tracks[0].name == "Vocals");
  CHECK(main.plays("audio/vox.wav") == "the take");
}

TEST_CASE("a version of a worktree leaves the samplers alone that nobody changed there", "[media][copy][version]") {
  Folders f;
  const bool withRoot = GENERATE(true, false);
  const bool older = GENERATE(false, true);
  INFO("media root: " << withRoot << ", saved by an older MaxDaw: " << older);
  if (withRoot) f.useRoot();
  SamplerDaw main;
  const fs::path song = f.makeSong(main);
  write(main.media() / "audio" / "kick.wav", "kick");
  const std::string kick = files::toUtf8(main.media() / "audio" / "kick.wav");
  const std::string sampler = main.add(files::fromUtf8(kick));
  const fs::path tree = f.temp.path() / "idea";
  std::optional<Git> git;
  try {
    main.run("version.save", {{"message", "First"}});
    git.emplace(song);
  } catch (const CommandError& e) {
    if (e.code == errc::unsupported) SKIP(e.what());
    throw;
  }
  if (older) {
    forgetOwnName(main.stateFile(sampler));
    git->require({"commit", "--quiet", "--all", "-m", "as it was"}, {}, kSomebody);
    main.open(song);
  }
  git->require({"worktree", "add", "--quiet", "-b", "idea", files::toUtf8(tree)});

  SamplerDaw idea;
  idea.open(tree);
  idea.session.transact("edit", [](Project& p) { p.key = "D minor"; });
  idea.run("version.save", {{"message", "Idea"}});
  idea.run("version.save", {{"message", "nothing"}});
  CHECK(Git(tree).require({"show", "--format=", "--name-only"}) == "project.json");
  CHECK(idea.samplers.file(sampler) == kick);  // it stays when the worktree goes
  CHECK(idea.run("media.info")["borrowedFiles"] == 0);
  CHECK(idea.run("media.info")["toMoveMb"] == 0.0);

  main.samplers.live[sampler]["gain"] = 6;
  main.run("version.save", {{"message", "Louder"}});
  CHECK_NOTHROW(git->require({"merge", "--quiet", "--no-edit", "idea"}, {}, kSomebody));
  CHECK_FALSE(main.run("project.reload").contains("warnings"));
  CHECK(main.samplers.live[sampler]["gain"] == 6);
  CHECK(main.samplers.file(sampler) == kick);
}

TEST_CASE("a worktree is merged again and again without a conflict in its samplers", "[media][copy][version]") {
  Folders f;
  const bool withRoot = GENERATE(true, false);
  INFO("media root: " << withRoot);
  if (withRoot) f.useRoot();
  SamplerDaw main;
  const fs::path song = f.makeSong(main);
  const fs::path tree = f.temp.path() / "idea";
  std::optional<Git> git;
  try {
    main.run("version.save", {{"message", "First"}});
    git.emplace(song);
  } catch (const CommandError& e) {
    if (e.code == errc::unsupported) SKIP(e.what());
    throw;
  }
  git->require({"worktree", "add", "--quiet", "-b", "idea", files::toUtf8(tree)});
  SamplerDaw idea;
  idea.open(tree);
  write(f.temp.path() / "library" / "snare.wav", "snare");
  const std::string stored = idea.session.storeAudio(f.temp.path() / "library" / "snare.wav");
  const std::string sampler = idea.add(idea.session.resolvePath(stored));
  idea.run("version.save", {{"message", "Snare"}});
  const auto merge = [&] {
    CHECK_NOTHROW(git->require({"merge", "--quiet", "--no-edit", "idea"}, {}, kSomebody));
    CHECK_FALSE(main.run("project.reload").contains("warnings"));
  };
  merge();
  main.session.transact("edit", [](Project& p) { p.key = "D minor"; });
  main.run("version.save", {{"message", "Main"}});
  CHECK(git->require({"show", "--format=", "--name-only"}) == "project.json");
  CHECK(files::fromUtf8(main.samplers.file(sampler)).parent_path().parent_path() == main.media());
  CHECK(main.run("media.info")["borrowedFiles"] == 0);

  idea.samplers.live[sampler]["gain"] = 3;
  idea.run("version.save", {{"message", "Louder"}});
  merge();
  CHECK(main.samplers.live[sampler]["gain"] == 3);
  main.run("version.save", {{"message", "Merged"}});
  git->require({"worktree", "remove", "--force", files::toUtf8(tree)});
  main.run("project.new");
  main.open(song);
  CHECK(read(files::fromUtf8(main.samplers.file(sampler))) == "snare");
}

TEST_CASE("a stored name means one recording for everybody who gets the project", "[media][copy]") {
  Folders f;
  f.useRoot();
  Daw daw;
  const fs::path song = f.makeSong(daw);
  const fs::path desktop = f.temp.path() / "desktop";
  write(desktop / files::fromUtf8("Refrão.wav"), "one");
  write(desktop / "other" / files::fromUtf8("Refrão.wav"), "two");
  const auto hashed = [](const std::string& name) {
    return name.rfind("audio/Refrão-", 0) == 0 && name.size() == std::string("audio/Refrão-3fa2c1.wav").size();
  };

  SECTION("alone, it keeps its name") {
    CHECK(daw.session.storeAudio(desktop / files::fromUtf8("Refrão.wav")) == "audio/Refrão.wav");
    CHECK(daw.session.storeAudio(desktop / "other" / files::fromUtf8("Refrão.wav")) == "audio/Refrão-2.wav");
  }
  SECTION("in Git, or next to a copy, or with a media root away, the name says what is in it") {
    const std::string why = GENERATE("git", "copy", "the original's copy", "root away");
    INFO(why);
    if (why == "git") {
      files::createDirectories(f.songs / ".git");  // around the collection
    } else if (why == "copy") {
      explorerCopy(song, f.songs / "Copy");
      daw.open(f.songs / "Copy");
    } else if (why == "the original's copy") {
      explorerCopy(song, f.songs / "Copy");
      Daw other;
      other.open(f.songs / "Copy");
      daw.open(song);
    } else {
      media::configureRoot(f.temp.path() / "elsewhere");
      files::createDirectories(f.temp.path() / "elsewhere");
      fs::rename(f.root, f.temp.path() / "unplugged");
      daw.open(song);
    }
    const std::string one = daw.session.storeAudio(desktop / files::fromUtf8("Refrão.wav"));
    const std::string two = daw.session.storeAudio(desktop / "other" / files::fromUtf8("Refrão.wav"));
    CHECK(hashed(one));
    CHECK(hashed(two));
    CHECK(one != two);
    CHECK(daw.plays(one) == "one");
    CHECK(daw.plays(two) == "two");
    // The same recording again, from anywhere: the same name, and no second copy.
    CHECK(daw.session.storeAudio(desktop / files::fromUtf8("Refrão.wav")) == one);
    write(desktop / "back" / files::fromUtf8(one).filename(), "one");
    CHECK(daw.session.storeAudio(desktop / "back" / files::fromUtf8(one).filename()) == one);
    std::size_t copies = 0;
    for (const auto& entry : fs::directory_iterator(daw.media() / "audio"))
      if (files::toUtf8(entry.path().filename()).rfind("Refrão", 0) == 0) ++copies;
    CHECK(copies == 2);
  }
}

TEST_CASE("an import while a media root is away does not take a name that an older version plays", "[media][copy][version]") {
  Folders f;
  f.useRoot();
  Daw daw;
  const fs::path song = f.makeSong(daw);
  std::string first;
  try {
    first = daw.run("version.save", {{"message", "with the take"}})["commit"];
  } catch (const CommandError& e) {
    if (e.code == errc::unsupported) SKIP(e.what());
    throw;
  }
  daw.session.transact("delete", [](Project& p) { p.tracks.clear(); });
  daw.run("version.save", {{"message", "without"}});
  fs::rename(f.root, f.temp.path() / "unplugged");
  daw.run("media.set", {{"root", files::toUtf8(f.temp.path() / "second")}});
  daw.open(song);
  write(f.temp.path() / "desktop" / "vox.wav", "another take");
  const std::string other = daw.import(f.temp.path() / "desktop" / "vox.wav");
  CHECK(other != "audio/vox.wav");
  daw.run("project.save");
  fs::rename(f.temp.path() / "unplugged", f.root);
  daw.run("version.restore", {{"commit", first}});
  CHECK(daw.plays("audio/vox.wav") == "the take");
}

TEST_CASE("a merge that brings another computer's media id keeps this one's recordings", "[media][copy]") {
  Folders f;
  Daw daw;
  const fs::path song = f.makeSong(daw);
  daw.run("media.set", {{"root", files::toUtf8(f.root)}});
  daw.run("media.move");
  daw.run("project.save");
  const fs::path before = daw.media();
  REQUIRE(read(before / "audio" / "vox.wav") == "the take");

  Project merged = parseProject(read(song / "project.json"));
  merged.media = "Song-ffffff";
  write(song / "project.json", serializeProject(merged));
  const bool reopened = GENERATE(false, true);
  INFO("opened again: " << reopened);
  if (reopened)
    daw.open(song);
  else
    daw.run("project.reload");
  CHECK(daw.media() == f.root / "Song-ffffff");
  CHECK(daw.plays("audio/vox.wav") == "the take");
  CHECK_FALSE(daw.run("media.info").contains("copyOf"));

  SECTION("they are its own, so media.move takes them along") {
    CHECK(daw.run("media.move")["movedFiles"] == 2);
    CHECK(read(daw.media() / "audio" / "vox.wav") == "the take");
    CHECK_FALSE(fs::exists(before));
  }
  SECTION("the id of before again") {
    merged.media = files::toUtf8(before.filename());
    write(song / "project.json", serializeProject(merged));
    daw.open(song);
    CHECK(daw.media() == before);
    CHECK(daw.plays("audio/vox.wav") == "the take");
  }
  SECTION("another copy does not take them over") {
    explorerCopy(song, f.songs / "Copy");
    Daw copy;
    copy.open(f.songs / "Copy");
    CHECK(copy.plays("audio/vox.wav") == "the take");
    copy.run("media.move");
    CHECK(read(before / "audio" / "vox.wav") == "the take");
  }
}

TEST_CASE("a folder is known again after it was renamed, and a copy is another one", "[media][identity]") {
  TempDir temp;
  const fs::path folder = temp.path() / "Song";
  fs::create_directories(folder);
  const std::string identity = files::folderIdentity(folder);
  if (identity.empty()) SKIP("the temporary directory is on a file system without folder numbers");
  CHECK(fs::equivalent(files::findFolder(identity), folder));
  const fs::path renamed = temp.path() / files::fromUtf8("Álbum") / "Song v1";
  fs::create_directories(renamed.parent_path());
  fs::rename(folder, renamed);
  CHECK(files::folderIdentity(renamed) == identity);
  CHECK(files::toUtf8(files::findFolder(identity, folder)) == files::toUtf8(fs::canonical(renamed)));
  fs::create_directories(folder);
  CHECK(files::folderIdentity(folder) != identity);

  // Deleted in Explorer: it is in the Recycle Bin.
  fs::create_directories(temp.path() / "$RECYCLE.BIN" / "S-1");
  fs::rename(renamed, temp.path() / "$RECYCLE.BIN" / "S-1" / "$R123");
  CHECK(files::findFolder(identity).empty());
  fs::remove(temp.path() / "$RECYCLE.BIN" / "S-1" / "$R123");
  CHECK(files::findFolder(identity).empty());
  CHECK(files::folderIdentity(renamed).empty());
  for (const char* bad : {"", "x", "0123456789abcdef", "0123456789abcdef:zz"}) CHECK(files::findFolder(bad).empty());
}

TEST_CASE("a copy that is opened first does not take the recordings of a renamed original", "[media][copy]") {
  Folders f;
  f.useRoot();
  if (files::folderIdentity(f.songs).empty()) SKIP("the temporary directory is on a file system without folder numbers");
  fs::path media;
  {
    Daw original;
    f.makeSong(original);
    media = original.media();
    write(media / "audio" / "second take.wav", "only the original uses it");
  }
  const fs::path backup = f.songs / "Song backup";
  explorerCopy(f.songs / "Song", backup);  // with .maxdaw
  const std::string kind = GENERATE("renamed", "renamed, and the copy has its old name");
  INFO(kind);
  const fs::path renamed = f.songs / "Song final";
  fs::rename(f.songs / "Song", renamed);
  const fs::path copyNow = kind == "renamed" ? backup : f.songs / "Song";
  if (copyNow != backup) fs::rename(backup, copyNow);

  Daw copy;
  copy.open(copyNow);
  CHECK(copy.media() != media);
  CHECK(copy.plays("audio/vox.wav") == "the take");
  const auto info = copy.run("media.info");
  REQUIRE(info.contains("copyOf"));
  CHECK(fs::equivalent(files::fromUtf8(info["copyOf"].get<std::string>()), renamed));
  // The marker goes with the owner.
  CHECK(fs::equivalent(files::fromUtf8(json::parse(read(media / media::kMarkerFileName))["project"].get<std::string>()), renamed));
  copy.run("media.set", {{"inProject", true}});
  copy.run("media.move");
  CHECK(read(copyNow / "audio" / "vox.wav") == "the take");
  fs::remove_all(copyNow);

  Daw original;
  original.open(renamed);
  CHECK(original.plays("audio/vox.wav") == "the take");
  CHECK(read(media / "audio" / "second take.wav") == "only the original uses it");
}

TEST_CASE("from the media folder of a project that is gone only what is used is moved away", "[media][copy]") {
  Folders f;
  f.useRoot();
  fs::path media;
  {
    Daw original;
    f.makeSong(original);
    media = original.media();
    write(media / "audio" / "second take.wav", "nobody here uses it");
  }
  const fs::path backup = f.songs / "Song backup";
  explorerCopy(f.songs / "Song", backup);
  fs::remove_all(f.songs / "Song");
  const bool inProject = GENERATE(true, false);
  INFO("into the project folder: " << inProject);
  // An export of the same name is no obstacle.
  write(media / "renders" / "Mix.wav", "of the original");
  if (inProject) write(backup / "renders" / "Mix.wav", "of the backup");

  Daw daw;
  daw.open(backup);
  CHECK(daw.media() == media);  // nobody else has it
  CHECK_FALSE(daw.run("media.info").contains("copyOf"));
  if (inProject)
    daw.run("media.set", {{"inProject", true}});
  else
    daw.run("media.set", {{"root", files::toUtf8(f.temp.path() / "second")}});
  const auto moved = daw.run("media.move");
  // The project that is gone finds what is below a media root, but not what is in this folder.
  CHECK(moved["movedFiles"] == (inProject ? 0 : 1));
  CHECK(moved["copiedFiles"] == (inProject ? 4 : 3));
  REQUIRE(moved["kept"].size() == (inProject ? 4 : 3));
  if (inProject) {
    CHECK(read(backup / "renders" / "Mix.wav") == "of the backup");
    CHECK(read(backup / "renders" / "Mix-2.wav") == "of the original");
  }
  CHECK(moved["kept"].dump().find(files::toUtf8(f.songs / "Song")) != std::string::npos);
  CHECK(read(daw.media() / "audio" / "vox.wav") == "the take");
  CHECK(read(daw.media() / "audio" / "second take.wav") == "nobody here uses it");
  CHECK(read(media / "audio" / "second take.wav") == "nobody here uses it");
  CHECK(read(media / "renders" / "Song.wav") == "export of the original");
  CHECK(fs::exists(media / "audio" / "vox.wav") == inProject);

  // Done: what stays there is no longer news, and new audio goes where it was told to.
  daw.open(backup);
  CHECK(daw.run("media.info")["toMoveMb"] == 0.0);
  CHECK(daw.media().parent_path() == (inProject ? f.songs : f.temp.path() / "second"));
  if (inProject)
    CHECK(expectError([&] { daw.run("media.move"); }).code == errc::state);  // nothing to move
  else
    CHECK(daw.run("media.move")["movedFiles"] == 0);
  CHECK(read(media / "audio" / "second take.wav") == "nobody here uses it");
}

TEST_CASE("one media root that is written in two ways is one", "[media][copy]") {
  Folders f;
  f.useRoot();
  fs::path media;
  {
    Daw original;
    f.makeSong(original);
    media = original.media();
  }
  const fs::path moved = f.songs / "Moved";
  explorerCopy(f.songs / "Song", moved);
  fs::remove_all(f.songs / "Song");
  {
    Daw daw;
    daw.open(moved);
    REQUIRE(daw.media() == media);  // it took over what nobody else has any more
  }

  // The settings say one, the environment of this host the other.
  REQUIRE(makeJunction(f.temp.path() / "link", f.root));
  const ScopedVariable environment("MAXDAW_MEDIA_DIR", files::toUtf8(f.temp.path() / "link"));
  media::configureRoot(f.root);
  CHECK(media::formerRoots().empty());
  Daw daw;
  daw.open(moved);
  REQUIRE(fs::equivalent(daw.media(), media));
  CHECK(daw.run("media.move")["movedFiles"] == 0);
  CHECK(fs::equivalent(daw.media(), media));
  CHECK_FALSE(daw.run("media.info").contains("copyOf"));
  CHECK_FALSE(daw.run("media.info").contains("borrowedFiles"));
  CHECK(read(daw.media() / "renders" / "Song.wav") == "export of the original");
}

TEST_CASE("what a project records and exports after it took a media folder over is its own", "[media][copy]") {
  Folders f;
  f.useRoot();
  fs::path media;
  {
    Daw original;
    f.makeSong(original);
    media = original.media();
    write(media / "audio" / "second take.wav", "nobody here uses it");
  }
  // To another drive: a new folder there, and the old one deleted.
  const fs::path song = f.temp.path() / "drive" / "Song";
  fs::create_directories(song.parent_path());
  explorerCopy(f.songs / "Song", song);
  fs::remove_all(f.songs / "Song");
  const auto keptIn = [](const json& moved) {
    std::set<std::string> names;
    for (const auto& kept : moved["kept"]) names.insert(files::toUtf8(files::fromUtf8(kept["file"].get<std::string>()).filename()));
    return names;
  };
  const auto put = [](const Daw& daw, const char* name) {
    write(daw.media() / files::fromUtf8(name), name);
    return read(daw.media() / files::fromUtf8(name));
  };
  {
    Daw daw;
    daw.open(song);
    REQUIRE(daw.media() == media);
    put(daw, "renders/Mix v2.wav");
    put(daw, "history/Mix v1.wav");
    put(daw, "audio/new take.wav");
    daw.session.transact("record", [](Project& p) { p.tracks[0].clips[0].file = "audio/new take.wav"; });
    daw.run("project.save");
  }

  // Later, and from one root to the next: only what was there before stays.
  const std::set<std::string> before = {"second take.wav", "vox.wav", "Song.wav"};
  for (const char* root : {"second", "third"}) {
    INFO(root);
    Daw daw;
    daw.open(song);
    const fs::path from = daw.media();
    daw.run("media.set", {{"root", files::toUtf8(f.temp.path() / root)}});
    const json moved = daw.run("media.move");
    CHECK(moved["movedFiles"] == 3);
    CHECK(keptIn(moved) == before);
    for (const char* name : {"renders/Mix v2.wav", "history/Mix v1.wav", "audio/new take.wav"}) {
      CHECK(read(daw.media() / files::fromUtf8(name)) == name);
      CHECK_FALSE(fs::exists(from / files::fromUtf8(name)));
    }
    CHECK(read(from / "audio" / "second take.wav") == "nobody here uses it");
  }
  // On the way back into the project folder also what it plays.
  Daw daw;
  daw.open(song);
  daw.run("media.set", {{"inProject", true}});
  const json moved = daw.run("media.move");
  CHECK(moved["movedFiles"] == 3);
  CHECK(keptIn(moved) == before);
  CHECK(read(song / "audio" / "new take.wav") == "audio/new take.wav");
  CHECK(read(song / "renders" / "Mix v2.wav") == "renders/Mix v2.wav");
}

TEST_CASE("a copy that keeps its audio in its own folder leaves that of a moved original where it is", "[media][copy]") {
  Folders f;
  f.useRoot();
  std::string sampler;
  {
    SamplerDaw original;
    f.makeSong(original);
    write(original.media() / "audio" / "kick.wav", "kick");
    sampler = original.add(original.media() / "audio" / "kick.wav");
    original.run("project.save");
  }
  explorerCopy(f.songs / "Song", f.songs / "Song v2");
  // To another drive: a new folder there, and the old one deleted.
  const fs::path moved = f.temp.path() / "drive" / "Song";
  fs::create_directories(moved.parent_path());
  explorerCopy(f.songs / "Song", moved);
  fs::remove_all(f.songs / "Song");

  const bool detour = GENERATE(false, true);
  INFO("by way of another media root: " << detour);
  {
    SamplerDaw copy;
    copy.open(f.songs / "Song v2");
    if (detour) {
      copy.run("media.set", {{"root", files::toUtf8(f.temp.path() / "second")}});
      copy.run("media.move");
    }
    copy.run("media.set", {{"inProject", true}});
    const auto result = copy.run("media.move");
    CHECK(result["movedFiles"] == 0);
    CHECK(result["kept"].dump().find("vox.wav") != std::string::npos);
    CHECK(read(f.songs / "Song v2" / "audio" / "vox.wav") == "the take");
    CHECK(copy.samplers.file(sampler) == files::toUtf8(f.songs / "Song v2" / "audio" / "kick.wav"));
  }
  fs::remove_all(f.songs / "Song v2");

  SamplerDaw original;
  CHECK_FALSE(original.run("project.open", {{"dir", files::toUtf8(moved)}}).contains("warnings"));
  CHECK(original.plays("audio/vox.wav") == "the take");
  CHECK(read(files::fromUtf8(original.samplers.file(sampler))) == "kick");
}

TEST_CASE("a project saved to another folder does not depend on the first one", "[media][copy]") {
  Folders f;
  const bool withRoot = GENERATE(true, false);
  INFO("media root: " << withRoot);
  if (withRoot) f.useRoot();
  SamplerDaw daw;
  const fs::path song = f.makeSong(daw);
  const fs::path first = daw.media();
  write(first / "audio" / "kick.wav", "kick");
  write(first / "audio" / "solo.wav", "solo");
  const std::string sampler = daw.add(first / "audio" / "kick.wav");
  const std::string library = daw.add(f.temp.path() / "library" / "snare.wav");
  write(f.temp.path() / "library" / "snare.wav", "snare");
  daw.run("project.save");
  daw.session.transact("solo", [](Project& p) { p.tracks[0].clips[0].file = "audio/solo.wav"; });
  daw.session.transact("vox", [](Project& p) { p.tracks[0].clips[0].file = "audio/vox.wav"; });

  daw.run("project.save", {{"dir", files::toUtf8(f.songs / "Song2")}});
  REQUIRE(daw.media() != first);
  CHECK(daw.samplers.file(sampler) == files::toUtf8(daw.media() / "audio" / "kick.wav"));
  CHECK(daw.samplers.file(library) == files::toUtf8(f.temp.path() / "library" / "snare.wav"));
  CHECK(json::parse(read(f.songs / "Song2" / "plugin-state" / (sampler + ".bin")))["file"] == daw.samplers.file(sampler));
  CHECK(daw.run("project.save").contains("missing") == false);

  SECTION("undo goes back to audio that only the first one had") {
    daw.run("project.undo");
    CHECK(daw.plays("audio/solo.wav") == "solo");
    daw.run("project.save");
    CHECK(read(daw.media() / "audio" / "solo.wav") == "solo");
  }
  fs::remove_all(song);
  fs::remove_all(first);
  SamplerDaw later;
  later.open(f.songs / "Song2");
  CHECK(later.plays("audio/vox.wav") == "the take");
  CHECK(read(files::fromUtf8(later.samplers.file(sampler))) == "kick");
}

TEST_CASE("a copy saved without its audio gets it when the drive is back", "[media][copy]") {
  Folders f;
  f.useRoot();
  Daw daw;
  f.makeSong(daw);
  fs::rename(f.root, f.temp.path() / "unplugged");
  const auto saved = daw.run("project.save", {{"dir", files::toUtf8(f.songs / "Song2")}, {"allowMissing", true}});
  CHECK(saved["missing"] == json{"audio/vox.wav"});
  daw.run("project.new");
  fs::rename(f.temp.path() / "unplugged", f.root);
  daw.open(f.songs / "Song2");
  CHECK(daw.plays("audio/vox.wav") == "the take");
  daw.run("project.save");
  CHECK(read(daw.media() / "audio" / "vox.wav") == "the take");
}

TEST_CASE("a save copies only as much audio of another project as does not stop the window", "[media][copy]") {
  Folders f;
  f.useRoot();
  Daw original;
  const fs::path song = f.makeSong(original);
  fs::resize_file(original.media() / "audio" / "vox.wav", Session::kMaxAdoptedAtSave + 1);
  explorerCopy(song, f.songs / "Copy");
  Daw copy;
  copy.open(f.songs / "Copy");
  copy.run("project.save");
  CHECK_FALSE(fs::exists(copy.media() / "audio" / "vox.wav"));
  CHECK(copy.session.resolvePath("audio/vox.wav") == original.media() / "audio" / "vox.wav");  // it plays on
  const auto info = copy.run("media.info");
  CHECK(info["borrowedFiles"] == 1);
  const std::string warnings = info["warnings"].dump();
  CHECK(warnings.find("media.move copies") != std::string::npos);
  CHECK(warnings.find("project.save or") == std::string::npos);
  CHECK(copy.run("media.move")["copiedFiles"] == 1);
  CHECK(fs::file_size(copy.media() / "audio" / "vox.wav") == Session::kMaxAdoptedAtSave + 1);
}

TEST_CASE("a sampler finds its sample again where the project keeps it now", "[media][copy]") {
  Folders f;
  SamplerDaw daw;
  const fs::path song = f.makeSong(daw);
  write(song / "audio" / "kits" / "kick.wav", "kick");
  const std::string sampler = daw.add(song / "audio" / "kits" / "kick.wav");
  daw.run("project.save");
  const fs::path state = song / "plugin-state" / (sampler + ".bin");
  forgetOwnName(state);  // what is written next to it has a test of its own
  const std::string old = read(state);
  daw.run("project.reload");
  daw.run("media.set", {{"root", files::toUtf8(f.root)}});
  daw.run("media.move");
  daw.run("project.save");
  const std::string moved = files::toUtf8(daw.media() / "audio" / "kits" / "kick.wav");
  REQUIRE(daw.samplers.file(sampler) == moved);

  // A version from before, or from a computer where the project is somewhere else.
  const std::string id = idIn(song);
  const std::string from = GENERATE("before the move", "another computer", "a worktree", "an earlier id", "another project folder");
  INFO(from);
  std::string stale = old;
  if (from != "before the move") {
    json content = json::parse(old);
    const std::string folder = from == "another computer" ? "Q:/Media/" + id
                               : from == "a worktree"     ? "Q:/Audio/Media/" + id + "-2"
                               : from == "an earlier id"  ? "Q:/Media/Song-111111"
                                                          : "Q:/Musicas/SONG";
    content["file"] = folder + "/audio/kits/kick.wav";
    stale = content.dump();
  }
  if (from == "an earlier id") {
    const fs::path local = song / kLocalDir / media::kLocalFileName;
    json content = json::parse(read(local));
    content["reads"].push_back("Song-111111");
    write(local, content.dump());
  }
  write(state, stale);
  SECTION("opened") {
    const auto opened = daw.run("project.open", {{"dir", files::toUtf8(song)}});
    CHECK_FALSE(opened.contains("warnings"));
  }
  SECTION("reloaded") { CHECK_FALSE(daw.run("project.reload").contains("warnings")); }
  CHECK(daw.samplers.file(sampler) == moved);
  // Opening is no change: neither on disk nor to be saved.
  CHECK(read(state) == stale);
  CHECK_FALSE(daw.session.isDirty());
  // The next save adds the name, and leaves the path alone: another clone writes the same.
  daw.run("project.save");
  json named = json::parse(stale);
  named["own"] = "audio/kits/kick.wav";
  CHECK(json::parse(read(state)) == named);

  // Nowhere: it is said, and the path is not lost.
  fs::remove(files::fromUtf8(moved));
  write(state, stale);
  const auto opened = daw.run("project.open", {{"dir", files::toUtf8(song)}});
  REQUIRE(opened["warnings"].size() == 1);
  CHECK(opened["warnings"].dump().find("kick.wav") != std::string::npos);
  CHECK(opened["warnings"].dump().find(sampler) != std::string::npos);
  CHECK(daw.samplers.file(sampler) == json::parse(stale)["file"].get<std::string>());
}

TEST_CASE("a sampler knows its sample by the name it has in the project", "[media][copy]") {
  Folders f;
  SamplerDaw daw;
  const fs::path song = f.makeSong(daw);
  write(song / "audio" / "kits" / "kick.wav", "kick");
  const std::string sampler = daw.add(song / "audio" / "kits" / "kick.wav");
  const std::string kit = daw.add({});
  daw.samplers.live[kit]["folder"] = files::toUtf8(song / "audio" / "kits");
  write(f.temp.path() / "library" / "audio" / "snare.wav", "snare");
  const std::string library = daw.add(f.temp.path() / "library" / "audio" / "snare.wav");
  daw.run("project.save");
  CHECK(json::parse(read(daw.stateFile(sampler)))["own"] == "audio/kits/kick.wav");
  CHECK(json::parse(read(daw.stateFile(kit)))["own"] == "audio/kits");
  CHECK_FALSE(json::parse(read(daw.stateFile(library))).contains("own"));  // it is none of the project's
  daw.run("project.new");

  // No name that the path of before could be recognised by.
  const fs::path now = f.songs / files::fromUtf8("Ideia final");
  const auto opened = [&] { return daw.run("project.open", {{"dir", files::toUtf8(now)}}); };
  const auto playsAll = [&] {
    CHECK(daw.samplers.file(sampler) == files::toUtf8(daw.session.directory() / "audio" / "kits" / "kick.wav"));
    CHECK(daw.samplers.live[kit]["folder"] == files::toUtf8(daw.session.directory() / "audio" / "kits"));
    CHECK(daw.samplers.file(library) == files::toUtf8(f.temp.path() / "library" / "audio" / "snare.wav"));
  };
  SECTION("renamed") {
    fs::rename(song, now);
    const std::string state = read(now / "plugin-state" / (sampler + ".bin"));
    CHECK_FALSE(opened().contains("warnings"));
    playsAll();
    CHECK(read(daw.stateFile(sampler)) == state);  // opening writes nothing
    CHECK_FALSE(daw.session.isDirty());
    daw.run("project.save");
    // Nobody changed the sound, so there is nothing in it for Git to merge.
    CHECK(read(daw.stateFile(sampler)) == state);
    // Another song in the old folder has a sample of the same name.
    write(song / "audio" / "kits" / "kick.wav", "another kick");
    daw.open(now);
    playsAll();
    daw.samplers.live[sampler]["gain"] = 0.5;
    daw.run("project.save");
    CHECK(json::parse(read(daw.stateFile(sampler)))["file"] == daw.samplers.file(sampler));
    CHECK(json::parse(read(daw.stateFile(sampler)))["own"] == "audio/kits/kick.wav");
  }
  SECTION("a copy whose original is gone") {
    explorerCopy(song, now);
    fs::remove_all(song);
    CHECK_FALSE(opened().contains("warnings"));
    playsAll();
  }
  SECTION("a clone gets its audio later, and was saved meanwhile") {
    explorerCopy(song, now);
    fs::rename(song, f.temp.path() / "another computer");
    fs::remove_all(now / "audio");
    CHECK(opened()["warnings"].size() == 3);  // the clip and two samplers
    daw.session.transact("edit", [](Project& p) { p.key = "D minor"; });
    daw.run("project.save");
    CHECK(json::parse(read(daw.stateFile(sampler)))["own"] == "audio/kits/kick.wav");
    fs::copy(f.temp.path() / "another computer" / "audio", now / "audio", fs::copy_options::recursive | fs::copy_options::overwrite_existing);
    CHECK_FALSE(daw.run("project.reload").contains("warnings"));
    playsAll();
  }
  SECTION("on a drive that is away, and saved meanwhile") {
    daw.open(song);
    daw.run("media.set", {{"root", files::toUtf8(f.root)}});
    write(daw.media() / "audio" / "hat.wav", "hat");
    const std::string hat = daw.add(daw.media() / "audio" / "hat.wav");
    const fs::path media = daw.media();
    fs::rename(f.root, f.temp.path() / "unplugged");
    daw.run("project.save");
    CHECK(json::parse(read(daw.stateFile(hat)))["own"] == "audio/hat.wav");
    daw.run("project.new");
    // It comes back as another one.
    fs::rename(f.temp.path() / "unplugged", f.temp.path() / "second");
    media::configureRoot(f.temp.path() / "second");
    daw.open(song);
    CHECK(daw.samplers.file(hat) == files::toUtf8(f.temp.path() / "second" / media.filename() / "audio" / "hat.wav"));
  }
  SECTION("a name that leads out of the project is none") {
    fs::rename(song, now);
    write(f.temp.path() / "secret.wav", "secret");
    write(now / "notes" / "private.wav", "private");
    const std::string name = GENERATE("../../secret.wav", "notes/private.wav", "audio/../../../secret.wav", "");
    INFO(name);
    json content = json::parse(read(now / "plugin-state" / (sampler + ".bin")));
    const std::string before = content["file"];
    content["own"] = name;
    write(now / "plugin-state" / (sampler + ".bin"), content.dump());
    CHECK(opened()["warnings"].size() == 1);
    CHECK(daw.samplers.file(sampler) == before);
  }
}

TEST_CASE("a sampler's file is the project's own, whatever path leads there", "[media][copy]") {
  Folders f;
  SamplerDaw daw;
  const fs::path song = f.makeSong(daw);
  REQUIRE(makeJunction(f.temp.path() / "link", f.songs));
  const fs::path linked = f.temp.path() / "link" / "Song";
  const auto open = [&](const fs::path& project) {
    daw.run("project.new");
    daw.samplers.live.clear();
    return daw.run("project.open", {{"dir", files::toUtf8(project)}});
  };

  SECTION("so it is found again after the project folder was renamed") {
    write(song / "audio" / "kick.wav", "kick");
    const std::string sampler = daw.add(linked / "audio" / "kick.wav");
    daw.run("project.save");
    CHECK(json::parse(read(daw.stateFile(sampler)))["own"] == "audio/kick.wav");
    daw.run("project.new");
    fs::rename(song, f.songs / "Final");
    CHECK_FALSE(open(f.songs / "Final").contains("warnings"));
    CHECK(daw.samplers.file(sampler) == files::toUtf8(f.songs / "Final" / "audio" / "kick.wav"));
  }
  SECTION("so an export of that name elsewhere is not played instead") {
    open(linked);
    const std::string bounce = daw.add(linked / "renders" / "Song.wav");
    daw.run("project.save");
    daw.run("media.set", {{"root", files::toUtf8(f.root)}});
    daw.render("a later export");
    open(song);
    CHECK(read(files::fromUtf8(daw.samplers.file(bounce))) == "export of the original");
  }
}

TEST_CASE("a sampler goes on playing the very file that was chosen", "[media][copy]") {
  Folders f;
  SamplerDaw daw;
  const fs::path song = f.makeSong(daw);
  const auto reopened = [&](const fs::path& project) {
    daw.run("project.new");
    daw.samplers.live.clear();
    return daw.run("project.open", {{"dir", files::toUtf8(project)}});
  };
  const auto stateOf = [&](const std::string& slot) { return json::parse(read(daw.stateFile(slot))); };

  SECTION("in the project folder, when the media folder gets one of that name") {
    const std::string bounce = daw.add(song / "renders" / "Song.wav");
    const std::string kit = daw.add({});
    daw.samplers.live[kit]["folder"] = files::toUtf8(song / "audio");
    daw.run("project.save");
    REQUIRE(stateOf(bounce)["own"] == "renders/Song.wav");
    daw.run("media.set", {{"root", files::toUtf8(f.root)}});
    daw.render("a later export");
    write(daw.media() / "audio" / "other.wav", "other");
    reopened(song);
    CHECK(read(daw.samplers.file(bounce)) == "export of the original");
    CHECK(daw.samplers.live[kit]["folder"] == files::toUtf8(song / "audio"));
    // The name is another file by now, so it is not kept.
    daw.run("project.save");
    CHECK_FALSE(stateOf(bounce).contains("own"));
    CHECK_FALSE(stateOf(kit).contains("own"));

    // In a renamed folder it is missed, which is better than another sound.
    daw.run("project.new");
    const fs::path now = f.songs / "Final";
    fs::rename(song, now);
    CHECK(reopened(now).contains("warnings"));
    daw.samplers.live[kit]["folder"] = files::toUtf8(now / "audio");
    daw.samplers.live[bounce]["file"] = files::toUtf8(now / "renders" / "Song.wav");
    daw.run("project.save");
    CHECK_FALSE(reopened(now).contains("warnings"));
    CHECK(daw.samplers.live[kit]["folder"] == files::toUtf8(now / "audio"));
    CHECK(read(daw.samplers.file(bounce)) == "export of the original");
  }
  SECTION("in a copy that replaces a project with others of those names") {
    const fs::path old = f.songs / "Old";
    write(old / "project.json", read(song / "project.json"));
    write(old / "audio" / "kits" / "kick.wav", "old kick");
    write(old / "audio" / "snare.wav", "old snare");
    write(song / "audio" / "kits" / "kick.wav", "kick");
    write(song / "audio" / "snare.wav", "snare");
    const std::string kit = daw.add({});
    daw.samplers.live[kit]["folder"] = files::toUtf8(song / "audio" / "kits");
    const std::string snare = daw.add(song / "audio" / "snare.wav");
    daw.run("project.save");
    const fs::path renamed = f.songs / "Renamed";
    daw.run("project.new");
    fs::rename(song, renamed);
    reopened(renamed);
    daw.run("project.save", {{"dir", files::toUtf8(old)}, {"overwrite", true}});
    CHECK(read(daw.samplers.file(snare)) == "snare");
    reopened(old);
    CHECK(read(daw.samplers.file(snare)) == "snare");
    CHECK(daw.samplers.live[kit]["folder"] == files::toUtf8(renamed / "audio" / "kits"));
  }
  SECTION("of the original, in a copy that has another one of that name") {
    write(song / "audio" / "kick.wav", "kick");
    const std::string sampler = daw.add(song / "audio" / "kick.wav");
    daw.run("project.save");
    const fs::path copy = f.songs / "Song copy";
    explorerCopy(song, copy);
    write(copy / "audio" / "kick.wav", "another kick");
    reopened(copy);
    CHECK(read(daw.samplers.file(sampler)) == "another kick");
    const std::string state = read(daw.stateFile(sampler));
    daw.run("project.save");
    CHECK(read(daw.stateFile(sampler)) == state);
    daw.samplers.live[sampler]["file"] = files::toUtf8(song / "audio" / "kick.wav");
    daw.run("project.save");
    reopened(copy);
    CHECK(read(daw.samplers.file(sampler)) == "kick");
  }
}

TEST_CASE("a version saved in a worktree that is gone has its samples", "[media][copy][version]") {
  Folders f;
  SamplerDaw main;
  const fs::path song = f.makeSong(main);
  const fs::path tree = f.temp.path() / "idea";
  std::optional<Git> git;
  try {
    main.run("version.save", {{"message", "First"}});
    git.emplace(song);
  } catch (const CommandError& e) {
    if (e.code == errc::unsupported) SKIP(e.what());
    throw;
  }
  git->require({"worktree", "add", "--quiet", "-b", "idea", files::toUtf8(tree)});
  std::string sampler, version;
  {
    SamplerDaw idea;
    idea.open(tree);
    write(f.temp.path() / "desktop" / "hat.wav", "hat");
    sampler = idea.add(tree / files::fromUtf8(idea.session.storeAudio(f.temp.path() / "desktop" / "hat.wav")));
    version = idea.run("version.save", {{"message", "Hat"}})["commit"];
  }
  git->require({"merge", "--quiet", "idea"});
  main.run("project.reload");
  main.run("project.save");
  git->require({"worktree", "remove", "--force", files::toUtf8(tree)});
  main.run("version.save", {{"message", "Merged"}});
  CHECK_FALSE(main.run("version.restore", {{"commit", version}}).contains("warning"));
  CHECK(main.samplers.file(sampler).rfind(files::toUtf8(song / "audio" / "hat-"), 0) == 0);
  CHECK(read(files::fromUtf8(main.samplers.file(sampler))) == "hat");
}

TEST_CASE("a sampler whose sample is away does not play another file of that name", "[media][copy]") {
  Folders f;
  f.useRoot();
  SamplerDaw daw;
  const fs::path song = f.makeSong(daw);
  write(daw.media() / "audio" / "kick.wav", "this song's kick");
  const std::string where = GENERATE("another song", "a drive that is not connected", "a library");
  INFO(where);
  const fs::path folder = where == "another song"                      ? f.root / "Song-abcdef"
                          : where == "a drive that is not connected" ? f.temp.path()
                                                                       : f.temp.path() / "library" / "renders" / "drums";
  const fs::path sample = folder / "Audio" / "kick.wav";
  write(sample, "the other kick");
  const std::string sampler = daw.add(sample);
  daw.run("project.save");
  fs::rename(sample, f.temp.path() / "away.wav");

  const json opened = daw.run("project.open", {{"dir", files::toUtf8(song)}});
  CHECK(daw.samplers.file(sampler) == files::toUtf8(sample));
  REQUIRE(opened.contains("warnings"));
  CHECK(opened["warnings"].size() == 1);
  CHECK(opened["warnings"].dump().find(files::toUtf8(sample)) != std::string::npos);
  CHECK(daw.run("project.reload")["warnings"] == opened["warnings"]);
  daw.run("project.save");

  fs::rename(f.temp.path() / "away.wav", sample);
  CHECK_FALSE(daw.run("project.open", {{"dir", files::toUtf8(song)}}).contains("warnings"));
  CHECK(read(files::fromUtf8(daw.samplers.file(sampler))) == "the other kick");
}

TEST_CASE("recordings that are not there are named when a project is opened", "[media][copy][version]") {
  Folders f;
  const bool withRoot = GENERATE(false, true);
  INFO("media root: " << withRoot);
  if (withRoot) f.useRoot();
  Daw daw;
  const fs::path song = f.makeSong(daw);
  for (const char* name : {"solo.wav", "coro.wav"}) {
    write(f.temp.path() / "desktop" / name, name);
    daw.import(f.temp.path() / "desktop" / name);
  }
  daw.session.transact("again", [](Project& p) {
    Clip clip = p.tracks[0].clips[0];
    clip.id = p.allocId(idPrefix::clip);
    clip.start = 8;
    p.tracks[0].clips.push_back(clip);
  });
  std::string version;
  try {
    version = daw.run("version.save", {{"message", "all"}})["commit"];
  } catch (const CommandError& e) {
    if (e.code == errc::unsupported) SKIP(e.what());
    throw;
  }
  CHECK_FALSE(daw.run("project.open", {{"dir", files::toUtf8(song)}}).contains("warnings"));

  // As on another computer after a git clone.
  const fs::path media = daw.media();
  fs::rename(media / "audio", f.temp.path() / "recordings");
  const json opened = daw.run("project.open", {{"dir", files::toUtf8(song)}});
  REQUIRE(opened.contains("warnings"));
  REQUIRE(opened["warnings"].size() == 1);
  const std::string warning = opened["warnings"][0];
  INFO(warning);
  CHECK(warning.find("4 clips") != std::string::npos);
  CHECK(warning.find("audio/coro.wav, audio/solo.wav and 1 more") != std::string::npos);
  CHECK(warning.find(files::toUtf8(media)) != std::string::npos);
  CHECK(warning.find("Copy this song's audio folder there") != std::string::npos);
  CHECK(daw.run("project.reload")["warnings"] == opened["warnings"]);
  daw.session.transact("edit", [](Project& p) { p.key = "D minor"; });
  daw.run("version.save", {{"message", "key"}});
  CHECK(daw.run("version.restore", {{"commit", version}})["warning"] == warning);

  write(media / "audio" / "coro.wav", "coro.wav");
  write(media / "audio" / "vox.wav", "the take");
  const json one = daw.run("project.reload");
  REQUIRE(one["warnings"].size() == 1);
  CHECK(one["warnings"].dump().find("1 clip is silent: audio/solo.wav is not in") != std::string::npos);

  // A file that is none of the song's does not come with its audio folder.
  write(media / "audio" / "solo.wav", "solo.wav");
  const std::string loop = files::toUtf8(f.temp.path() / "usb" / "loop.wav");
  daw.session.transact("loop", [&](Project& p) { p.tracks[0].clips[0].file = loop; });
  daw.run("project.save");
  const json other = daw.run("project.reload");
  REQUIRE(other["warnings"].size() == 1);
  CHECK(other["warnings"][0] == "1 clip is silent: " + loop + " is not there; is the drive connected?");
  write(files::fromUtf8(loop), "loop");

  // Nothing has to be copied when it is only a drive that is missing.
  if (withRoot) {
    fs::rename(f.root, f.temp.path() / "unplugged");
    const json away = daw.run("project.open", {{"dir", files::toUtf8(song)}});
    REQUIRE(away["warnings"].size() == 1);
    CHECK(away["warnings"].dump().find("onnect the drive of " + files::toUtf8(f.root)) != std::string::npos);
  }
}

TEST_CASE("version.restore of a version from before media.move has its samples", "[media][copy][version]") {
  Folders f;
  SamplerDaw daw;
  const fs::path song = f.makeSong(daw);
  write(song / "audio" / "kick.wav", "kick");
  const std::string sampler = daw.add(song / "audio" / "kick.wav");
  std::string first;
  try {
    first = daw.run("version.save", {{"message", "before"}})["commit"];
  } catch (const CommandError& e) {
    if (e.code == errc::unsupported) SKIP(e.what());
    throw;
  }
  daw.run("media.set", {{"root", files::toUtf8(f.root)}});
  daw.run("media.move");
  daw.run("version.save", {{"message", "after"}});
  const auto restored = daw.run("version.restore", {{"commit", first}});
  CHECK_FALSE(restored.contains("warning"));
  CHECK(read(files::fromUtf8(daw.samplers.file(sampler))) == "kick");

  fs::remove(daw.media() / "audio" / "kick.wav");
  daw.session.transact("edit", [](Project& p) { p.key = "D minor"; });
  daw.run("version.save", {{"message", "gone"}});
  const auto silent = daw.run("version.restore", {{"commit", first}});
  REQUIRE(silent.contains("warning"));
  CHECK(silent["warning"].get<std::string>().find("kick.wav") != std::string::npos);
}
