#include <catch2/matchers/catch_matchers_string.hpp>

#include "TestSupport.h"

using namespace maxdaw;
using namespace maxdaw::test;
using Catch::Matchers::ContainsSubstring;

namespace {

struct NoteFixture : CoreFixture {
  std::string track;
  std::string clip;

  NoteFixture() {
    track = run("track.add", {{"name", "Piano"}})["id"];
    // Indices: 0 C4@0, 1 E4@1, 2 G4@2, 3 C5@3, 4 C3@4 (whole), 5 E5@4.
    clip = run("clip.write", {{"track", track}, {"notes", "C4:q!90 E4 G4 C5 | C3:w!60~ E5:q!120"}})["clip"];
  }
  const std::vector<Note>& notes() const { return project().requireClip(clip).clip->notes; }
};

json rows(std::initializer_list<std::vector<double>> list) {
  json out = json::array();
  for (const auto& row : list) out.push_back(row);
  return out;
}

}  // namespace

TEST_CASE("note.add", "[commands][note]") {
  NoteFixture f;
  REQUIRE(f.notes().size() == 6);

  json result = f.run("note.add", {{"clip", f.clip}, {"notes", rows({{0.5, 0.25, 62, 70}, {2, 1, 59}})}});
  CHECK(result == json{{"clip", f.clip}, {"indices", json::array({6, 7})}, {"noteCount", 8}});
  // Appended in the order given: existing indices do not move.
  CHECK(f.notes()[0] == Note{0, 1, 60, 90});
  CHECK(f.notes()[6] == Note{0.5, 0.25, 62, 70});
  CHECK(f.notes()[7] == Note{2, 1, 59, 100});  // velocity defaults to 100

  // A note past the end makes the clip longer, up to a bar line.
  result = f.run("note.add", {{"clip", f.clip}, {"notes", rows({{9, 2, 60, 100}})}});
  CHECK(result["length"] == 12.0);
  CHECK(f.project().requireClip(f.clip).clip->length == 12);

  auto error = expectError([&] { f.run("note.add", {{"clip", f.clip}, {"notes", rows({{0, 1, 128, 100}})}}); });
  CHECK(error.code == errc::invalid);
  CHECK_THAT(error.hint, ContainsSubstring("pitch 0..127"));
  CHECK(expectError([&] { f.run("note.add", {{"clip", f.clip}, {"notes", rows({{0, 0, 60, 100}})}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("note.add", {{"clip", f.clip}, {"notes", rows({{-1, 1, 60, 100}})}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("note.add", {{"clip", f.clip}, {"notes", rows({{0, 1, 60, 0}})}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("note.add", {{"clip", f.clip}, {"notes", rows({{0, 1, 60.5, 90}})}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("note.add", {{"clip", f.clip}, {"notes", rows({{0, 1}})}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("note.add", {{"clip", f.clip}, {"notes", json::array()}}); }).code == errc::invalid);
  error = expectError([&] { f.run("note.add", {{"clip", f.clip}, {"notes", json::array({"C4"})}}); });
  CHECK_THAT(error.what(), ContainsSubstring("notes[0] must be [start, dur, pitch, vel]"));
  CHECK(f.notes().size() == 9);  // the failed calls added nothing
}

TEST_CASE("note.remove by index and by filter", "[commands][note]") {
  NoteFixture f;

  json result = f.run("note.remove", {{"clip", f.clip}, {"indices", json::array({4, 0, 4})}});
  CHECK(result == json{{"clip", f.clip}, {"removed", 2}, {"noteCount", 4}});
  CHECK(f.notes()[0].pitch == 64);  // the rest keeps its order
  CHECK(f.notes()[3].pitch == 76);
  CHECK(f.session.undo());
  REQUIRE(f.notes().size() == 6);

  // Pitch range.
  result = f.run("note.remove", {{"clip", f.clip}, {"filter", {{"pitchMin", 64}, {"pitchMax", 72}}}});
  CHECK(result["removed"] == 3);
  CHECK(f.notes().size() == 3);
  CHECK(f.session.undo());

  // Beat range: start in [from, to).
  result = f.run("note.remove", {{"clip", f.clip}, {"filter", {{"from", 1}, {"to", 4}}}});
  CHECK(result["removed"] == 3);
  CHECK(f.notes()[0].start == 0);
  CHECK(f.notes()[1].start == 4);
  CHECK(f.session.undo());

  // Velocity range.
  result = f.run("note.remove", {{"clip", f.clip}, {"filter", {{"velMin", 100}}}});
  CHECK(result["removed"] == 1);
  CHECK(f.session.undo());
  result = f.run("note.remove", {{"clip", f.clip}, {"filter", {{"velMax", 60}}}});
  CHECK(result["removed"] == 1);
  CHECK(f.notes().size() == 5);
  CHECK(f.session.undo());

  // All criteria together, and combined with indices.
  result = f.run("note.remove", {{"clip", f.clip}, {"filter", {{"pitchMin", 60}, {"from", 0}, {"to", 2}, {"velMin", 90}, {"velMax", 90}}}});
  CHECK(result["removed"] == 2);
  CHECK(f.session.undo());
  result = f.run("note.remove", {{"clip", f.clip}, {"indices", json::array({0, 1, 5})}, {"filter", {{"pitchMin", 64}}}});
  CHECK(result["removed"] == 2);
  CHECK(f.notes()[0].pitch == 60);
  CHECK(f.session.undo());

  // Nothing matching is not an error; {} matches everything.
  CHECK(f.run("note.remove", {{"clip", f.clip}, {"filter", {{"pitchMin", 100}}}})["removed"] == 0);
  CHECK(f.run("note.remove", {{"clip", f.clip}, {"filter", json::object()}})["noteCount"] == 0);
  CHECK(f.session.undo());

  auto error = expectError([&] { f.run("note.remove", {{"clip", f.clip}}); });
  CHECK_THAT(error.what(), ContainsSubstring("'indices' or 'filter'"));
  error = expectError([&] { f.run("note.remove", {{"clip", f.clip}, {"indices", json::array({6})}}); });
  CHECK_THAT(error.what(), ContainsSubstring("note index 6 does not exist"));
  CHECK_THAT(error.what(), ContainsSubstring("has 6 note(s)"));
  CHECK(expectError([&] { f.run("note.remove", {{"clip", f.clip}, {"indices", json::array({-1})}}); }).code == errc::invalid);
  error = expectError([&] { f.run("note.remove", {{"clip", f.clip}, {"filter", {{"pitch", 60}}}}); });
  CHECK_THAT(error.what(), ContainsSubstring("unknown param 'filter.pitch'"));
  CHECK(expectError([&] { f.run("note.remove", {{"clip", "c99"}, {"filter", json::object()}}); }).code == errc::notFound);
  CHECK(f.notes().size() == 6);
}

TEST_CASE("note.set", "[commands][note]") {
  NoteFixture f;
  const json result = f.run("note.set", {{"clip", f.clip}, {"index", 1}, {"pitch", 65}, {"vel", 33}, {"start", 1.5}, {"dur", 0.5}});
  CHECK(result == json{{"clip", f.clip}, {"index", 1}, {"note", json::array({1.5, 0.5, 65, 33})}});
  CHECK(f.notes()[1] == Note{1.5, 0.5, 65, 33});
  CHECK(f.notes()[2] == Note{2, 1, 67, 90});  // the neighbours are untouched and keep their index

  CHECK(f.run("note.set", {{"clip", f.clip}, {"index", 0}, {"vel", 1}})["note"] == json::array({0.0, 1.0, 60, 1}));
  CHECK_THAT(expectError([&] { f.run("note.set", {{"clip", f.clip}, {"index", 0}}); }).what(), ContainsSubstring("nothing to change"));
  CHECK_THAT(expectError([&] { f.run("note.set", {{"clip", f.clip}, {"index", 9}, {"vel", 5}}); }).what(),
             ContainsSubstring("note index 9 does not exist"));
  CHECK(expectError([&] { f.run("note.set", {{"clip", f.clip}, {"index", 0}, {"pitch", 128}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("note.set", {{"clip", f.clip}, {"index", 0}, {"dur", 0}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("note.set", {{"clip", f.clip}, {"index", 0}, {"vel", 0}}); }).code == errc::invalid);
}

TEST_CASE("note.move", "[commands][note]") {
  NoteFixture f;
  json result = f.run("note.move", {{"clip", f.clip}, {"indices", json::array({1, 2})}, {"dBeats", 0.5}, {"dPitch", -2}});
  CHECK(result == json{{"clip", f.clip}, {"moved", 2}, {"dBeats", 0.5}, {"dPitch", -2}});
  CHECK(f.notes()[1] == Note{1.5, 1, 62, 90});
  CHECK(f.notes()[2] == Note{2.5, 1, 65, 90});
  CHECK(f.notes()[0] == Note{0, 1, 60, 90});

  // The block stops at the clip start and at the edges of the MIDI range, keeping its shape.
  result = f.run("note.move", {{"clip", f.clip}, {"indices", json::array({1, 2})}, {"dBeats", -10}});
  CHECK(result["dBeats"] == -1.5);
  CHECK(f.notes()[1].start == 0);
  CHECK(f.notes()[2].start == 1);
  result = f.run("note.move", {{"clip", f.clip}, {"indices", json::array({0, 5})}, {"dPitch", 100}});
  CHECK(result["dPitch"] == 51);  // E5 (76) reaches 127
  CHECK(f.notes()[5].pitch == 127);
  CHECK(f.notes()[0].pitch == 111);
  result = f.run("note.move", {{"clip", f.clip}, {"indices", json::array({0, 5})}, {"dPitch", -127}});
  CHECK(result["dPitch"] == -111);
  CHECK(f.notes()[0].pitch == 0);

  // By filter; an empty selection moves nothing.
  result = f.run("note.move", {{"clip", f.clip}, {"filter", {{"from", 4}}}, {"dBeats", 1}});
  CHECK(result["moved"] == 2);
  CHECK(f.notes()[4].start == 5);
  CHECK(f.run("note.move", {{"clip", f.clip}, {"filter", {{"from", 100}}}, {"dBeats", 1}})["moved"] == 0);
  CHECK(expectError([&] { f.run("note.move", {{"clip", f.clip}, {"dBeats", 1}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("note.move", {{"clip", f.clip}, {"indices", json::array({17})}, {"dBeats", 1}}); }).code == errc::invalid);
}

TEST_CASE("note.move: a drag with one gesture key is one undo step", "[commands][note]") {
  NoteFixture f;
  const Project before = f.project();
  const std::size_t stepsBefore = f.session.undoLabels().size();
  for (int i = 0; i < 20; ++i)
    f.run("note.move", {{"clip", f.clip}, {"indices", json::array({0, 1})}, {"dBeats", 0.125}, {"dPitch", i % 2}, {"gesture", "drag-1"}});
  CHECK(f.notes()[0].start == 2.5);
  CHECK(f.notes()[0].pitch == 70);
  CHECK(f.notes()[1].start == 3.5);
  CHECK(f.session.undoLabels().size() == stepsBefore + 1);
  // The same indices stayed valid through the whole drag even though the notes
  // passed others in time.
  CHECK(f.notes()[2] == Note{2, 1, 67, 90});

  f.run("note.resize", {{"clip", f.clip}, {"indices", json::array({0})}, {"dDur", 0.5}, {"gesture", "drag-2"}});
  f.run("note.resize", {{"clip", f.clip}, {"indices", json::array({0})}, {"dDur", 0.5}, {"gesture", "drag-2"}});
  CHECK(f.session.undoLabels().size() == stepsBefore + 2);
  CHECK(f.session.undo());
  CHECK(f.notes()[0].length == 1);
  CHECK(f.session.undo());
  CHECK(sameContent(before, f.project()));
}

TEST_CASE("note.resize", "[commands][note]") {
  NoteFixture f;
  json result = f.run("note.resize", {{"clip", f.clip}, {"indices", json::array({0, 4})}, {"dDur", 0.5}});
  CHECK(result == json{{"clip", f.clip}, {"resized", 2}, {"dDur", 0.5}});
  CHECK(f.notes()[0].length == 1.5);
  CHECK(f.notes()[4].length == 4.5);
  CHECK(f.notes()[1].length == 1);

  // Never shorter than 1/128 beat.
  f.run("note.resize", {{"clip", f.clip}, {"filter", json::object()}, {"dDur", -100}});
  for (const auto& note : f.notes()) CHECK(note.length == 1.0 / 128.0);
  CHECK(expectError([&] { f.run("note.resize", {{"clip", f.clip}, {"indices", json::array({0})}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("note.resize", {{"clip", f.clip}, {"dDur", 1}}); }).code == errc::invalid);
}
