#include "TestSupport.h"
#include "core/model/ProjectJson.h"
#include "core/rpc/InstanceDiscovery.h"
#include "core/session/MediaFolder.h"
#include "core/session/ProjectFolder.h"

using namespace maxdaw;
using namespace maxdaw::test;

namespace {

// A project with one audio clip on "audio/vox.wav".
Project audioProject() {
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
  return project;
}

}  // namespace

TEST_CASE("media ids are readable, stable and safe folder names", "[media]") {
  const auto dir = files::fromUtf8("D:/Músicas/Coração: 1");
  const std::string id = media::idForDirectory(dir);
  CHECK(id == media::idForDirectory(dir));
  CHECK(id.rfind("Coração_ 1-", 0) == 0);
  CHECK(media::isValidId(id));
  CHECK(media::idForDirectory(files::fromUtf8("D:/a/Song")) != media::idForDirectory(files::fromUtf8("D:/b/Song")));
  CHECK(media::idForDirectory(files::fromUtf8("D:/a/Song")) == media::idForDirectory(files::fromUtf8("d:/A/song")).replace(0, 4, "Song"));
  for (const char* bad : {"", "..", "../x", "a/b", "a\\b", "C:", ".hidden", "x "}) CHECK_FALSE(media::isValidId(bad));

  // A project.json from somewhere else cannot point outside the media root.
  Project project = audioProject();
  project.media = "ok-123456";
  CHECK(parseProject(serializeProject(project)).media == "ok-123456");
  project.media = "../../Windows";
  CHECK(parseProject(serializeProject(project)).media.empty());
}

TEST_CASE("audio is found in the media folder first, then in the project folder", "[media]") {
  TempDir temp;
  const auto project = temp.path() / "project";
  const auto mediaDir = temp.path() / "media" / "song-1";
  files::createDirectories(project / "audio");
  files::createDirectories(mediaDir / "audio");
  const auto resolved = [&] { return media::resolve(project, mediaDir, "audio/vox.wav"); };

  CHECK(resolved() == mediaDir / "audio" / "vox.wav");  // nowhere yet: where it belongs
  files::writeTextAtomic(project / "audio" / "vox.wav", "old");
  CHECK(resolved() == project / "audio" / "vox.wav");
  files::writeTextAtomic(mediaDir / "audio" / "vox.wav", "new");
  CHECK(resolved() == mediaDir / "audio" / "vox.wav");
  CHECK(media::resolve(project, project, "audio/vox.wav") == project / "audio" / "vox.wav");
  const auto absolute = temp.path() / "elsewhere.wav";
  CHECK(media::resolve(project, mediaDir, files::toUtf8(absolute)) == absolute);

  CHECK_NOTHROW(media::requireAvailable(temp.path() / "media" / "not-yet"));
  const auto error = expectError([&] { media::requireAvailable(temp.path() / "gone" / "song-1"); });
  CHECK(error.code == errc::io);
  CHECK_FALSE(error.hint.empty());
}

TEST_CASE("with a media root the project folder holds no audio", "[media][session]") {
  TempDir temp;
  const auto root = temp.path() / "media";
  files::createDirectories(root);
  const auto dir = temp.path() / "Song";

  Session session;
  session.setMediaRootSource([&] { return root; });
  CHECK(session.mediaDirectory().empty());
  session.newProject(audioProject(), dir);
  CHECK_FALSE(std::filesystem::exists(dir / "audio"));
  CHECK_FALSE(std::filesystem::exists(dir / "renders"));
  const std::string id = session.project().media;
  CHECK(id.rfind("Song-", 0) == 0);
  CHECK(session.mediaDirectory() == root / files::fromUtf8(id));

  SECTION("undo and reload keep the folder") {
    session.transact("rename", [](Project& p) { p.name = "Other"; });
    session.undo();
    CHECK(session.project().media == id);
    CHECK_FALSE(session.reloadFromDisk());
    CHECK(session.project().media == id);
  }
  SECTION("a moved project folder keeps its media") {
    const auto moved = temp.path() / "Moved";
    std::filesystem::rename(dir, moved);
    Session other;
    other.setMediaRootSource([&] { return root; });
    other.load(moved);
    CHECK(other.mediaDirectory() == root / files::fromUtf8(id));
  }
  SECTION("a copy gets a media folder of its own, with the audio it uses") {
    files::createDirectories(session.mediaDirectory() / "audio");
    files::writeTextAtomic(session.mediaDirectory() / "audio" / "vox.wav", "RIFFdata");
    session.save(temp.path() / "Copy");
    CHECK(session.project().media != id);
    CHECK(files::readText(session.mediaDirectory() / "audio" / "vox.wav") == "RIFFdata");
    CHECK_FALSE(std::filesystem::exists(temp.path() / "Copy" / "audio"));
    CHECK(files::readText(root / files::fromUtf8(id) / "audio" / "vox.wav") == "RIFFdata");
  }
  SECTION("saving works while the drive is away") {
    std::filesystem::remove_all(root);
    session.transact("rename", [](Project& p) { p.name = "Other"; });
    CHECK_NOTHROW(session.save());
    CHECK_FALSE(std::filesystem::exists(root));
  }
}

TEST_CASE("a project saved before the media root was set keeps its audio and its file", "[media][session]") {
  TempDir temp;
  const auto dir = temp.path() / "Song";
  std::filesystem::path root;  // none yet
  Session session;
  session.setMediaRootSource([&] { return root; });
  session.newProject(audioProject(), dir);
  files::writeTextAtomic(dir / "audio" / "vox.wav", "RIFFdata");
  const std::string id = session.project().media;  // for the day there is one
  CHECK(media::isValidId(id));
  CHECK(session.mediaDirectory() == session.directory());

  root = temp.path() / "media";
  files::createDirectories(root);
  struct Counter : Session::Listener {
    std::vector<std::string> clips;
    void projectChanged(const ChangeSet& changes, const Project&) override { clips = changes.clips; }
  } counter;
  session.addListener(&counter);
  session.mediaMoved();
  session.removeListener(&counter);
  CHECK(counter.clips == std::vector<std::string>{"c2"});
  CHECK_FALSE(session.isDirty());
  CHECK(session.mediaDirectory() == root / files::fromUtf8(id));
  CHECK(session.resolvePath("audio/vox.wav") == session.directory() / "audio" / "vox.wav");
}

TEST_CASE("saving makes the project folder ready for Git, once", "[project-folder]") {
  TempDir temp;
  Session session;
  session.newProject(audioProject(), temp.path() / "Song");
  const auto dir = session.directory();
  const std::string ignore = files::readText(dir / ".gitignore");
  for (const char* line : {"/audio/\n", "/renders/\n", "*.wav\n", "/Open in MaxDaw.exe\n", "/.maxdaw/\n"})
    CHECK(ignore.find(line) != std::string::npos);
  CHECK(files::readText(dir / ".gitattributes").find("project.json text eol=lf\n") != std::string::npos);

  // The user's own version is left alone, and nothing is rewritten without need.
  files::writeTextAtomic(dir / ".gitignore", "mine\n");
  const PreparedFolder again = prepareProjectFolder(dir);
  CHECK(again.written.empty());
  CHECK(again.problems.empty());
  CHECK(files::readText(dir / ".gitignore") == "mine\n");
}

TEST_CASE("a host's open project can be read without asking it", "[discovery]") {
  TempDir temp;
  const auto instances = temp.path() / "instances";
  const auto song = temp.path() / "Canção";
  files::createDirectories(song);
  InstanceInfo info;
  info.name = "ana";
  info.pid = currentProcessId();
  info.startedAt = processStartTime(info.pid);
  info.port = 1;
  writeInstanceFile(info, instances);
  CHECK(instancesWithProject(song, instances).empty());

  REQUIRE(writeInstanceProject("ana", song, "Canção", instances));
  CHECK(readInstanceProject("ana", instances).name == "Canção");
  REQUIRE(instancesWithProject(song / "." / "", instances).size() == 1);
  CHECK(instancesWithProject(song, instances).front().name == "ana");
  CHECK(instancesWithProject(temp.path(), instances).empty());

  CHECK(writeInstanceProject("ana", {}, "", instances));  // a new project, never saved
  CHECK(readInstanceProject("ana", instances).directory.empty());
  CHECK(readInstanceProject("ana", instances).pid == currentProcessId());
}
