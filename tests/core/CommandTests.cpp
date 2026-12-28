#include <fstream>

#include <catch2/matchers/catch_matchers_string.hpp>

#include "TestSupport.h"
#include "core/Version.h"
#include "core/model/ProjectJson.h"

using namespace maxdaw;
using namespace maxdaw::test;
using Catch::Matchers::ContainsSubstring;

namespace {

// Adds a MIDI clip directly (clip commands are not part of the core slice yet).
void addClip(CoreFixture& f, const std::string& trackId, double start, double length, int notes, const std::string& name = "Clip") {
  f.session.transact("test clip", [&](Project& p) {
    Clip clip;
    clip.id = p.allocId(idPrefix::clip);
    clip.name = name;
    clip.start = start;
    clip.length = length;
    for (int i = 0; i < notes; ++i) clip.notes.push_back({i * 0.5, 0.5, 60 + i, 100});
    p.requireTrack(trackId).clips.push_back(clip);
  });
}

}  // namespace

TEST_CASE("help: index, group listing, full spec", "[commands][help]") {
  CoreFixture f;

  const json index = f.run("help");
  CHECK(index["commands"] == json::array({"batch", "help", "version"}));
  CHECK(index["groups"]["track"] == json::array({"add", "duplicate", "get", "list", "move", "remove", "set"}));
  CHECK(index["groups"]["project"].size() == 11);
  CHECK(index["groups"]["live"] ==
        json::array({"listen", "messages", "reply", "say", "set", "shortcut", "show", "status", "tell"}));
  CHECK(index.contains("hint"));

  const json group = f.run("help", {{"topic", "track"}});
  CHECK(group["commands"].size() == 7);
  CHECK(group["commands"]["track.add"] == f.registry.find("track.add")->summary);
  CHECK(f.run("help", {{"topic", "track."}}) == group);
  CHECK(f.run("help", {{"topic", "project.re"}})["commands"].size() == 2);  // redo, reload

  const json spec = f.run("help", {{"topic", "track.set"}});
  CHECK(spec["name"] == "track.set");
  CHECK(spec["mutates"] == true);
  CHECK(spec["params"]["properties"]["volumeDb"]["type"] == "number");
  CHECK(spec["params"]["required"] == json::array({"id"}));
  CHECK_FALSE(spec["examples"].empty());
  CHECK_FALSE(spec.contains("thread"));
  // "help" is both a command and would be a prefix: the exact command wins.
  CHECK(f.run("help", {{"topic", "help"}})["name"] == "help");

  const auto error = expectError([&] { f.run("help", {{"topic", "trakc"}}); });
  CHECK(error.code == errc::notFound);
  CHECK_THAT(error.hint, ContainsSubstring("Did you mean 'track'?"));
}

TEST_CASE("help --markdown renders the whole reference", "[commands][help]") {
  CoreFixture f;
  const std::string markdown = f.run("help", {{"markdown", true}})["text"].get<std::string>();
  CHECK_THAT(markdown, Catch::Matchers::StartsWith("# MaxDaw commands\n"));
  CHECK_THAT(markdown, ContainsSubstring("\n## track\n"));
  CHECK_THAT(markdown, ContainsSubstring("\n### track.add\n"));
  CHECK_THAT(markdown, ContainsSubstring("| `id` (or `track`) | string | required | Track id, e.g. t1 |"));
  CHECK_THAT(markdown, ContainsSubstring("| `dir` | path |"));
  CHECK_THAT(markdown, ContainsSubstring("| `atomic` | boolean | `true` |"));
  CHECK_THAT(markdown, ContainsSubstring("*(undoable)*"));
  CHECK_THAT(markdown, ContainsSubstring("*(not allowed in batch)*"));
  CHECK_THAT(markdown, ContainsSubstring("maxdaw track.add --name Piano"));
  for (const auto& name : f.registry.names()) CHECK_THAT(markdown, ContainsSubstring("### " + name + "\n"));
  // Same registry, same text: the staleness check of docs/COMMANDS.md depends on it.
  CHECK(f.run("help", {{"markdown", true}})["text"] == markdown);
  CHECK_THAT(f.run("help", {{"markdown", true}, {"topic", "track"}})["text"].get<std::string>(), !ContainsSubstring("### project.new"));
}

TEST_CASE("version", "[commands]") {
  CoreFixture f;
  CHECK(f.run("version") == json{{"version", kVersion}, {"projectFormat", 1}});
}

TEST_CASE("project.new", "[commands][project]") {
  CoreFixture f;
  CHECK(f.run("project.new") == json{{"name", "Untitled"}});
  CHECK(f.run("project.new", {{"name", "Waltz"}, {"bpm", 96}, {"timeSig", "3/4"}, {"key", "A minor"}, {"sampleRate", 44100}}) ==
        json{{"name", "Waltz"}});
  CHECK(f.project().name == "Waltz");
  CHECK(f.project().tempo[0].bpm == 96);
  CHECK(f.project().timeSig[0].num == 3);
  CHECK(f.project().key == "A minor");
  CHECK(f.project().sampleRate == 44100);
  CHECK_FALSE(f.session.isDirty());
  CHECK_FALSE(f.session.canUndo());

  CHECK(expectError([&] { f.run("project.new", {{"timeSig", "four-four"}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("project.new", {{"timeSig", "4/5"}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("project.new", {{"bpm", 5}}); }).code == errc::invalid);
  CHECK(f.project().name == "Waltz");

  SECTION("unsaved changes are protected") {
    f.run("track.add");
    const auto error = expectError([&] { f.run("project.new", {{"name", "Other"}}); });
    CHECK(error.code == errc::state);
    CHECK_THAT(error.hint, ContainsSubstring("discard"));
    CHECK(f.project().tracks.size() == 1);
    CHECK(f.run("project.new", {{"name", "Other"}, {"discard", true}})["name"] == "Other");
    CHECK(f.project().tracks.empty());
  }
  SECTION("with dir the project is saved at once and existing ones are protected") {
    TempDir temp;
    const json result = f.run("project.new", {{"name", "OnDisk"}, {"dir", temp.utf8() + "/song"}});
    CHECK(result["name"] == "OnDisk");
    CHECK_THAT(result["dir"].get<std::string>(), ContainsSubstring("/song"));
    CHECK(std::filesystem::is_regular_file(temp.path() / "song" / "project.json"));

    const auto error = expectError([&] { f.run("project.new", {{"dir", temp.utf8() + "/song"}}); });
    CHECK(error.code == errc::state);
    CHECK_THAT(error.hint, ContainsSubstring("overwrite"));
    CHECK(f.run("project.new", {{"name", "Fresh"}, {"dir", temp.utf8() + "/song"}, {"overwrite", true}})["name"] == "Fresh");
    CHECK(parseProject(files::readText(temp.path() / "song" / "project.json")).name == "Fresh");
  }
  SECTION("a dir that cannot be made leaves the open project in place") {
    TempDir temp;
    f.run("track.add", {{"name", "Refrão"}});
    std::ofstream(temp.path() / "afile.txt") << "not a directory";
    const auto error = expectError(
        [&] { f.run("project.new", {{"name", "Novo"}, {"dir", temp.utf8() + "/afile.txt"}, {"discard", true}}); });
    CHECK(error.code == errc::io);
    CHECK(f.project().name == "Waltz");
    REQUIRE(f.project().tracks.size() == 1);
    CHECK(f.project().tracks[0].name == "Refrão");
    CHECK(f.session.isDirty());
  }
}

TEST_CASE("project.save / open / reload", "[commands][project]") {
  TempDir temp;
  const std::string dir = temp.utf8() + "/demo";
  CoreFixture f;
  f.run("project.new", {{"name", "Demo"}});
  f.run("track.add", {{"name", "Piano"}});

  const auto noDir = expectError([&] { f.run("project.save"); });
  CHECK(noDir.code == errc::state);
  CHECK_THAT(noDir.hint, ContainsSubstring("--dir"));
  CHECK(expectError([&] { f.run("project.reload"); }).code == errc::state);

  const json saved = f.run("project.save", {{"dir", dir}});
  CHECK_THAT(saved["dir"].get<std::string>(), ContainsSubstring("/demo"));
  CHECK_THAT(saved["file"].get<std::string>(), ContainsSubstring("/demo/project.json"));
  CHECK_FALSE(f.session.isDirty());
  f.run("track.add", {{"name", "Bass"}});
  CHECK(f.run("project.save")["dir"] == saved["dir"]);

  SECTION("open in another session") {
    CoreFixture g;
    const json opened = g.run("project.open", {{"dir", dir}});
    CHECK(opened["name"] == "Demo");
    CHECK(opened["tracks"] == 2);
    CHECK(opened["clips"] == 0);
    CHECK(g.project() == f.project());

    g.run("track.add");
    CHECK(expectError([&] { g.run("project.open", {{"dir", dir}}); }).code == errc::state);
    CHECK(g.run("project.open", {{"dir", dir}, {"discard", true}})["tracks"] == 2);
    CHECK(expectError([&] { g.run("project.open", {{"dir", temp.utf8() + "/missing"}}); }).code == errc::notFound);
    CHECK(expectError([&] { g.run("project.open", {{"dir", ""}}); }).code == errc::invalid);
  }
  SECTION("undoing back to the saved state is not 'modified'") {
    CHECK(f.run("project.info")["dirty"] == false);
    f.run("track.add", {{"name", "Extra"}});
    CHECK(f.run("project.info")["dirty"] == true);
    f.run("project.undo");
    CHECK(f.run("project.info")["dirty"] == false);
    CHECK(f.run("project.history")["dirty"] == false);
    CHECK_THAT(f.run("project.overview")["text"].get<std::string>(), ContainsSubstring("| saved\n"));
    // ...so opening something else needs no --discard.
    CHECK_NOTHROW(f.run("project.open", {{"dir", dir}}));
  }
  SECTION("reload picks up hand edits as one undoable step") {
    const auto file = temp.path() / "demo" / "project.json";
    Project edited = parseProject(files::readText(file));
    edited.tracks[0].name = "Grand Piano";
    edited.tracks[0].volumeDb = -9;
    files::writeTextAtomic(file, serializeProject(edited));

    const json result = f.run("project.reload");
    CHECK(result == json{{"changed", true}, {"tracks", 2}, {"clips", 0}});
    CHECK(f.project().tracks[0].name == "Grand Piano");
    CHECK(f.session.undoLabels().front() == "project.reload");
    f.run("project.undo");
    CHECK(f.project().tracks[0].name == "Piano");

    CHECK(f.run("project.reload")["changed"] == true);
    CHECK(f.run("project.reload")["changed"] == false);

    // The model equals the file again, so it is not "modified".
    CHECK(f.run("project.info")["dirty"] == false);

    // An invalid file is refused and nothing changes.
    files::writeTextAtomic(file, R"({"format": "maxdaw-project", "tracks": [{"id": "t1", "pan": 4}]})");
    const Project before = f.project();
    CHECK(expectError([&] { f.run("project.reload"); }).code == errc::invalid);
    CHECK(f.project() == before);
  }
}

TEST_CASE("project.info", "[commands][project]") {
  CoreFixture f;
  f.run("project.new", {{"name", "Info"}, {"bpm", 120}, {"key", "C"}});
  f.run("track.add");
  addClip(f, "t1", 0, 16, 4);
  const json info = f.run("project.info");
  CHECK(info["name"] == "Info");
  CHECK(info["dir"].is_null());
  CHECK(info["dirty"] == true);
  CHECK(info["bpm"] == 120);
  CHECK(info["timeSig"] == "4/4");
  CHECK(info["key"] == "C");
  CHECK(info["tracks"] == 1);
  CHECK(info["clips"] == 1);
  CHECK(info["lengthBeats"] == 16);
  CHECK(info["lengthBars"] == 4);
  CHECK(info["lengthSec"] == 8.0);
  CHECK(info["canUndo"] == true);
  CHECK(info["canRedo"] == false);
}

TEST_CASE("project.overview is a compact outline", "[commands][project]") {
  CoreFixture f;
  CHECK_THAT(f.run("project.overview")["text"].get<std::string>(), ContainsSubstring("(no tracks; add one with track.add)"));

  f.session.newProject(makeRichProject());
  f.session.transact("more", [](Project& p) {
    p.tracks[1].solo = true;
    p.tracks[1].clips[0].start = 4;  // beats 4..20 = bars 2-6 (3/4 from beat 16)
  });
  const std::string text = f.run("project.overview")["text"].get<std::string>();
  INFO(text);

  const std::string expected =
      "\"Rich \"Song\" ção\" | 2 tempo points | 2 time signatures | key D minor | 44100 Hz | "
      "length 24 beats = 7 bars = 13.3 s | never saved\n"
      "tempo: @0=120 @16=90.5\n"
      "timeSig: @0=4/4 @16=3/4\n"
      "loop: 4..12 beats\n"
      "marker m1 \"Intro\" @0 len 16 (bars 1-4)\n"
      "master vol -1 | fx p10 builtin:compressor\n"
      "t2 \"Bus\" [no instrument] vol 0 pan 0 -> master | fx p3 builtin:reverb (bypassed)\n"
      "t4 \"Piano\" [p5 builtin:synth \"Warm Pad\"] vol -6.5 pan 0.25 MUTE SOLO ARM -> t2 | send s6 -> t2 -6 dB pre | "
      "auto a7 volume (2 pts)\n"
      "  c8 midi \"Verse\" @4 len 16 (bars 2-6) 3 notes pitch 60..67 1 cc 2 bend\n"
      "  c9 audio \"Vox\" @16 len 8 (bars 5-7) file audio/vox.wav gain -3\n";
  CHECK(text == expected);
}

TEST_CASE("project.undo / redo / history", "[commands][project]") {
  CoreFixture f;
  CHECK(expectError([&] { f.run("project.undo"); }).code == errc::state);
  CHECK(expectError([&] { f.run("project.redo"); }).code == errc::state);

  f.run("track.add", {{"name", "A"}});
  f.run("track.add", {{"name", "B"}});
  f.run("track.set", {{"id", "t1"}, {"mute", true}});

  const auto step = [](const char* label) { return json{{"label", label}, {"by", "agent"}}; };
  CHECK(f.run("project.history") ==
        json{{"undo", {step("track.set"), step("track.add"), step("track.add")}}, {"redo", json::array()}, {"dirty", true}});
  CHECK(f.run("project.history", {{"limit", 1}})["undo"] == json::array({step("track.set")}));

  CHECK(f.run("project.undo") == json{{"undone", {"track.set"}}, {"canUndo", true}, {"canRedo", true}});
  CHECK_FALSE(f.project().tracks[0].mute);

  // Asking for more steps than exist undoes what there is.
  CHECK(f.run("project.undo", {{"steps", 5}}) == json{{"undone", {"track.add", "track.add"}}, {"canUndo", false}, {"canRedo", true}});
  CHECK(f.project().tracks.empty());

  CHECK(f.run("project.redo", {{"steps", 2}})["redone"] == json::array({"track.add", "track.add"}));
  CHECK(f.project().tracks.size() == 2);
  CHECK(f.run("project.history")["redo"] == json::array({step("track.set")}));
  CHECK(f.run("project.redo")["canRedo"] == false);
  CHECK(f.project().tracks[0].mute);
  CHECK(expectError([&] { f.run("project.undo", {{"steps", 0}}); }).code == errc::invalid);
}

TEST_CASE("track.add", "[commands][track]") {
  CoreFixture f;
  CHECK(f.run("track.add") == json{{"id", "t1"}, {"index", 0}, {"name", "Track 1"}});
  CHECK(f.run("track.add", {{"name", "Piano"}, {"volumeDb", -6}, {"pan", -0.5}, {"mute", true}, {"solo", true}, {"arm", true},
                            {"color", "#ABCDEF"}, {"output", "t1"}}) == json{{"id", "t2"}, {"index", 1}, {"name", "Piano"}});
  const Track& piano = f.project().tracks[1];
  CHECK(piano.volumeDb == -6);
  CHECK(piano.pan == -0.5);
  CHECK(piano.mute);
  CHECK(piano.solo);
  CHECK(piano.arm);
  CHECK(piano.color == "#ABCDEF");
  CHECK(piano.output == "t1");
  CHECK(f.project().tracks[0].color == defaultTrackColor(0));

  CHECK(f.run("track.add", {{"name", "First"}, {"index", 0}})["index"] == 0);
  CHECK(f.project().trackIds() == std::vector<std::string>{"t3", "t1", "t2"});
  CHECK(f.run("track.add", {{"index", 99}})["index"] == 3);  // clamped to the end

  CHECK(expectError([&] { f.run("track.add", {{"pan", 2}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("track.add", {{"color", "red"}}); }).code == errc::invalid);
  const auto error = expectError([&] { f.run("track.add", {{"output", "t42"}}); });
  CHECK(error.code == errc::notFound);
  CHECK_THAT(error.hint, ContainsSubstring("Valid track ids: t3, t1, t2, t4"));
  CHECK(f.project().tracks.size() == 4);
  // Failed adds may burn ids (they are never handed out twice), nothing else.
  CHECK(f.project().nextId >= 5);
  CHECK(f.session.undoLabels().size() == 4);
}

TEST_CASE("track.set", "[commands][track]") {
  CoreFixture f;
  f.run("track.add", {{"name", "A"}});
  f.run("track.add", {{"name", "B"}});

  CHECK(f.run("track.set", {{"id", "t1"}, {"volumeDb", -3.5}, {"mute", true}}) == json{{"id", "t1"}, {"volumeDb", -3.5}, {"mute", true}});
  CHECK(f.run("track.set", {{"id", "t1"}, {"name", "Lead"}, {"pan", 1}, {"solo", true}, {"arm", true}, {"color", "#000000"}, {"output", "t2"}})
            .size() == 7);
  const Track& track = f.project().tracks[0];
  CHECK(track.name == "Lead");
  CHECK(track.volumeDb == -3.5);
  CHECK(track.pan == 1);
  CHECK(track.mute);
  CHECK(track.output == "t2");
  CHECK(f.run("track.set", {{"id", "t1"}, {"output", "master"}, {"mute", false}})["output"] == "master");
  CHECK_FALSE(f.project().tracks[0].mute);

  CHECK(expectError([&] { f.run("track.set", {{"id", "t1"}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("track.set", {{"id", "t5"}, {"mute", true}}); }).code == errc::notFound);
  CHECK(expectError([&] { f.run("track.set", {{"mute", true}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("track.set", {{"id", "t1"}, {"volumeDb", 99}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("track.set", {{"id", "t1"}, {"output", "t1"}}); }).code == errc::invalid);

  // Routing loops are caught by project validation and rolled back.
  f.run("track.set", {{"id", "t1"}, {"output", "t2"}});
  const auto cycle = expectError([&] { f.run("track.set", {{"id", "t2"}, {"output", "t1"}}); });
  CHECK(cycle.code == errc::invalid);
  CHECK_THAT(cycle.what(), ContainsSubstring("cycle"));
  CHECK(f.project().tracks[1].output == "master");
}

TEST_CASE("track.list and track.get", "[commands][track]") {
  CoreFixture f;
  CHECK(f.run("track.list") == json{{"tracks", json::array()}});
  f.session.newProject(makeRichProject());

  const json list = f.run("track.list")["tracks"];
  REQUIRE(list.size() == 2);
  CHECK(list[0] == json{{"id", "t2"}, {"name", "Bus"}, {"volumeDb", 0.0}, {"pan", 0.0}, {"mute", false}, {"solo", false},
                        {"arm", false}, {"output", "master"}, {"fx", 1}, {"clips", 0}, {"instrument", nullptr}});
  CHECK(list[1]["instrument"] == "builtin:synth");
  CHECK(list[1]["clips"] == 2);

  const json summary = f.run("track.get", {{"id", "t4"}});
  CHECK(summary["name"] == "Piano");
  CHECK(summary["instrument"]["preset"] == "Warm Pad");
  CHECK(summary["sends"][0]["to"] == "t2");
  CHECK(summary["clips"][0]["notes"] == 3);  // counts, not data
  CHECK(summary["clips"][0]["cc"] == 1);
  CHECK(summary["clips"][1]["file"] == "audio/vox.wav");

  const json full = f.run("track.get", {{"id", "t4"}, {"events", true}});
  CHECK(full["clips"][0]["notes"] == json::array({{0, 1, 60, 96}, {1, 0.5, 64, 90}, {1.5, 0.25, 67, 127}}));
  CHECK(full["automation"][0]["points"] == json::array({{0, -6}, {16, 0}}));

  CHECK(expectError([&] { f.run("track.get", {{"id", "t1"}}); }).code == errc::notFound);
}

TEST_CASE("track.get and track.set reach the master as 'master'", "[commands][track]") {
  CoreFixture f;
  const json master = f.run("track.get", {{"id", "master"}});
  CHECK(master["id"] == "master");
  CHECK(master["volumeDb"] == 0.0);
  CHECK(master["fx"] == json::array());
  CHECK(f.run("track.set", {{"track", "master"}, {"volumeDb", -2.5}})["volumeDb"] == -2.5);
  CHECK(f.project().master.volumeDb == -2.5);
  CHECK(f.run("track.get", {{"track", "master"}})["volumeDb"] == -2.5);
  // Only the level: the master has no pan, mute or name to change.
  CHECK(expectError([&] { f.run("track.set", {{"id", "master"}, {"mute", true}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("track.set", {{"id", "master"}}); }).code == errc::invalid);
  f.run("project.undo");
  CHECK(f.project().master.volumeDb == 0.0);
}

TEST_CASE("track.move", "[commands][track]") {
  CoreFixture f;
  for (const char* name : {"A", "B", "C", "D"}) f.run("track.add", {{"name", name}});

  CHECK(f.run("track.move", {{"id", "t4"}, {"index", 0}}) == json{{"id", "t4"}, {"index", 0}, {"order", {"t4", "t1", "t2", "t3"}}});
  CHECK(f.run("track.move", {{"id", "t4"}, {"index", 2}})["order"] == json::array({"t1", "t2", "t4", "t3"}));
  CHECK(f.run("track.move", {{"id", "t1"}, {"index", 50}})["index"] == 3);  // clamped
  CHECK(f.project().trackIds() == std::vector<std::string>{"t2", "t4", "t3", "t1"});

  // Moving to where it already is changes nothing and leaves no undo step.
  const auto steps = f.session.undoLabels().size();
  f.run("track.move", {{"id", "t2"}, {"index", 0}});
  CHECK(f.session.undoLabels().size() == steps);

  CHECK(expectError([&] { f.run("track.move", {{"id", "t9"}, {"index", 0}}); }).code == errc::notFound);
  CHECK(expectError([&] { f.run("track.move", {{"id", "t1"}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("track.move", {{"id", "t1"}, {"index", -1}}); }).code == errc::invalid);
}

TEST_CASE("track.remove", "[commands][track]") {
  CoreFixture f;
  f.session.newProject(makeRichProject());  // t4 "Piano" outputs and sends to bus t2
  CHECK(f.run("track.remove", {{"id", "t2"}}) ==
        json{{"removed", "t2"}, {"clips", 0}, {"reroutedToMaster", {"t4"}}, {"removedSends", {"s6"}}});
  REQUIRE(f.project().tracks.size() == 1);
  CHECK(f.project().tracks[0].output == "master");
  CHECK(f.project().tracks[0].sends.empty());

  CHECK(f.run("track.remove", {{"id", "t4"}}) == json{{"removed", "t4"}, {"clips", 2}});
  CHECK(f.project().tracks.empty());
  CHECK(expectError([&] { f.run("track.remove", {{"id", "t4"}}); }).code == errc::notFound);

  f.run("project.undo", {{"steps", 2}});
  CHECK(f.project() == makeRichProject());
}

TEST_CASE("track.duplicate", "[commands][track]") {
  CoreFixture f;
  f.session.newProject(makeRichProject());
  const long long firstNewId = f.project().nextId;

  const json result = f.run("track.duplicate", {{"id", "t4"}});
  CHECK(result["id"] == "t" + std::to_string(firstNewId));
  CHECK(result["index"] == 2);
  CHECK(result["name"] == "Piano copy");
  REQUIRE(result["clips"].size() == 2);

  REQUIRE(f.project().tracks.size() == 3);
  const Track& original = f.project().tracks[1];
  const Track& copy = f.project().tracks[2];
  CHECK(result["id"] == copy.id);
  CHECK(result["clips"][0] == copy.clips[0].id);
  CHECK(copy.clips[0].notes == original.clips[0].notes);
  CHECK(copy.clips[0].id != original.clips[0].id);
  CHECK(copy.instrument->id != original.instrument->id);
  CHECK(copy.instrument->plugin == original.instrument->plugin);
  CHECK(copy.sends[0].id != original.sends[0].id);
  CHECK(copy.sends[0].to == "t2");
  CHECK(copy.automation[0].id != original.automation[0].id);
  CHECK(copy.volumeDb == original.volumeDb);
  CHECK(copy.output == original.output);
  // 1 track + 1 instrument + 1 send + 1 lane + 2 clips
  CHECK(f.project().nextId == firstNewId + 6);

  SECTION("automation of the copy drives the copy's plugins") {
    const std::string instrument = original.instrument->id;
    f.session.transact("setup", [&](Project& p) {
      Track& piano = p.requireTrack("t4");
      piano.fx.push_back({p.allocId(idPrefix::pluginSlot), "builtin:eq", false, "", "", json::object()});
      const std::string fx = piano.fx.back().id;
      piano.automation.push_back({p.allocId(idPrefix::automation), instrument + ":cutoff", {{0, 0.5}}, json::object()});
      piano.automation.push_back({p.allocId(idPrefix::automation), fx + ":band1:gain", {{0, 3}}, json::object()});
      // A slot of ANOTHER track (the bus reverb) is not part of the copy: left alone.
      piano.automation.push_back({p.allocId(idPrefix::automation), p.tracks[0].fx[0].id + ":mix", {{0, 1}}, json::object()});
    });
    const std::string busFx = f.project().tracks[0].fx[0].id;
    const std::string id = f.run("track.duplicate", {{"id", "t4"}})["id"].get<std::string>();
    const Track& source = f.project().requireTrack("t4");
    const Track& twin = f.project().requireTrack(id);
    REQUIRE(twin.automation.size() == 4);
    CHECK(twin.automation[0].target == "volume");
    CHECK(twin.automation[1].target == twin.instrument->id + ":cutoff");
    CHECK(twin.automation[2].target == twin.fx[0].id + ":band1:gain");
    CHECK(twin.automation[3].target == busFx + ":mix");
    CHECK(twin.instrument->id != source.instrument->id);
    CHECK(twin.fx[0].id != source.fx[0].id);
    CHECK(source.automation[1].target == source.instrument->id + ":cutoff");  // the original is untouched
  }

  CHECK(f.run("track.duplicate", {{"id", "t2"}, {"name", "Bus B"}})["index"] == 1);
  CHECK(f.project().tracks[1].name == "Bus B");
  CHECK(expectError([&] { f.run("track.duplicate", {{"id", "t99"}}); }).code == errc::notFound);
}
