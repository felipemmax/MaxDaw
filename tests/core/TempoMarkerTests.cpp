#include <catch2/matchers/catch_matchers_string.hpp>

#include "TestSupport.h"
#include "core/model/TempoMap.h"

using namespace maxdaw;
using namespace maxdaw::test;
using Catch::Matchers::ContainsSubstring;

TEST_CASE("tempo.set / remove / list", "[commands][tempo]") {
  CoreFixture f;
  CHECK(f.run("tempo.set", {{"bpm", 96}}) == json{{"beat", 0.0}, {"bpm", 96.0}, {"points", 1}});
  CHECK(f.project().tempo == std::vector<TempoPoint>{{0, 96}});

  f.run("tempo.set", {{"bpm", 140}, {"beat", 64}});
  f.run("tempo.set", {{"bpm", 120}, {"beat", 32}});  // inserted in order
  CHECK(f.project().tempo == std::vector<TempoPoint>{{0, 96}, {32, 120}, {64, 140}});
  f.run("tempo.set", {{"bpm", 100}, {"beat", 32}});  // same beat: replaced
  CHECK(f.project().tempo[1].bpm == 100);
  CHECK(f.project().tempo.size() == 3);

  const json list = f.run("tempo.list");
  REQUIRE(list["tempo"].size() == 3);
  CHECK(list["tempo"][0] == json{{"beat", 0.0}, {"bpm", 96.0}, {"bar", 1}, {"seconds", 0.0}});
  CHECK(list["tempo"][1] == json{{"beat", 32.0}, {"bpm", 100.0}, {"bar", 9}, {"seconds", 20.0}});

  CHECK(f.run("tempo.remove", {{"beat", 32}}) == json{{"removed", 32.0}, {"points", 2}});
  auto error = expectError([&] { f.run("tempo.remove", {{"beat", 0}}); });
  CHECK(error.code == errc::invalid);
  CHECK_THAT(error.hint, ContainsSubstring("tempo.set"));
  error = expectError([&] { f.run("tempo.remove", {{"beat", 5}}); });
  CHECK(error.code == errc::notFound);
  CHECK_THAT(error.hint, ContainsSubstring("0, 64"));
  CHECK(expectError([&] { f.run("tempo.set", {{"bpm", 5}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("tempo.set", {{"bpm", 1000}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("tempo.set", {{"bpm", 120}, {"beat", -1}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("tempo.set", json::object()); }).code == errc::invalid);

  CHECK(f.session.undo());  // the removal
  CHECK(f.project().tempo.size() == 3);
}

TEST_CASE("timesig.set / remove / list", "[commands][tempo]") {
  CoreFixture f;
  CHECK(f.run("timesig.set", {{"num", 3}, {"den", 4}}) == json{{"bar", 1}, {"beat", 0.0}, {"num", 3}, {"den", 4}, {"points", 1}});
  CHECK(f.project().timeSig == std::vector<TimeSigPoint>{{0, 3, 4}});

  // Bar 5 of a 3/4 piece starts at beat 12.
  CHECK(f.run("timesig.set", {{"num", 6}, {"den", 8}, {"bar", 5}})["beat"] == 12.0);
  CHECK(f.run("timesig.set", {{"num", 4}, {"den", 4}, {"bar", 3}})["beat"] == 6.0);
  CHECK(f.project().timeSig == std::vector<TimeSigPoint>{{0, 3, 4}, {6, 4, 4}, {12, 6, 8}});
  f.run("timesig.set", {{"num", 5}, {"den", 4}, {"bar", 3}});  // replaced in place
  CHECK(f.project().timeSig[1] == TimeSigPoint{6, 5, 4});

  const json list = f.run("timesig.list");
  REQUIRE(list["timeSig"].size() == 3);
  CHECK(list["timeSig"][1] == json{{"bar", 3}, {"beat", 6.0}, {"num", 5}, {"den", 4}});

  CHECK(f.run("timesig.remove", {{"bar", 3}}) == json{{"removed", 3}, {"points", 2}});
  auto error = expectError([&] { f.run("timesig.remove", {{"bar", 1}}); });
  CHECK_THAT(error.hint, ContainsSubstring("timesig.set"));
  error = expectError([&] { f.run("timesig.remove", {{"bar", 2}}); });
  CHECK(error.code == errc::notFound);
  error = expectError([&] { f.run("timesig.set", {{"num", 4}, {"den", 5}}); });
  CHECK_THAT(error.hint, ContainsSubstring("1, 2, 4, 8"));
  CHECK(expectError([&] { f.run("timesig.set", {{"num", 0}, {"den", 4}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("timesig.set", {{"num", 4}, {"den", 4}, {"bar", 0}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("timesig.set", {{"num", 4}}); }).code == errc::invalid);
  // A bar past 2^32 is refused, not wrapped onto bar 1 (the whole song's meter).
  error = expectError([&] { f.run("timesig.set", {{"num", 3}, {"den", 4}, {"bar", 4294967297LL}}); });
  CHECK_THAT(error.what(), ContainsSubstring("must be <= 100000"));
  CHECK(expectError([&] { f.run("timesig.remove", {{"bar", 4294967298LL}}); }).code == errc::invalid);
  CHECK(f.project().timeSig.front() == TimeSigPoint{0, 3, 4});
}

TEST_CASE("marker.* and loop.set", "[commands][marker]") {
  CoreFixture f;
  const json verse = f.run("marker.add", {{"beat", 16}, {"name", "Verse"}});
  const std::string m1 = verse["id"];
  CHECK(verse == json{{"id", m1}, {"beat", 16.0}, {"name", "Verse"}, {"bar", 5}});
  const json intro = f.run("marker.add", {{"beat", 0}, {"name", "Intro"}, {"length", 16}});
  const std::string m2 = intro["id"];
  CHECK(intro["length"] == 16.0);

  json list = f.run("marker.list");
  REQUIRE(list["markers"].size() == 2);
  CHECK(list["markers"][0]["name"] == "Intro");  // timeline order, not creation order
  CHECK(list["markers"][1]["id"] == m1);

  CHECK(f.run("marker.set", {{"marker", m2}, {"beat", 32}, {"name", "Chorus"}, {"length", 0}}) ==
        json{{"id", m2}, {"beat", 32.0}, {"name", "Chorus"}, {"bar", 9}});
  CHECK(f.run("marker.list")["markers"][1]["name"] == "Chorus");
  CHECK_THAT(expectError([&] { f.run("marker.set", {{"marker", m2}}); }).what(), ContainsSubstring("nothing to change"));

  CHECK(f.run("marker.remove", {{"marker", m1}}) == json{{"removed", m1}});
  CHECK(f.project().markers.size() == 1);
  CHECK(expectError([&] { f.run("marker.remove", {{"marker", m1}}); }).code == errc::notFound);
  CHECK(expectError([&] { f.run("marker.add", {{"beat", -1}, {"name", "x"}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("marker.add", {{"beat", 1}}); }).code == errc::invalid);
  CHECK(f.session.undo());
  CHECK(f.project().markers.size() == 2);

  CHECK(f.run("loop.set", {{"start", 4}, {"end", 12}, {"enabled", true}}) == json{{"start", 4.0}, {"end", 12.0}, {"enabled", true}});
  CHECK(f.project().loop == LoopRegion{4, 12, true});
  CHECK(f.run("loop.set", {{"enabled", false}})["start"] == 4.0);
  CHECK_FALSE(f.project().loop.enabled);
  CHECK(f.run("loop.set", {{"end", 20}})["end"] == 20.0);
  auto error = expectError([&] { f.run("loop.set", {{"start", 30}}); });
  CHECK_THAT(error.what(), ContainsSubstring("would be empty"));
  CHECK(f.project().loop.start == 4);
  CHECK_THAT(expectError([&] { f.run("loop.set", json::object()); }).what(), ContainsSubstring("nothing to change"));
}
