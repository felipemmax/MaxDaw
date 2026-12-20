#include <catch2/matchers/catch_matchers_string.hpp>

#include "TestSupport.h"

using namespace maxdaw;
using namespace maxdaw::test;
using Catch::Matchers::ContainsSubstring;

namespace {

std::string addTrack(CoreFixture& f, const std::string& name) {
  return f.run("track.add", {{"name", name}})["id"].get<std::string>();
}

json points(std::initializer_list<std::pair<double, double>> list) {
  json out = json::array();
  for (const auto& [beat, value] : list) out.push_back(json::array({beat, value}));
  return out;
}

}  // namespace

TEST_CASE("send.add / set / remove / list", "[commands][routing]") {
  CoreFixture f;
  const std::string piano = addTrack(f, "Piano");
  const std::string reverb = addTrack(f, "Reverb");
  const std::string delay = addTrack(f, "Delay");

  const json added = f.run("send.add", {{"track", piano}, {"to", reverb}, {"gainDb", -12}});
  const std::string s1 = added["id"];
  CHECK(added == json{{"id", s1}, {"track", piano}, {"to", reverb}, {"gainDb", -12.0}, {"pre", false}});
  CHECK(f.project().requireTrack(piano).sends.size() == 1);
  const std::string s2 = f.run("send.add", {{"track", piano}, {"to", delay}, {"pre", true}})["id"];
  CHECK(f.project().requireTrack(piano).sends[1] == Send{s2, delay, 0, true, json::object()});

  CHECK(f.run("send.set", {{"send", s1}, {"gainDb", -6}, {"pre", true}}) ==
        json{{"id", s1}, {"track", piano}, {"to", reverb}, {"gainDb", -6.0}, {"pre", true}});
  CHECK(f.run("send.set", {{"send", s1}, {"to", delay}})["to"] == delay);

  CHECK(f.run("send.list")["sends"].size() == 2);
  CHECK(f.run("send.list", {{"track", reverb}})["sends"].empty());
  CHECK(f.run("send.list", {{"track", piano}})["sends"][1]["id"] == s2);

  // Feedback loops are refused, with the reason.
  f.run("send.add", {{"track", reverb}, {"to", delay}});
  auto error = expectError([&] { f.run("send.add", {{"track", delay}, {"to", reverb}}); });
  CHECK(error.code == errc::invalid);
  CHECK_THAT(error.what(), ContainsSubstring("feedback loop"));
  CHECK(f.project().requireTrack(delay).sends.empty());
  f.run("track.set", {{"id", reverb}, {"output", piano}});
  error = expectError([&] { f.run("send.set", {{"send", s1}, {"to", reverb}, {"gainDb", -3}}); });
  CHECK_THAT(error.what(), ContainsSubstring("feedback loop"));
  CHECK(f.project().requireTrack(piano).sends[0].gainDb == -6);  // rolled back as a whole
  CHECK(f.project().requireTrack(piano).sends[0].to == delay);

  error = expectError([&] { f.run("send.add", {{"track", piano}, {"to", piano}}); });
  CHECK_THAT(error.what(), ContainsSubstring("cannot send to itself"));
  CHECK(expectError([&] { f.run("send.add", {{"track", piano}, {"to", "t99"}}); }).code == errc::notFound);
  CHECK(expectError([&] { f.run("send.add", {{"track", "t99"}, {"to", piano}}); }).code == errc::notFound);
  CHECK(expectError([&] { f.run("send.add", {{"track", piano}, {"to", reverb}, {"gainDb", 60}}); }).code == errc::invalid);
  CHECK_THAT(expectError([&] { f.run("send.set", {{"send", s1}}); }).what(), ContainsSubstring("nothing to change"));
  error = expectError([&] { f.run("send.set", {{"send", "s99"}, {"pre", true}}); });
  CHECK(error.code == errc::notFound);
  CHECK_THAT(error.hint, ContainsSubstring(s1));

  CHECK(f.run("send.remove", {{"send", s1}}) == json{{"removed", s1}, {"track", piano}});
  CHECK(f.project().requireTrack(piano).sends.size() == 1);
  CHECK(expectError([&] { f.run("send.remove", {{"send", s1}}); }).code == errc::notFound);
  CHECK(f.session.undo());
  CHECK(f.project().requireTrack(piano).sends.size() == 2);
}

TEST_CASE("automation.set / add / clear / list", "[commands][automation]") {
  CoreFixture f;
  const std::string t1 = addTrack(f, "Piano");

  json result = f.run("automation.set", {{"track", t1}, {"target", "volume"}, {"points", points({{8, 0}, {0, -60}})}});
  const std::string a1 = result["id"];
  CHECK(result == json{{"id", a1}, {"track", t1}, {"target", "volume"}, {"points", 2}});
  // Looked up again on every use: the session may replace the project object.
  const auto lanes = [&]() -> const std::vector<AutomationLane>& { return f.project().requireTrack(t1).automation; };
  CHECK(lanes()[0].points == std::vector<AutomationPoint>{{0, -60}, {8, 0}});  // sorted by beat

  // add merges into the same lane; a point at the same beat is replaced.
  result = f.run("automation.add", {{"track", t1}, {"target", "volume"}, {"points", points({{8, -3}, {4, -20}})}});
  CHECK(result["id"] == a1);
  CHECK(result["points"] == 3);
  CHECK(lanes()[0].points == std::vector<AutomationPoint>{{0, -60}, {4, -20}, {8, -3}});
  // set replaces the lane and keeps its id.
  result = f.run("automation.set", {{"track", t1}, {"target", "volume"}, {"points", points({{0, -6}})}});
  CHECK(result["id"] == a1);
  CHECK(lanes()[0].points == std::vector<AutomationPoint>{{0, -6}});
  // add creates a lane that does not exist yet.
  const std::string a2 = f.run("automation.add", {{"track", t1}, {"target", "pan"}, {"points", points({{0, -1}, {16, 1}})}})["id"];
  CHECK(a2 != a1);

  // A plugin parameter of a slot on the track.
  std::string slot;
  f.session.transact("fx", [&](Project& p) {
    slot = p.allocId(idPrefix::pluginSlot);
    p.requireTrack(t1).fx.push_back({slot, "builtin:eq", false, "", "", json::object()});
  });
  CHECK(f.run("automation.set", {{"track", t1}, {"target", slot + ":gain"}, {"points", points({{0, 0.25}, {8, 1}})}})["points"] == 2);

  const json list = f.run("automation.list", {{"track", t1}});
  REQUIRE(list["lanes"].size() == 3);
  CHECK(list["lanes"][0] == json{{"id", a1}, {"target", "volume"}, {"points", points({{0, -6}})}});
  CHECK(list["lanes"][1]["target"] == "pan");
  CHECK(list["lanes"][2]["target"] == slot + ":gain");

  // Values are checked against the target.
  auto error = expectError([&] { f.run("automation.set", {{"track", t1}, {"target", "pan"}, {"points", points({{0, 2}})}}); });
  CHECK(error.code == errc::invalid);
  CHECK_THAT(error.hint, ContainsSubstring("-1..1"));
  CHECK(expectError([&] { f.run("automation.set", {{"track", t1}, {"target", "volume"}, {"points", points({{0, 30}})}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("automation.add", {{"track", t1}, {"target", slot + ":gain"}, {"points", points({{0, 1.5}})}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("automation.set", {{"track", t1}, {"target", "volume"}, {"points", points({{-1, 0}})}}); }).code == errc::invalid);
  error = expectError([&] { f.run("automation.set", {{"track", t1}, {"target", "reverb"}, {"points", points({{0, 0}})}}); });
  CHECK_THAT(error.what(), ContainsSubstring("unknown automation target 'reverb'"));
  CHECK_THAT(error.hint, ContainsSubstring(slot));
  CHECK(expectError([&] { f.run("automation.set", {{"track", t1}, {"target", "p99:gain"}, {"points", points({{0, 0}})}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("automation.set", {{"track", t1}, {"target", slot + ":"}, {"points", points({{0, 0}})}}); }).code == errc::invalid);
  error = expectError([&] { f.run("automation.set", {{"track", t1}, {"target", "pan"}, {"points", json::array({json::array({0})})}}); });
  CHECK_THAT(error.what(), ContainsSubstring("points[0] must be [beat, value]"));
  CHECK(expectError([&] { f.run("automation.add", {{"track", t1}, {"target", "pan"}, {"points", json::array()}}); }).code == errc::invalid);
  CHECK(lanes().size() == 3);

  // clear one target, then all.
  CHECK(f.run("automation.clear", {{"track", t1}, {"target", "pan"}}) == json{{"track", t1}, {"removed", json::array({a2})}});
  error = expectError([&] { f.run("automation.clear", {{"track", t1}, {"target", "pan"}}); });
  CHECK(error.code == errc::notFound);
  CHECK_THAT(error.hint, ContainsSubstring("volume"));
  CHECK(f.run("automation.clear", {{"track", t1}})["removed"].size() == 2);
  CHECK(lanes().empty());
  CHECK(f.run("automation.list", {{"track", t1}})["lanes"].empty());
  CHECK(f.session.undo());
  CHECK(f.project().requireTrack(t1).automation.size() == 2);
  // An empty set is a lane without points (the fader takes over again).
  CHECK(f.run("automation.set", {{"track", t1}, {"target", "volume"}, {"points", json::array()}})["points"] == 0);
}
