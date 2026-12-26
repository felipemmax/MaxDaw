#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "GraphTestSupport.h"
#include "core/commands/CoreCommands.h"
#include "engine/Engine.h"

using namespace maxdaw;
using namespace maxdaw::graphtest;
using Catch::Approx;

namespace {

struct ImportRig {
  test::TempDir data;
  test::TempDir projectDir;
  test::TempDir elsewhere;
  Session session;
  std::unique_ptr<Engine> engine;
  CommandRegistry registry;
  std::unique_ptr<CommandContext> context;

  ImportRig() {
    _putenv_s("MAXDAW_DATA_DIR", data.utf8().c_str());
    engine = std::make_unique<Engine>(session);
    registerCoreCommands(registry);
    engine->registerCommands(registry);
    context = std::make_unique<CommandContext>(session, registry, engine.get());
  }

  json run(const std::string& name, const json& params = json::object()) { return registry.run(*context, name, params); }
};

}  // namespace

TEST_CASE("audio.import copies the file into the project and sizes the clip from the tempo map", "[audio]") {
  ImportRig rig;
  const auto source = writeSineWav(rig.elsewhere.path() / "loop.wav", 44100, 220, 3.0, 0.5f);

  SECTION("an unsaved project has nowhere to copy to") {
    const CommandError error = test::expectError([&] { rig.run("audio.import", {{"file", files::toUtf8(source)}}); });
    CHECK(error.code == errc::state);
    CHECK(error.hint.find("project.save") != std::string::npos);
    CHECK(rig.session.project().tracks.empty());
  }

  rig.run("project.new", {{"name", "Import"}, {"dir", rig.projectDir.utf8()}});

  SECTION("a new track by default") {
    const json result = rig.run("audio.import", {{"file", files::toUtf8(source)}});
    CHECK(result["newTrack"] == true);
    CHECK(result["file"] == "audio/loop.wav");
    CHECK(result["seconds"] == 3.0);
    CHECK(result["sampleRate"] == 44100.0);
    CHECK(result["channels"] == 2);
    CHECK(result["length"] == 6.0);  // 3 s at 120 bpm
    CHECK(std::filesystem::is_regular_file(rig.projectDir.path() / "audio" / "loop.wav"));

    const Project& project = rig.session.project();
    REQUIRE(project.tracks.size() == 1);
    CHECK(project.tracks[0].name == "loop");
    REQUIRE(project.tracks[0].clips.size() == 1);
    const Clip& clip = project.tracks[0].clips[0];
    CHECK(clip.id == result["clip"].get<std::string>());
    CHECK(clip.type == ClipType::Audio);
    CHECK(clip.file == "audio/loop.wav");
    CHECK(clip.start == 0.0);
    CHECK(clip.length == 6.0);

    // One undo step; the copied file stays (it may be referenced again by redo).
    REQUIRE(rig.session.undo());
    CHECK(rig.session.project().tracks.empty());
  }
  SECTION("onto an existing track, across a tempo change") {
    rig.run("track.add", {{"name", "Drums"}});
    rig.session.transact("tempo", [](Project& project) { project.tempo = {{0, 120}, {4, 60}}; });
    // Starts at beat 2 = 1 s; 1 s at 120 bpm (2 beats) then 2 s at 60 bpm (2 beats).
    const json result = rig.run("audio.import", {{"file", files::toUtf8(source)}, {"track", "t1"}, {"start", 2}, {"name", "Break"}});
    CHECK_FALSE(result.contains("newTrack"));
    CHECK(result["track"] == "t1");
    CHECK(result["length"] == Approx(4.0).margin(1e-6));
    const Clip& clip = rig.session.project().tracks[0].clips[0];
    CHECK(clip.name == "Break");
    CHECK(clip.start == 2.0);
  }
  SECTION("importing the same file again reuses the copy; a different file of that name gets its own") {
    rig.run("audio.import", {{"file", files::toUtf8(source)}});
    const json again = rig.run("audio.import", {{"file", files::toUtf8(source)}});
    CHECK(again["file"] == "audio/loop.wav");

    test::TempDir other;
    const auto different = writeSineWav(other.path() / "loop.wav", 48000, 330, 1.0, 0.5f);
    const json renamed = rig.run("audio.import", {{"file", files::toUtf8(different)}});
    CHECK(renamed["file"] == "audio/loop-2.wav");
    CHECK(renamed["seconds"] == 1.0);
    CHECK(std::filesystem::file_size(rig.projectDir.path() / "audio" / "loop.wav") == std::filesystem::file_size(source));

    // A file that already lives in <project>/audio is used in place.
    const json inPlace = rig.run("audio.import", {{"file", files::toUtf8(rig.projectDir.path() / "audio" / "loop-2.wav")}});
    CHECK(inPlace["file"] == "audio/loop-2.wav");
  }
  SECTION("bad input changes nothing") {
    CHECK(test::expectError([&] { rig.run("audio.import", {{"file", files::toUtf8(rig.elsewhere.path() / "no.wav")}}); }).code ==
          errc::notFound);
    files::writeBytesAtomic(rig.elsewhere.path() / "text.wav", {'n', 'o', 'p', 'e'});
    CHECK(test::expectError([&] { rig.run("audio.import", {{"file", files::toUtf8(rig.elsewhere.path() / "text.wav")}}); }).code ==
          errc::invalid);
    CHECK(test::expectError([&] { rig.run("audio.import", {{"file", files::toUtf8(source)}, {"track", "t7"}}); }).code ==
          errc::notFound);
    CHECK(rig.session.project().tracks.empty());
    CHECK_FALSE(rig.session.canUndo());
  }
}

TEST_CASE("an imported clip is heard on the transport and in a render", "[audio]") {
  ImportRig rig;
  rig.run("project.save", {{"dir", rig.projectDir.utf8()}});
  const auto source = writeSineWav(rig.elsewhere.path() / "tone.wav", 48000, 997, 1.0, 0.5f);
  const json imported = rig.run("audio.import", {{"file", files::toUtf8(source)}, {"start", 1}});
  CHECK(rig.run("transport.status").value("warnings", json::array()).empty());

  const json result = rig.run("render", {{"file", files::toUtf8(rig.elsewhere.path() / "out.wav")}, {"tailSec", 0}});
  CHECK(result["durationSec"] == 1.5);  // beat 0 to beat 3
  CHECK(result["peakDb"] == Approx(-6.0).margin(0.05));
  CHECK(result["silence"]["leadingSec"] == Approx(0.5).margin(0.03));
  CHECK_FALSE(result.contains("warnings"));

  // The file is gone: playback and render say so instead of failing.
  std::filesystem::remove(rig.projectDir.path() / "audio" / "tone.wav");
  rig.run("clip.set", {{"clip", imported["clip"]}, {"gainDb", -3}});  // any edit recompiles the graph
  const json status = rig.run("transport.status");
  REQUIRE(status.contains("warnings"));
  CHECK(status["warnings"][0].get<std::string>().find("tone.wav") != std::string::npos);
  const json silent = rig.run("render", {{"file", files::toUtf8(rig.elsewhere.path() / "out2.wav")}, {"tailSec", 0}});
  CHECK(silent["silent"] == true);
  CHECK(silent.contains("warnings"));
}
