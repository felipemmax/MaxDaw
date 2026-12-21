#include <cmath>

#include <catch2/catch_approx.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "TestSupport.h"
#include "core/model/JsonWriter.h"
#include "core/model/ProjectJson.h"
#include "core/model/Validation.h"
#include "core/util/Text.h"

using namespace maxdaw;
using namespace maxdaw::test;
using Catch::Matchers::ContainsSubstring;

TEST_CASE("project JSON round-trips every field", "[model][json]") {
  const Project original = makeRichProject();
  REQUIRE(validateProject(original).empty());

  const std::string text = serializeProject(original);
  const Project loaded = parseProject(text);
  CHECK(loaded == original);
  // And the text is stable: saving what was loaded gives the same bytes.
  CHECK(serializeProject(loaded) == text);
}

TEST_CASE("project.json keeps number arrays on one line", "[model][json]") {
  const std::string text = serializeProject(makeRichProject());
  INFO(text);

  // One note per line, each a single-line array.
  CHECK_THAT(text, ContainsSubstring("\n            [0, 1, 60, 96],\n"));
  CHECK_THAT(text, ContainsSubstring("\n            [1, 0.5, 64, 90],\n"));
  CHECK_THAT(text, ContainsSubstring("\n            [1.5, 0.25, 67, 127]\n"));
  CHECK_THAT(text, ContainsSubstring("[0.5, -8192]"));
  CHECK_THAT(text, ContainsSubstring("\"points\": [\n"));
  CHECK_THAT(text, ContainsSubstring("[0, -6],\n"));
  // Small flat objects stay on one line too; integral doubles print without ".0".
  CHECK_THAT(text, ContainsSubstring("{\"beat\": 16, \"bpm\": 90.5}"));
  CHECK_THAT(text, ContainsSubstring("\"loop\": {\"start\": 4, \"end\": 12, \"enabled\": true}"));
  CHECK_THAT(text, !ContainsSubstring("60,\n"));
  CHECK_THAT(text, !ContainsSubstring("120.0"));
  // Header first, in the documented order.
  CHECK(text.rfind("{\n  \"format\": \"maxdaw-project\",\n  \"version\": 1,\n  \"name\": ", 0) == 0);
  CHECK(text.back() == '\n');
}

TEST_CASE("diffable writer layout rules", "[model][json]") {
  ordered_json value;
  value["scalars"] = {1, 2.5, "x", true, nullptr};
  value["empty"] = ordered_json::array();
  value["rows"] = {{1, 2}, {3, 4}};
  value["flat"] = {{"a", 1}, {"b", "two"}};
  value["nested"] = {{"inner", {{"deep", {1, 2}}}}};
  const std::string text = writeDiffableJson(value);
  CHECK(text == "{\n"
                "  \"scalars\": [1, 2.5, \"x\", true, null],\n"
                "  \"empty\": [],\n"
                "  \"rows\": [\n"
                "    [1, 2],\n"
                "    [3, 4]\n"
                "  ],\n"
                "  \"flat\": {\"a\": 1, \"b\": \"two\"},\n"
                "  \"nested\": {\n"
                "    \"inner\": {\n"
                "      \"deep\": [1, 2]\n"
                "    }\n"
                "  }\n"
                "}");
  CHECK(ordered_json::parse(text) == value);

  // A flat object too wide for the line falls back to one key per line.
  ordered_json wide;
  wide["object"] = {{"first", std::string(60, 'a')}, {"second", std::string(60, 'b')}};
  CHECK_THAT(writeDiffableJson(wide), ContainsSubstring("\"object\": {\n    \"first\""));
}

TEST_CASE("unknown JSON keys survive a round-trip", "[model][json]") {
  const char* text = R"({
    "format": "maxdaw-project", "version": 1, "name": "X",
    "futureFeature": {"a": [1, 2, 3]},
    "master": {"volumeDb": 0, "fx": [], "limiter": true},
    "markers": [{"id": "m1", "beat": 0, "name": "A", "length": 0, "colour": "red"}],
    "tracks": [{
      "id": "t2", "name": "T", "agentNote": "double the chorus",
      "instrument": {"id": "p3", "plugin": "builtin:synth", "oversample": 2},
      "sends": [], "fx": [],
      "automation": [{"id": "a4", "target": "pan", "points": [], "curve": "s"}],
      "clips": [{"id": "c5", "type": "midi", "name": "", "start": 0, "length": 4, "notes": [], "swing": 0.6}]
    }],
    "nextId": 6
  })";
  const Project project = parseProject(text);
  CHECK(project.extra["futureFeature"]["a"] == json::array({1, 2, 3}));
  CHECK(project.master.extra["limiter"] == true);
  CHECK(project.markers[0].extra["colour"] == "red");
  CHECK(project.tracks[0].extra["agentNote"] == "double the chorus");
  CHECK(project.tracks[0].instrument->extra["oversample"] == 2);
  CHECK(project.tracks[0].automation[0].extra["curve"] == "s");
  CHECK(project.tracks[0].clips[0].extra["swing"] == 0.6);

  const Project again = parseProject(serializeProject(project));
  CHECK(again == project);
}

TEST_CASE("missing keys take defaults and nextId is repaired", "[model][json]") {
  const Project project = parseProject(R"({"format": "maxdaw-project", "tracks": [{"id": "t7", "clips": [{"id": "c12", "notes": [[0, 1, 60]]}]}]})");
  CHECK(project.name == "Untitled");
  CHECK(project.sampleRate == 48000);
  REQUIRE(project.tempo.size() == 1);
  CHECK(project.tempo[0].bpm == 120);
  CHECK(project.timeSig[0].num == 4);
  REQUIRE(project.tracks.size() == 1);
  CHECK(project.tracks[0].output == "master");
  CHECK(project.tracks[0].color == defaultTrackColor(0));
  CHECK(project.tracks[0].clips[0].type == ClipType::Midi);
  CHECK(project.tracks[0].clips[0].notes[0].velocity == 100);
  // A hand-edited file need not maintain nextId.
  CHECK(project.nextId == 13);
  CHECK(validateProject(project).empty());
}

TEST_CASE("malformed project JSON is reported with its path", "[model][json]") {
  SECTION("wrong type deep inside") {
    const auto error = expectError([] {
      parseProject(R"({"format": "maxdaw-project", "tracks": [{"id": "t1"}, {"id": "t2", "clips": [{"id": "c3", "start": "soon"}]}]})");
    });
    CHECK(error.code == errc::invalid);
    CHECK_THAT(error.what(), ContainsSubstring("tracks[1].clips[0].start: expected number, got string"));
    CHECK_FALSE(error.hint.empty());
  }
  SECTION("note row of the wrong size") {
    const auto error = expectError([] {
      parseProject(R"({"format": "maxdaw-project", "tracks": [{"id": "t1", "clips": [{"id": "c2", "notes": [[0, 1]]}]}]})");
    });
    CHECK_THAT(error.what(), ContainsSubstring("tracks[0].clips[0].notes[0]"));
  }
  SECTION("an integer too large for its field is an error, not wrapped into a valid one") {
    const std::string bigPitch =
        R"({"format": "maxdaw-project", "tracks": [{"id": "t1", "clips": [{"id": "c2", "notes": [[0, 4, 4294967356, 100]]}]}]})";
    auto error = expectError([&] { parseProject(bigPitch); });
    CHECK(error.code == errc::invalid);
    CHECK_THAT(error.what(), ContainsSubstring("tracks[0].clips[0].notes[0][2]: value 4294967356 is out of range"));
    const std::string bigNumerator = R"({"format": "maxdaw-project", "timeSig": [{"beat": 0, "num": 4294967299, "den": 4}]})";
    error = expectError([&] { parseProject(bigNumerator); });
    CHECK_THAT(error.what(), ContainsSubstring("timeSig[0].num: value 4294967299 is out of range"));
  }
  SECTION("not a project") {
    const std::string notAProject = R"({"hello": 1})";
    CHECK(expectError([&] { parseProject(notAProject); }).code == errc::invalid);
  }
  SECTION("newer format version") {
    const std::string fromTheFuture = R"({"format": "maxdaw-project", "version": 99})";
    CHECK(expectError([&] { parseProject(fromTheFuture); }).code == errc::unsupported);
  }
  SECTION("syntax error") {
    const auto error = expectError([] { parseProject("{ \"format\": "); });
    CHECK(error.code == errc::invalid);
    CHECK_THAT(error.what(), ContainsSubstring("not valid JSON"));
  }
}

TEST_CASE("ids come from one shared counter and are never reused", "[model][ids]") {
  Project project;
  CHECK(project.allocId(idPrefix::track) == "t1");
  CHECK(project.allocId(idPrefix::clip) == "c2");
  CHECK(project.allocId(idPrefix::pluginSlot) == "p3");
  CHECK(project.allocId(idPrefix::send) == "s4");
  CHECK(project.allocId(idPrefix::automation) == "a5");
  CHECK(project.allocId(idPrefix::marker) == "m6");
  CHECK(project.nextId == 7);

  CHECK(isWellFormedId("t12", 't'));
  CHECK_FALSE(isWellFormedId("t", 't'));
  CHECK_FALSE(isWellFormedId("t01", 't'));
  CHECK_FALSE(isWellFormedId("c1", 't'));
  CHECK_FALSE(isWellFormedId("t1x", 't'));
}

TEST_CASE("lookup helpers", "[model][ids]") {
  Project project = makeRichProject();
  const std::string busId = project.tracks[0].id;
  const std::string pianoId = project.tracks[1].id;
  const std::string clipId = project.tracks[1].clips[0].id;

  CHECK(project.findTrack(pianoId) == &project.tracks[1]);
  CHECK(project.findTrack("t999") == nullptr);
  CHECK(project.trackIndex(pianoId) == 1);
  CHECK(project.trackIndex("nope") == -1);

  const auto clip = project.findClip(clipId);
  REQUIRE(clip);
  CHECK(clip.track == &project.tracks[1]);
  CHECK(clip.clip->name == "Verse");
  CHECK_FALSE(project.findClip("c999"));

  const auto instrument = project.findSlot(project.tracks[1].instrument->id);
  REQUIRE(instrument);
  CHECK(instrument.isInstrument);
  CHECK(instrument.track == &project.tracks[1]);
  const auto masterFx = project.findSlot(project.master.fx[0].id);
  REQUIRE(masterFx);
  CHECK(masterFx.track == nullptr);
  CHECK_FALSE(masterFx.isInstrument);
  CHECK(project.findSlot(project.tracks[0].fx[0].id).track == &project.tracks[0]);

  CHECK(&project.requireTrack(busId) == &project.tracks[0]);
  CHECK(project.requireClip(clipId).clip == clip.clip);
  CHECK(project.requireMarker("m1").name == "Intro");

  SECTION("require* explain what would have worked") {
    const auto error = expectError([&] { project.requireTrack("t33"); });
    CHECK(error.code == errc::notFound);
    CHECK_THAT(error.what(), ContainsSubstring("t33"));
    CHECK_THAT(error.hint, ContainsSubstring("Valid track ids: " + busId + ", " + pianoId));

    CHECK_THAT(expectError([&] { project.requireClip("c1"); }).hint, ContainsSubstring("Valid clip ids:"));
    CHECK_THAT(expectError([&] { project.requireSlot("p1"); }).hint, ContainsSubstring("Valid plugin slot ids:"));
    CHECK(expectError([&] { project.requireMarker("m9"); }).code == errc::notFound);

    Project empty;
    CHECK_THAT(expectError([&] { empty.requireTrack("t1"); }).hint, ContainsSubstring("no tracks yet"));
  }

  CHECK(project.lengthBeats() == 24);
  CHECK(project.slotIds().size() == 3);
  CHECK(project.clipIds().size() == 2);
}

TEST_CASE("validation accepts good projects and names what is wrong", "[model][validation]") {
  CHECK(validateProject(Project{}).empty());
  CHECK(validateProject(makeRichProject()).empty());

  const auto problemsOf = [](const std::function<void(Project&)>& breakIt) {
    Project project = makeRichProject();
    breakIt(project);
    return text::join(validateProject(project), "\n");
  };

  CHECK_THAT(problemsOf([](Project& p) { p.tracks[1].id = p.tracks[0].id; }), ContainsSubstring("duplicate id"));
  CHECK_THAT(problemsOf([](Project& p) { p.tracks[1].id = "x5"; }), ContainsSubstring("must be 't<number>'"));
  CHECK_THAT(problemsOf([](Project& p) { p.nextId = 2; }), ContainsSubstring("is not below nextId"));
  CHECK_THAT(problemsOf([](Project& p) { p.tracks[1].pan = 1.5; }), ContainsSubstring("pan 1.5 is outside -1..1"));
  CHECK_THAT(problemsOf([](Project& p) { p.tracks[1].volumeDb = 40; }), ContainsSubstring("volumeDb 40 is outside"));
  CHECK_THAT(problemsOf([](Project& p) { p.tracks[1].color = "blue"; }), ContainsSubstring("#RRGGBB"));
  CHECK_THAT(problemsOf([](Project& p) { p.tracks[1].output = "t99"; }), ContainsSubstring("neither 'master' nor a track id"));
  CHECK_THAT(problemsOf([](Project& p) { p.tracks[1].sends[0].to = "t99"; }), ContainsSubstring("is not a track id"));
  CHECK_THAT(problemsOf([](Project& p) { p.tempo.clear(); }), ContainsSubstring("at least one point"));
  CHECK_THAT(problemsOf([](Project& p) { p.tempo[0].beat = 1; }), ContainsSubstring("first point must be at beat 0"));
  CHECK_THAT(problemsOf([](Project& p) { p.tempo[1].bpm = 5000; }), ContainsSubstring("bpm 5000 is outside"));
  CHECK_THAT(problemsOf([](Project& p) { p.tempo[1].beat = 0; }), ContainsSubstring("strictly increasing"));
  CHECK_THAT(problemsOf([](Project& p) { p.timeSig[1].den = 3; }), ContainsSubstring("power of two"));
  CHECK_THAT(problemsOf([](Project& p) { p.timeSig[1].num = 0; }), ContainsSubstring("num 0 is outside"));
  CHECK_THAT(problemsOf([](Project& p) { p.sampleRate = 10; }), ContainsSubstring("sampleRate"));
  CHECK_THAT(problemsOf([](Project& p) { p.loop.end = 1; }), ContainsSubstring("loop"));
  CHECK_THAT(problemsOf([](Project& p) { p.tracks[1].clips[0].length = 0; }), ContainsSubstring("length must be > 0"));
  CHECK_THAT(problemsOf([](Project& p) { p.tracks[1].clips[0].start = -1; }), ContainsSubstring("start must be >= 0"));
  CHECK_THAT(problemsOf([](Project& p) { p.tracks[1].clips[0].notes[0].pitch = 128; }), ContainsSubstring("1 note(s) out of range"));
  CHECK_THAT(problemsOf([](Project& p) { p.tracks[1].clips[0].notes[1].velocity = 0; }), ContainsSubstring("1 note(s) out of range"));
  CHECK_THAT(problemsOf([](Project& p) { p.tracks[1].clips[0].cc[0].value = 200; }), ContainsSubstring("cc event(s) out of range"));
  CHECK_THAT(problemsOf([](Project& p) { p.tracks[1].clips[0].bend[0].value = 9000; }), ContainsSubstring("bend event(s) out of range"));
  CHECK_THAT(problemsOf([](Project& p) { p.tracks[1].clips[1].file.clear(); }), ContainsSubstring("audio clip has no file"));
  CHECK_THAT(problemsOf([](Project& p) { p.tracks[1].instrument->plugin.clear(); }), ContainsSubstring("plugin is empty"));
  CHECK_THAT(problemsOf([](Project& p) { p.tracks[1].volumeDb = std::nan(""); }), ContainsSubstring("not a finite number"));

  const auto error = expectError([] {
    Project project;
    project.sampleRate = 1;
    requireValidProject(project);
  });
  CHECK(error.code == errc::invalid);
}

TEST_CASE("routing must be acyclic", "[model][validation]") {
  Project project;
  for (int i = 0; i < 3; ++i) {
    Track track;
    track.id = project.allocId(idPrefix::track);
    project.tracks.push_back(track);
  }
  // t1 -> t2 -> t3 -> master
  project.tracks[0].output = "t2";
  project.tracks[1].output = "t3";
  CHECK(validateProject(project).empty());
  const auto order = routingOrder(project);
  REQUIRE(order);
  CHECK(*order == std::vector<std::string>{"t1", "t2", "t3"});

  SECTION("sources come before the buses they feed, whatever the track order") {
    project.tracks[0].output = "master";
    project.tracks[1].output = "master";
    project.tracks[2].output = "t1";  // t3 -> t1
    CHECK(*routingOrder(project) == std::vector<std::string>{"t2", "t3", "t1"});
  }
  SECTION("output cycle") {
    project.tracks[2].output = "t1";
    CHECK_FALSE(routingOrder(project));
    CHECK_THAT(text::join(validateProject(project), "\n"), ContainsSubstring("form a cycle"));
  }
  SECTION("cycle through a send") {
    project.tracks[2].sends.push_back({project.allocId(idPrefix::send), "t1", 0, false, json::object()});
    CHECK_FALSE(routingOrder(project));
  }
  SECTION("self routing") {
    project.tracks[0].output = "t1";
    CHECK_THAT(text::join(validateProject(project), "\n"), ContainsSubstring("output cannot be the track itself"));
  }
}

TEST_CASE("text helpers", "[util]") {
  CHECK(text::formatNumber(4.0) == "4");
  CHECK(text::formatNumber(-6.25) == "-6.25");
  CHECK(text::formatNumber(0.1) == "0.1");
  CHECK(text::formatNumber(-0.0) == "0");
  CHECK(text::formatNumber(1.0 / 3.0, 3) == "0.333");
  CHECK(text::formatNumber(119.99999, 2) == "120");
  CHECK(text::editDistance("kitten", "sitting") == 3);
  CHECK(text::editDistance("Track", "track") == 0);
  CHECK(text::didYouMean("trak.add", {"track.add", "track.set", "project.new"}) == "Did you mean 'track.add'?");
  CHECK(text::didYouMean("volme", {"volumeDb", "pan", "mute"}) == "Did you mean 'volumeDb'?");
  CHECK(text::didYouMean("zzz", {"track.add"}).empty());
  CHECK(text::join({"a", "b", "c"}, ", ") == "a, b, c");
}
