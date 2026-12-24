#include <algorithm>

#include <catch2/matchers/catch_matchers_string.hpp>

#include "core/TestSupport.h"
#include "core/model/ProjectJson.h"
#include "core/model/Validation.h"

// Sidechain sources and extra plugin outputs as project data: the file format, the rules
// a project must keep, and what the track commands do to them.

using namespace maxdaw;
using namespace maxdaw::test;
using Catch::Matchers::ContainsSubstring;

namespace {

// t1 "Kit" [p2] -> output 2 to t3 "Kick"; t4 "Pad" with p5 keyed by t3; p6 on the master
// keyed by t1.
Project makeRoutedProject() {
  Project p;
  const auto addTrack = [&](const std::string& name) {
    Track track;
    track.id = p.allocId(idPrefix::track);
    track.name = name;
    p.tracks.push_back(track);
  };
  const auto slot = [&](const std::string& plugin) {
    PluginSlot s;
    s.id = p.allocId(idPrefix::pluginSlot);
    s.plugin = plugin;
    return s;
  };
  addTrack("Kit");
  p.tracks[0].instrument = slot("builtin:drums");
  addTrack("Kick");
  p.tracks[0].instrument->outputs = {{2, p.tracks[1].id}};
  addTrack("Pad");
  p.tracks[2].fx.push_back(slot("builtin:compressor"));
  p.tracks[2].fx[0].sidechain = p.tracks[1].id;
  p.master.fx.push_back(slot("builtin:compressor"));
  p.master.fx[0].sidechain = p.tracks[0].id;
  return p;
}

std::string problemsOf(const Project& project) {
  std::string all;
  for (const auto& problem : validateProject(project)) all += problem + "\n";
  return all;
}

}  // namespace

TEST_CASE("plugin routes survive the project file, and are only written when there are any", "[model][routing]") {
  const Project project = makeRoutedProject();
  REQUIRE(problemsOf(project).empty());
  const json written = projectToJson(project);
  CHECK(written["tracks"][0]["instrument"]["outputs"] == json::array({{{"output", 2}, {"to", project.tracks[1].id}}}));
  CHECK(written["tracks"][2]["fx"][0]["sidechain"] == project.tracks[1].id);
  CHECK_FALSE(written["tracks"][0]["instrument"].contains("sidechain"));
  CHECK_FALSE(written["tracks"][2]["fx"][0].contains("outputs"));
  CHECK(projectFromJson(written) == project);

  // A project without routes is the file it has always been.
  const std::string plain = projectToJson(makeRichProject()).dump();
  CHECK(plain.find("sidechain") == std::string::npos);
  CHECK(plain.find("outputs") == std::string::npos);

  json withExtra = written;
  withExtra["tracks"][0]["instrument"]["outputs"][0]["note"] = "kept";
  CHECK(json(projectToJson(projectFromJson(withExtra))) == withExtra);
  withExtra["tracks"][2]["fx"][0]["sidechain"] = 3;
  CHECK_THAT(expectError([&] { projectFromJson(withExtra); }).what(), ContainsSubstring("sidechain: expected string"));
}

TEST_CASE("plugin routes must make sense", "[model][routing]") {
  Project p = makeRoutedProject();
  const std::string kit = p.tracks[0].id, kick = p.tracks[1].id, pad = p.tracks[2].id;
  PluginSlot& drums = *p.tracks[0].instrument;
  PluginSlot& duck = p.tracks[2].fx[0];

  SECTION("sidechain sources") {
    duck.sidechain = "t99";
    CHECK_THAT(problemsOf(p), ContainsSubstring("sidechain 't99' is not a track id"));
    duck.sidechain = pad;
    CHECK_THAT(problemsOf(p), ContainsSubstring("cannot be the track the effect is on"));
    duck.sidechain.clear();
    drums.sidechain = pad;
    CHECK_THAT(problemsOf(p), ContainsSubstring("only an effect can have a sidechain source"));
  }
  SECTION("outputs") {
    drums.outputs = {{1, kick}};
    CHECK_THAT(problemsOf(p), ContainsSubstring("output 1: an extra output is numbered 2.."));
    drums.outputs = {{3, kick}, {3, pad}};
    CHECK_THAT(problemsOf(p), ContainsSubstring("output 3: routed twice"));
    drums.outputs = {{3, kit}};
    CHECK_THAT(problemsOf(p), ContainsSubstring("cannot play into the instrument's own track"));
    drums.outputs = {{3, "t99"}};
    CHECK_THAT(problemsOf(p), ContainsSubstring("destination 't99' is not a track id"));
    drums.outputs.clear();
    duck.outputs = {{2, kick}};
    CHECK_THAT(problemsOf(p), ContainsSubstring("only an instrument can route extra outputs"));
  }
  SECTION("several outputs may share a track") {
    drums.outputs = {{2, kick}, {3, kick}};
    CHECK(problemsOf(p).empty());
  }
  SECTION("sources come first in the routing order") {
    std::swap(p.tracks[0], p.tracks[2]);  // Pad, Kick, Kit
    const auto order = routingOrder(p);
    REQUIRE(order.has_value());
    CHECK(*order == std::vector<std::string>{kit, kick, pad});
  }
  SECTION("a sidechain or an output that closes a loop is refused") {
    p.tracks[2].output = kick;  // Pad -> Kick, while Kick keys the pad
    CHECK_THAT(problemsOf(p), ContainsSubstring("form a cycle"));
    p.tracks[2].output = kMasterId;
    p.tracks[1].output = kit;  // Kick -> Kit, whose output 2 plays into Kick
    CHECK_THAT(problemsOf(p), ContainsSubstring("form a cycle"));
  }
}

TEST_CASE("track commands keep plugin routes consistent", "[commands][routing]") {
  CoreFixture f;
  f.session.transact("setup", [](Project& project) { project = makeRoutedProject(); });
  const std::string kit = f.project().tracks[0].id, kick = f.project().tracks[1].id, pad = f.project().tracks[2].id;
  const std::string drums = f.project().tracks[0].instrument->id;
  const std::string duck = f.project().tracks[2].fx[0].id, glue = f.project().master.fx[0].id;

  SECTION("the overview shows them") {
    const std::string text = f.run("project.overview")["text"];
    CHECK_THAT(text, ContainsSubstring("[" + drums + " builtin:drums out 2 -> " + kick + "]"));
    CHECK_THAT(text, ContainsSubstring("fx " + duck + " builtin:compressor sidechain " + kick));
    CHECK_THAT(text, ContainsSubstring("fx " + glue + " builtin:compressor sidechain " + kit));
  }
  SECTION("removing a track removes the routes from and to it") {
    const json removed = f.run("track.remove", {{"id", kick}});
    CHECK(removed["removedSidechains"] == json::array({duck}));
    CHECK(removed["removedOutputs"] == json::array({{{"slot", drums}, {"output", 2}}}));
    CHECK(f.project().tracks[0].instrument->outputs.empty());
    CHECK(f.project().tracks[1].fx[0].sidechain.empty());
    CHECK(f.project().master.fx[0].sidechain == kit);
    CHECK(f.run("track.remove", {{"id", kit}})["removedSidechains"] == json::array({glue}));
    f.session.undo();
    f.session.undo();
    CHECK(f.project().requireTrack(pad).fx[0].sidechain == kick);
    CHECK(f.project().requireTrack(kit).instrument->outputs.size() == 1);
  }
  SECTION("a duplicate is keyed by, and plays into, the same tracks") {
    const std::string copy = f.run("track.duplicate", {{"id", pad}})["id"];
    CHECK(f.project().requireTrack(copy).fx[0].sidechain == kick);
    const std::string kitCopy = f.run("track.duplicate", {{"id", kit}})["id"];
    CHECK(f.project().requireTrack(kitCopy).instrument->outputs == f.project().requireTrack(kit).instrument->outputs);
  }
  SECTION("routing a track into a loop fails and changes nothing") {
    const Project before = f.project();
    CHECK(expectError([&] { f.run("track.set", {{"id", pad}, {"output", kick}}); }).code == errc::invalid);
    CHECK(expectError([&] { f.run("send.add", {{"track", pad}, {"to", kick}}); }).code == errc::invalid);
    CHECK(sameContent(f.project(), before));
  }
}
