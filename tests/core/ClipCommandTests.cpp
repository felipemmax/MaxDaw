#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <fstream>

#include <catch2/catch_approx.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "TestSupport.h"
#include "core/model/TempoMap.h"
#include "core/music/ClipOps.h"

using namespace maxdaw;
using namespace maxdaw::test;
using Catch::Approx;
using Catch::Matchers::ContainsSubstring;

namespace {

std::string addTrack(CoreFixture& f, const std::string& name = "Piano") {
  return f.run("track.add", {{"name", name}})["id"].get<std::string>();
}

const Clip& clipOf(const CoreFixture& f, const std::string& id) { return *f.project().requireClip(id).clip; }

std::string writeClip(CoreFixture& f, const std::string& track, const std::string& notes, double start = 0) {
  return f.run("clip.write", {{"track", track}, {"start", start}, {"notes", notes}})["clip"].get<std::string>();
}

}  // namespace

TEST_CASE("clip.add / list / remove", "[commands][clip]") {
  CoreFixture f;
  const std::string t1 = addTrack(f);

  json result = f.run("clip.add", {{"track", t1}});
  const std::string c1 = result["id"];
  CHECK(result == json{{"id", c1}, {"track", t1}, {"start", 0.0}, {"length", 4.0}, {"noteCount", 0}});
  CHECK(clipOf(f, c1).name == "Piano");  // named after the track

  result = f.run("clip.add", {{"track", t1}, {"start", 16}, {"length", 8}, {"name", "Verse"}});
  const std::string c2 = result["id"];
  CHECK(clipOf(f, c2).length == 8);

  // With notes the clip is as long as they need, rounded up to a bar line.
  result = f.run("clip.add", {{"track", t1}, {"start", 4}, {"notes", "C4:q E4 G4 C5 D5"}});
  CHECK(result["length"] == 8.0);
  CHECK(result["noteCount"] == 5);
  // Clips may overlap on a track.
  CHECK(f.run("clip.add", {{"track", t1}, {"start", 2}, {"length", 20}})["length"] == 20.0);

  const json list = f.run("clip.list");
  REQUIRE(list["clips"].size() == 4);
  CHECK(list["clips"][0]["start"] == 0.0);  // sorted by start within a track
  CHECK(list["clips"][1]["start"] == 2.0);
  CHECK(list["clips"][2] == json{{"id", result["id"]}, {"track", t1}, {"type", "midi"}, {"name", "Piano"},
                                 {"start", 4.0}, {"length", 8.0}, {"notes", 5}});
  CHECK(f.run("clip.list", {{"track", addTrack(f, "Empty")}})["clips"].empty());

  CHECK(f.run("clip.remove", {{"clip", c1}}) == json{{"removed", c1}, {"track", t1}});
  CHECK(f.project().findClip(c1).clip == nullptr);
  CHECK(f.session.undo());
  CHECK(f.project().findClip(c1).clip != nullptr);

  auto error = expectError([&] { f.run("clip.remove", {{"clip", "c99"}}); });
  CHECK(error.code == errc::notFound);
  error = expectError([&] { f.run("clip.add", {{"track", "t99"}}); });
  CHECK(error.code == errc::notFound);
  error = expectError([&] { f.run("clip.add", {{"track", t1}, {"notes", "C4 X4"}}); });
  CHECK(error.code == errc::invalid);
  CHECK_THAT(error.what(), ContainsSubstring("token 2"));
  CHECK(expectError([&] { f.run("clip.add", {{"track", t1}, {"length", 0}}); }).code == errc::invalid);
}

TEST_CASE("clip.add audio", "[commands][clip]") {
  TempDir temp;
  CoreFixture f;
  const std::string t1 = addTrack(f);
  const std::string wav = temp.utf8() + "/take.wav";
  std::ofstream(files::fromUtf8(wav)) << "RIFF";

  auto error = expectError([&] { f.run("clip.add", {{"track", t1}, {"type", "audio"}}); });
  CHECK_THAT(error.what(), ContainsSubstring("needs 'file'"));
  error = expectError([&] { f.run("clip.add", {{"track", t1}, {"type", "audio"}, {"file", wav}}); });
  CHECK_THAT(error.hint, ContainsSubstring("audio.import"));
  error = expectError([&] { f.run("clip.add", {{"track", t1}, {"type", "audio"}, {"file", temp.utf8() + "/none.wav"}, {"length", 4}}); });
  CHECK(error.code == errc::notFound);
  error = expectError([&] { f.run("clip.add", {{"track", t1}, {"type", "audio"}, {"file", wav}, {"length", 4}, {"notes", "C4"}}); });
  CHECK(error.code == errc::invalid);
  error = expectError([&] { f.run("clip.add", {{"track", t1}, {"file", wav}}); });
  CHECK_THAT(error.hint, ContainsSubstring("midi.import"));

  const std::string c1 = f.run("clip.add", {{"track", t1}, {"type", "audio"}, {"file", wav}, {"length", 8}, {"start", 4}})["id"];
  CHECK(clipOf(f, c1).type == ClipType::Audio);
  CHECK(clipOf(f, c1).file == wav);  // outside the project: kept absolute

  // Audio settings, and the notes commands refuse an audio clip.
  json set = f.run("clip.set", {{"clip", c1}, {"gainDb", -3}, {"fadeIn", 0.5}, {"fadeOut", 1}, {"offsetSec", 2}});
  CHECK(set == json{{"id", c1}, {"gainDb", -3.0}, {"fadeIn", 0.5}, {"fadeOut", 1.0}, {"offsetSec", 2.0}});
  CHECK(clipOf(f, c1).offsetSec == 2);
  error = expectError([&] { f.run("clip.write", {{"clip", c1}, {"notes", "C4"}}); });
  CHECK_THAT(error.what(), ContainsSubstring("is an audio clip"));
  CHECK(expectError([&] { f.run("clip.transpose", {{"clip", c1}, {"semitones", 1}}); }).code == errc::invalid);
  CHECK(f.run("clip.get", {{"clip", c1}})["file"] == wav);
  CHECK_THAT(f.run("clip.show", {{"clip", c1}})["text"].get<std::string>(), ContainsSubstring("audio " + wav));

  // Split: the right part continues in the file; tempo decides how many seconds in.
  f.run("tempo.set", {{"bpm", 60}});
  const json split = f.run("clip.split", {{"clip", c1}, {"at", 7}});
  const Clip& right = clipOf(f, split["ids"][1]);
  CHECK(right.start == 7);
  CHECK(right.length == 5);
  CHECK(right.offsetSec == Approx(2 + 3.0));  // 3 beats at 60 bpm
  CHECK(right.fadeIn == 0);
  CHECK(right.fadeOut == 1);
  CHECK(clipOf(f, c1).fadeOut == 0);
  CHECK(clipOf(f, c1).fadeIn == 0.5);
  CHECK(clipOf(f, c1).length == 3);

  // A file inside the project directory is stored relative to it.
  f.session.save(temp.path() / "song");
  std::ofstream(temp.path() / "song" / "audio" / "in.wav") << "RIFF";
  const std::string c3 = f.run("clip.add", {{"track", t1}, {"type", "audio"}, {"length", 2},
                                             {"file", temp.utf8() + "/song/audio/in.wav"}})["id"];
  CHECK(clipOf(f, c3).file == "audio/in.wav");
}

TEST_CASE("clip.write: create, replace, merge, append", "[commands][clip]") {
  CoreFixture f;
  const std::string t1 = addTrack(f);

  json result = f.run("clip.write", {{"track", t1}, {"start", 8}, {"notes", "C4:q E4 G4 [C4 E4 G4]:q"}});
  const std::string c1 = result["clip"];
  CHECK(result == json{{"clip", c1}, {"noteCount", 6}, {"length", 4.0}, {"written", 6}, {"created", true},
                       {"track", t1}, {"start", 8.0}});
  CHECK(clipOf(f, c1).start == 8);
  CHECK(clipOf(f, c1).notes[3] == Note{3, 1, 60, 100});
  CHECK(f.session.undoLabels().size() == 2);  // one undo step per write

  // replace (default): the old notes go, the length stays.
  result = f.run("clip.write", {{"clip", c1}, {"notes", "D4:h"}});
  CHECK(result == json{{"clip", c1}, {"noteCount", 1}, {"length", 4.0}, {"written", 1}});
  CHECK(clipOf(f, c1).notes == std::vector<Note>{{0, 2, 62, 100}});

  // merge keeps them; 'at' places the notation inside the clip.
  result = f.run("clip.write", {{"clip", c1}, {"mode", "merge"}, {"at", 2}, {"notes", "F4:q G4"}});
  CHECK(result["noteCount"] == 3);
  CHECK(result["at"] == 2.0);
  CHECK(clipOf(f, c1).notes[1] == Note{2, 1, 65, 100});
  CHECK(clipOf(f, c1).notes[2] == Note{3, 1, 67, 100});

  // append continues at the bar line after the last note and the clip grows.
  result = f.run("clip.write", {{"clip", c1}, {"mode", "append"}, {"notes", "A4:w | B4:h"}});
  CHECK(result["noteCount"] == 5);
  CHECK(result["at"] == 4.0);
  CHECK(result["length"] == 12.0);
  CHECK(clipOf(f, c1).notes[3] == Note{4, 4, 69, 100});
  CHECK(clipOf(f, c1).notes[4] == Note{8, 2, 71, 100});
  // Appending to an empty clip starts at 0.
  const std::string c2 = f.run("clip.add", {{"track", t1}, {"length", 16}})["id"];
  result = f.run("clip.write", {{"clip", c2}, {"mode", "append"}, {"notes", "C4"}});
  CHECK(clipOf(f, c2).notes[0].start == 0);
  CHECK(result["length"] == 16.0);  // never shrinks

  // An explicit length, and trailing rests count as content.
  CHECK(f.run("clip.write", {{"clip", c2}, {"notes", "C4"}, {"length", 2}})["length"] == 2.0);
  CHECK(f.run("clip.write", {{"clip", c2}, {"notes", "C4 r:w r r"}})["length"] == 16.0);
  CHECK(f.run("clip.write", {{"track", t1}, {"notes", "C4:q"}, {"length", 32}, {"name", "Long"}})["length"] == 32.0);

  // Empty notation with replace clears the clip.
  CHECK(f.run("clip.write", {{"clip", c2}, {"notes", ""}})["noteCount"] == 0);

  // Bar lines follow the project's time signature at the clip position.
  f.run("timesig.set", {{"num", 3}, {"den", 4}});
  result = f.run("clip.write", {{"track", t1}, {"start", 3}, {"notes", "C4:q | D4 | E4"}});
  const Clip& waltz = clipOf(f, result["clip"]);
  CHECK(waltz.notes[1].start == 3);
  CHECK(waltz.notes[2].start == 6);
  CHECK(result["length"] == 9.0);
  CHECK_FALSE(result.contains("warnings"));

  // An overfull bar is written but reported.
  result = f.run("clip.write", {{"track", t1}, {"notes", "C4:q D4 E4 F4 | G4"}});
  REQUIRE(result.contains("warnings"));
  CHECK_THAT(result["warnings"][0].get<std::string>(), ContainsSubstring("bar 1 is overfull"));
}

TEST_CASE("clip.write: errors change nothing", "[commands][clip]") {
  CoreFixture f;
  const std::string t1 = addTrack(f);
  const std::string c1 = writeClip(f, t1, "C4:q E4 G4");
  const Project before = f.project();

  auto error = expectError([&] { f.run("clip.write", {{"clip", c1}, {"notes", "C4:q E4 Gg4"}}); });
  CHECK(error.code == errc::invalid);
  CHECK_THAT(error.what(), ContainsSubstring("token 3 'Gg4' (column 9)"));
  CHECK(sameContent(before, f.project()));

  // A failed create leaves no empty clip behind.
  error = expectError([&] { f.run("clip.write", {{"track", t1}, {"notes", "C4:zz"}}); });
  CHECK(sameContent(before, f.project()));
  CHECK(f.project().tracks[0].clips.size() == 1);

  error = expectError([&] { f.run("clip.write", {{"notes", "C4"}}); });
  CHECK_THAT(error.what(), ContainsSubstring("pass 'clip'"));
  CHECK_THAT(error.hint, ContainsSubstring("track.list"));
  error = expectError([&] { f.run("clip.write", {{"clip", c1}, {"start", 4}, {"notes", "C4"}}); });
  CHECK_THAT(error.hint, ContainsSubstring("clip.set"));
  error = expectError([&] { f.run("clip.write", {{"clip", c1}, {"mode", "append"}, {"at", 4}, {"notes", "C4"}}); });
  CHECK_THAT(error.what(), ContainsSubstring("cannot be combined with mode append"));
  CHECK(expectError([&] { f.run("clip.write", {{"clip", "c77"}, {"notes", "C4"}}); }).code == errc::notFound);
  CHECK(expectError([&] { f.run("clip.write", {{"clip", c1}, {"mode", "overwrite"}, {"notes", "C4"}}); }).code == errc::invalid);
  CHECK(sameContent(before, f.project()));

  // The help of clip.write is the notation reference.
  const std::string details = f.registry.find("clip.write")->details;
  CHECK_THAT(details, ContainsSubstring("sequence = { item } ;"));
  CHECK_THAT(details, ContainsSubstring("STICKY"));
  CHECK_THAT(details, ContainsSubstring("kick snare hh"));
}

TEST_CASE("clip.get and clip.show", "[commands][clip]") {
  CoreFixture f;
  const std::string t1 = addTrack(f);
  const std::string c1 = writeClip(f, t1, "C4:q E4 G4 C5 | [C4 E4 G4]:h @4 C2:w", 4);

  json got = f.run("clip.get", {{"clip", c1}});
  CHECK(got["id"] == c1);
  CHECK(got["track"] == t1);
  CHECK(got["start"] == 4.0);
  CHECK(got["length"] == 8.0);
  CHECK(got["noteCount"] == 8);
  CHECK(got["notes"] == "C4 E4 G4 C5 | [C4 E4 G4]:h\n@4 C2:w");
  // What clip.get prints, clip.write reads back to the same notes.
  const std::vector<Note> original = clipOf(f, c1).notes;
  f.run("clip.write", {{"clip", c1}, {"notes", got["notes"]}});
  CHECK(clipOf(f, c1).notes == original);

  got = f.run("clip.get", {{"clip", c1}, {"format", "json"}});
  CHECK(got["notes"].size() == 8);
  CHECK(got["notes"][0] == json::array({0.0, 1.0, 60, 100}));
  CHECK(got["track"] == t1);

  got = f.run("clip.get", {{"clip", c1}, {"format", "pianoroll"}});
  CHECK_THAT(got["text"].get<std::string>(), ContainsSubstring("C5   |............O---|................|"));
  CHECK_THAT(got["text"].get<std::string>(), ContainsSubstring("     |2               |3"));  // project bar numbers

  const std::string shown = f.run("clip.show", {{"clip", c1}})["text"];
  CHECK_THAT(shown, Catch::Matchers::StartsWith(c1 + " \"Piano\" on " + t1 + " @4 len 8 (bars 2-3), 8 notes\n"));
  CHECK_THAT(shown, ContainsSubstring("C2   |................|O---------------|"));
  const std::string window = f.run("clip.show", {{"clip", c1}, {"from", 4}, {"to", 8}, {"step", 1}})["text"];
  CHECK_THAT(window, ContainsSubstring("beats 4-8, 1 column = 1 beat"));
  CHECK_THAT(window, ContainsSubstring("C4   |O-..|"));
  CHECK_THAT(f.run("clip.show", {{"clip", c1}, {"format", "notation"}})["text"].get<std::string>(),
             ContainsSubstring("\nC4 E4 G4 C5 | [C4 E4 G4]:h\n@4 C2:w\n"));
  CHECK(expectError([&] { f.run("clip.show", {{"clip", c1}, {"from", 8}, {"to", 4}}); }).code == errc::invalid);

  // Drum tracks print drum names; the caller can force either way.
  const std::string drums = addTrack(f, "Kit");
  f.session.transact("instrument", [&](Project& p) {
    p.requireTrack(drums).instrument = PluginSlot{p.allocId(idPrefix::pluginSlot), "builtin:drums", false, "", "", json::object()};
  });
  const std::string c2 = writeClip(f, drums, "(kick:e hh snare hh)*2");
  CHECK(f.run("clip.get", {{"clip", c2}})["notes"] == "kick:e hh snare hh kick hh snare hh");
  CHECK(f.run("clip.get", {{"clip", c2}, {"drums", false}})["notes"] == "C2:e F#2 D2 F#2 C2 F#2 D2 F#2");
  CHECK(f.run("clip.get", {{"clip", c1}, {"drums", true}})["notes"].get<std::string>().find("kick") != std::string::npos);
  CHECK_THAT(f.run("clip.show", {{"clip", c2}})["text"].get<std::string>(), ContainsSubstring("snare |....O-......O-..|"));
  CHECK_THAT(f.run("clip.show", {{"clip", f.run("clip.add", {{"track", t1}})["id"]}, {"format", "notation"}})["text"].get<std::string>(),
             ContainsSubstring("(no notes)"));
}

TEST_CASE("clip.get and clip.show read part of a clip by beats or project bars", "[commands][clip]") {
  CoreFixture f;
  const std::string t1 = addTrack(f);
  // Starts in bar 2; one note per beat, C4 up to A5 (16 notes, bars 2-5).
  const std::string c1 = writeClip(f, t1, "C4:q D4 E4 F4 | G4 A4 B4 C5 | D5 E5 F5 G5 | A5:h. B5:q", 4);

  // Project bar 3 = clip beats 4-8: indices 4-7, notation from 'at'.
  json part = f.run("clip.get", {{"clip", c1}, {"bars", "3"}});
  CHECK(part["id"] == c1);
  CHECK(part["at"] == 4.0);
  CHECK(part["to"] == 8.0);
  CHECK(part["indices"] == json::array({4, 5, 6, 7}));
  CHECK(part["notes"] == "G4 A4 B4 C5");
  CHECK(part["length"] == 16.0);
  // ...which writes back where it came from.
  const std::vector<Note> original = clipOf(f, c1).notes;
  f.run("note.remove", {{"clip", c1}, {"indices", part["indices"]}});
  f.run("clip.write", {{"clip", c1}, {"mode", "merge"}, {"at", part["at"]}, {"notes", part["notes"]}});
  std::vector<Note> after = clipOf(f, c1).notes;
  std::sort(after.begin(), after.end(), [](const Note& a, const Note& b) { return a.start < b.start; });
  CHECK(after == original);

  // A half note held into the range is listed as held; from/to are clip beats.
  part = f.run("clip.get", {{"clip", c1}, {"from", 13}, {"to", 16}});
  CHECK(part["indices"] == json::array({13}));
  REQUIRE(part["held"].size() == 1);
  CHECK(part["held"][0]["note"] == "A5");
  // json keeps clip beats and adds the indices.
  part = f.run("clip.get", {{"clip", c1}, {"format", "json"}, {"from", 2}, {"to", 6}});
  CHECK(part["notes"] == json::array({{2.0, 1.0, 64, 100}, {3.0, 1.0, 65, 100}, {4.0, 1.0, 67, 100}, {5.0, 1.0, 69, 100}}));
  CHECK(part["indices"] == json::array({2, 3, 4, 5}));
  CHECK(part["from"] == 2.0);

  const std::string shown = f.run("clip.show", {{"clip", c1}, {"format", "notation"}, {"bars", "3"}})["text"];
  CHECK_THAT(shown, ContainsSubstring("write back with --at 4"));
  CHECK_THAT(shown, ContainsSubstring("note indices [4,5,6,7]"));
  CHECK_THAT(shown, ContainsSubstring("\nG4 A4 B4 C5\n"));
  CHECK_THAT(f.run("clip.show", {{"clip", c1}, {"bars", "3"}})["text"].get<std::string>(), ContainsSubstring("|3"));

  const auto code = [&](const json& params) { return expectError([&] { f.run("clip.get", params); }).code; };
  CHECK(code({{"clip", c1}, {"bars", "9"}}) == errc::invalid);  // outside the clip
  CHECK(code({{"clip", c1}, {"bars", "3"}, {"from", 1}}) == errc::invalid);
  CHECK(code({{"clip", c1}, {"from", 6}, {"to", 6}}) == errc::invalid);
}

TEST_CASE("clip.set", "[commands][clip]") {
  CoreFixture f;
  const std::string t1 = addTrack(f);
  const std::string t2 = addTrack(f, "Bass");
  const std::string c1 = writeClip(f, t1, "C4:w | D4");

  CHECK(f.run("clip.set", {{"clip", c1}, {"name", "Intro"}, {"start", 8}, {"length", 4}}) ==
        json{{"id", c1}, {"name", "Intro"}, {"start", 8.0}, {"length", 4.0}});
  CHECK(clipOf(f, c1).notes.size() == 2);  // shortening hides notes, it does not delete them

  CHECK(f.run("clip.set", {{"clip", c1}, {"track", t2}}) == json{{"id", c1}, {"track", t2}});
  CHECK(f.project().requireClip(c1).track->id == t2);
  CHECK(f.project().requireTrack(t1).clips.empty());
  CHECK(clipOf(f, c1).name == "Intro");
  CHECK(f.session.undo());
  CHECK(f.project().requireClip(c1).track->id == t1);

  auto error = expectError([&] { f.run("clip.set", {{"clip", c1}}); });
  CHECK_THAT(error.what(), ContainsSubstring("nothing to change"));
  error = expectError([&] { f.run("clip.set", {{"clip", c1}, {"gainDb", -6}}); });
  CHECK_THAT(error.what(), ContainsSubstring("applies to audio clips"));
  CHECK_THAT(error.hint, ContainsSubstring("clip.velocity"));
  CHECK(expectError([&] { f.run("clip.set", {{"clip", c1}, {"track", "t9"}}); }).code == errc::notFound);
  CHECK(expectError([&] { f.run("clip.set", {{"clip", c1}, {"start", -1}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("clip.set", {{"clip", c1}, {"length", 0}}); }).code == errc::invalid);
}

TEST_CASE("notes a shortened clip hides stay hidden through other edits", "[commands][clip]") {
  CoreFixture f;
  const std::string t1 = addTrack(f);
  const std::string c1 = writeClip(f, t1, "C4:w | E4:w", 32);
  REQUIRE(clipOf(f, c1).length == 8.0);
  f.run("clip.set", {{"clip", c1}, {"length", 4}});

  // Edits inside the clip leave it 4 beats long, so E4 (beats 4-8) stays unplayed.
  CHECK_FALSE(f.run("note.add", {{"clip", c1}, {"notes", json::array({json::array({1, 1, 67})})}}).contains("length"));
  CHECK(clipOf(f, c1).length == 4.0);
  f.run("clip.cc", {{"clip", c1}, {"events", json::array({json::array({0, 64, 127})})}});
  CHECK(clipOf(f, c1).length == 4.0);
  f.run("clip.bend", {{"clip", c1}, {"events", json::array({json::array({1, 2000})})}});
  CHECK(clipOf(f, c1).length == 4.0);
  CHECK(f.run("clip.write", {{"clip", c1}, {"mode", "merge"}, {"notes", "@2 G4:q"}})["length"] == 4.0);
  CHECK(f.run("clip.write", {{"clip", c1}, {"mode", "replace"}, {"notes", "D4:h"}})["length"] == 4.0);
  CHECK(clipOf(f, c1).notes.size() == 1);

  // append goes after the last note that plays, not after a hidden one.
  CHECK(f.run("clip.write", {{"clip", c1}, {"mode", "merge"}, {"notes", "@4 E4:w"}})["length"] == 8.0);
  f.run("clip.set", {{"clip", c1}, {"length", 4}});
  CHECK(f.run("clip.write", {{"clip", c1}, {"mode", "append"}, {"notes", "A4:q"}})["at"] == 4.0);

  // What is written past the end still makes the clip longer.
  const std::string c2 = writeClip(f, t1, "C4:w");
  CHECK(f.run("note.add", {{"clip", c2}, {"notes", json::array({json::array({3, 2, 60})})}})["length"] == 8.0);
  CHECK(f.run("clip.cc", {{"clip", c2}, {"events", json::array({json::array({9, 1, 10})})}}).is_object());
  CHECK(clipOf(f, c2).length == 12.0);
}

TEST_CASE("clip.duplicate", "[commands][clip]") {
  CoreFixture f;
  const std::string t1 = addTrack(f);
  const std::string t2 = addTrack(f, "Bass");
  const std::string c1 = writeClip(f, t1, "C4:q E4 G4 C5", 4);

  json result = f.run("clip.duplicate", {{"clip", c1}});
  REQUIRE(result["ids"].size() == 1);
  CHECK(result["start"] == 8.0);
  CHECK(result["end"] == 12.0);
  const Clip& copy = clipOf(f, result["ids"][0]);
  CHECK(copy.start == 8);  // right after the source
  CHECK(copy.notes == clipOf(f, c1).notes);
  CHECK(copy.id != c1);

  result = f.run("clip.duplicate", {{"clip", c1}, {"count", 3}, {"start", 16}, {"track", t2}});
  REQUIRE(result["ids"].size() == 3);
  CHECK(result["track"] == t2);
  CHECK(clipOf(f, result["ids"][0]).start == 16);
  CHECK(clipOf(f, result["ids"][1]).start == 20);
  CHECK(clipOf(f, result["ids"][2]).start == 24);
  CHECK(f.project().requireTrack(t2).clips.size() == 3);
  CHECK(f.project().requireTrack(t1).clips.size() == 2);
  // The copies are independent of the source.
  f.run("clip.transpose", {{"clip", c1}, {"semitones", 12}});
  CHECK(clipOf(f, result["ids"][0]).notes[0].pitch == 60);

  // One undo step for the whole run of copies.
  CHECK(f.session.undo());
  CHECK(f.session.undo());
  CHECK(f.project().requireTrack(t2).clips.empty());

  CHECK(expectError([&] { f.run("clip.duplicate", {{"clip", c1}, {"count", 0}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("clip.duplicate", {{"clip", c1}, {"track", "t9"}}); }).code == errc::notFound);
  CHECK(expectError([&] { f.run("clip.duplicate", {{"clip", "c9"}}); }).code == errc::notFound);
}

TEST_CASE("clip.split", "[commands][clip]") {
  CoreFixture f;
  const std::string t1 = addTrack(f);
  // A held bass note across the cut, a note that starts exactly on it, one before, one after.
  const std::string c1 = writeClip(f, t1, "C2:w~ E4:q G4:h C5:q", 8);
  f.run("clip.cc", {{"clip", c1}, {"events", json::array({json::array({0, 64, 127}), json::array({1, 1, 40}), json::array({3, 64, 0})})}});
  f.run("clip.bend", {{"clip", c1}, {"events", json::array({json::array({0.5, 2000}), json::array({3.5, 0})})}});

  const json result = f.run("clip.split", {{"clip", c1}, {"at", 10}});
  REQUIRE(result["ids"].size() == 2);
  CHECK(result["ids"][0] == c1);
  const Clip& left = clipOf(f, c1);
  const Clip& right = clipOf(f, result["ids"][1]);
  CHECK(left.start == 8);
  CHECK(left.length == 2);
  CHECK(right.start == 10);
  CHECK(right.length == 2);
  CHECK(right.name == left.name);
  // Left: the bass cut to 2 beats, E4, and G4 cut from 2 beats to 1.
  CHECK(left.notes == std::vector<Note>{{0, 2, 36, 100}, {0, 1, 64, 100}, {1, 1, 67, 100}});
  // Right: the rest of the bass and of G4 from beat 0, and C5 moved by the cut.
  CHECK(right.notes == std::vector<Note>{{0, 2, 36, 100}, {0, 1, 67, 100}, {1, 1, 72, 100}});
  // Controllers: the right part starts from the values in force at the cut.
  CHECK(left.cc == std::vector<CcEvent>{{0, 64, 127}, {1, 1, 40}});
  CHECK(right.cc == std::vector<CcEvent>{{0, 64, 127}, {0, 1, 40}, {1, 64, 0}});
  CHECK(left.bend == std::vector<BendEvent>{{0.5, 2000}});
  CHECK(right.bend == std::vector<BendEvent>{{0, 2000}, {1.5, 0}});
  // The right part sits right after the left one in the track.
  CHECK(f.project().requireTrack(t1).clips[1].id == right.id);

  // Edges: the cut must be strictly inside.
  for (const double at : {8.0, 10.0, 7.0, 12.0}) {
    const auto error = expectError([&] { f.run("clip.split", {{"clip", c1}, {"at", at}}); });
    CHECK(error.code == errc::invalid);
    CHECK_THAT(error.hint, ContainsSubstring("strictly between"));
  }
  // A note that starts exactly at the cut goes right, whole; one that ends there stays left, whole.
  const std::string c3 = writeClip(f, t1, "C4:h D4:h", 32);
  const json halves = f.run("clip.split", {{"clip", c3}, {"at", 34}});
  CHECK(clipOf(f, c3).notes == std::vector<Note>{{0, 2, 60, 100}});
  CHECK(clipOf(f, halves["ids"][1]).notes == std::vector<Note>{{0, 2, 62, 100}});

  // Undo restores the single clip.
  CHECK(f.session.undo());
  CHECK(clipOf(f, c3).notes.size() == 2);
  CHECK(clipOf(f, c3).length == 4);
}

TEST_CASE("quantize and swing maths", "[clip][clipops]") {
  using clipops::QuantizeOptions;
  using clipops::quantizedBeat;
  QuantizeOptions sixteenth;
  CHECK(quantizedBeat(0.3, sixteenth) == 0.25);
  CHECK(quantizedBeat(0.37, sixteenth) == 0.25);
  CHECK(quantizedBeat(0.38, sixteenth) == 0.5);
  CHECK(quantizedBeat(0.0, sixteenth) == 0.0);
  CHECK(quantizedBeat(0.1, sixteenth) == 0.0);
  CHECK(quantizedBeat(7.99, sixteenth) == 8.0);

  QuantizeOptions triplet;
  triplet.grid = 1.0 / 3.0;
  CHECK(quantizedBeat(0.3, triplet) == 1.0 / 3.0);
  CHECK(quantizedBeat(0.7, triplet) == 2.0 / 3.0);
  CHECK(quantizedBeat(0.95, triplet) == 1.0);

  // Swing delays every second grid line by swing * grid / 2.
  QuantizeOptions swung;
  swung.grid = 0.5;
  swung.swing = 2.0 / 3.0;  // off-beats land on the third triplet
  CHECK(quantizedBeat(0.0, swung) == 0.0);
  CHECK(quantizedBeat(0.5, swung) == Approx(2.0 / 3.0).margin(1e-12));
  CHECK(quantizedBeat(1.0, swung) == 1.0);
  CHECK(quantizedBeat(1.5, swung) == Approx(1.0 + 2.0 / 3.0).margin(1e-12));
  CHECK(quantizedBeat(0.6, swung) == Approx(2.0 / 3.0).margin(1e-12));
  CHECK(quantizedBeat(0.9, swung) == 1.0);       // nearer to beat 1 than to the swung off-beat
  CHECK(quantizedBeat(0.3, swung) == 0.0);       // nearer to 0 than to 0.667
  CHECK(quantizedBeat(0.4, swung) == Approx(2.0 / 3.0).margin(1e-12));
  swung.swing = 1;  // dotted
  CHECK(quantizedBeat(0.5, swung) == 0.75);

  // Strength moves part of the way; lengths snap to whole steps, at least one.
  std::vector<Note> notes = {{0.3, 0.3, 60, 100}, {1.1, 0.05, 62, 100}, {2.0, 1, 64, 100}};
  QuantizeOptions half;
  half.strength = 0.5;
  auto result = clipops::quantize(notes, {0, 1, 2}, half);
  CHECK(notes[0].start == Approx(0.275));
  CHECK(notes[1].start == Approx(1.05));
  CHECK(notes[2].start == 2.0);
  CHECK(result.changed == 2);
  CHECK(result.maxShift == Approx(0.05));

  notes = {{0.3, 0.3, 60, 100}, {1.1, 0.05, 62, 100}, {2.0, 1.1, 64, 100}};
  QuantizeOptions withLengths;
  withLengths.lengths = true;
  result = clipops::quantize(notes, {0, 1, 2}, withLengths);
  CHECK(notes[0] == Note{0.25, 0.25, 60, 100});
  CHECK(notes[1] == Note{1.0, 0.25, 62, 100});
  CHECK(notes[2] == Note{2.0, 1.0, 64, 100});
  CHECK(result.changed == 3);

  // Only the selection is touched.
  notes = {{0.3, 1, 60, 100}, {1.1, 1, 62, 100}};
  clipops::quantize(notes, {1}, sixteenth);
  CHECK(notes[0].start == 0.3);
  CHECK(notes[1].start == 1.0);
}

TEST_CASE("clip.quantize / transpose / humanize / velocity", "[commands][clip]") {
  CoreFixture f;
  const std::string t1 = addTrack(f);
  const std::string c1 = f.run("clip.add", {{"track", t1}, {"length", 8}})["id"];
  f.run("note.add", {{"clip", c1}, {"notes", json::array({json::array({0.05, 0.5, 60, 100}), json::array({0.55, 0.5, 64, 90}),
                                                           json::array({1.02, 0.5, 67, 80}), json::array({4.4, 0.5, 72, 70})})}});

  json result = f.run("clip.quantize", {{"clip", c1}, {"grid", 0.5}});
  CHECK(result["changed"] == 4);
  CHECK(result["selected"] == 4);
  CHECK(result["maxShift"].get<double>() == Approx(0.1));
  CHECK(clipOf(f, c1).notes[0].start == 0);
  CHECK(clipOf(f, c1).notes[1].start == 0.5);
  CHECK(clipOf(f, c1).notes[3].start == 4.5);
  CHECK(f.run("clip.quantize", {{"clip", c1}, {"grid", "e"}})["changed"] == 0);  // already there
  // Swing through the command, limited to a beat range.
  result = f.run("clip.quantize", {{"clip", c1}, {"grid", "e"}, {"swing", 1}, {"filter", {{"to", 4}}}});
  CHECK(result["selected"] == 3);
  CHECK(clipOf(f, c1).notes[1].start == 0.75);
  CHECK(clipOf(f, c1).notes[3].start == 4.5);

  auto error = expectError([&] { f.run("clip.quantize", {{"clip", c1}, {"grid", "1/16"}}); });
  CHECK_THAT(error.what(), ContainsSubstring("ambiguous"));
  CHECK_THAT(error.hint, ContainsSubstring("0.25"));
  CHECK(expectError([&] { f.run("clip.quantize", {{"clip", c1}, {"grid", 0}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("clip.quantize", {{"clip", c1}, {"grid", true}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("clip.quantize", {{"clip", c1}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("clip.quantize", {{"clip", c1}, {"grid", 0.5}, {"swing", 2}}); }).code == errc::invalid);

  // transpose
  result = f.run("clip.transpose", {{"clip", c1}, {"semitones", -12}});
  CHECK(result == json{{"clip", c1}, {"changed", 4}, {"lowest", "C3"}, {"highest", "C4"}});
  CHECK(clipOf(f, c1).notes[0].pitch == 48);
  result = f.run("clip.transpose", {{"clip", c1}, {"semitones", 7}, {"indices", json::array({3})}});
  CHECK(clipOf(f, c1).notes[3].pitch == 67);
  CHECK(clipOf(f, c1).notes[0].pitch == 48);
  const Project beforeFailure = f.project();
  error = expectError([&] { f.run("clip.transpose", {{"clip", c1}, {"semitones", -60}}); });
  CHECK_THAT(error.what(), ContainsSubstring("out of the MIDI range"));
  CHECK(sameContent(beforeFailure, f.project()));

  // velocity
  result = f.run("clip.velocity", {{"clip", c1}, {"scale", 0.5}, {"offset", 10}});
  CHECK(result == json{{"clip", c1}, {"selected", 4}, {"changed", 4}, {"min", 45}, {"max", 60}});
  CHECK(clipOf(f, c1).notes[0].velocity == 60);
  f.run("clip.velocity", {{"clip", c1}, {"set", 111}, {"filter", {{"pitchMin", 60}}}});
  CHECK(clipOf(f, c1).notes[3].velocity == 111);
  CHECK(clipOf(f, c1).notes[0].velocity == 60);
  f.run("clip.velocity", {{"clip", c1}, {"scale", 50}});
  CHECK(clipOf(f, c1).notes[0].velocity == 127);  // clamped
  f.run("clip.velocity", {{"clip", c1}, {"offset", -127}});
  CHECK(clipOf(f, c1).notes[0].velocity == 1);
  error = expectError([&] { f.run("clip.velocity", {{"clip", c1}}); });
  CHECK_THAT(error.hint, ContainsSubstring("scale"));
  CHECK(expectError([&] { f.run("clip.velocity", {{"clip", c1}, {"set", 80}, {"scale", 2}}); }).code == errc::invalid);

  // humanize: repeatable with a seed, different with another.
  f.run("clip.write", {{"clip", c1}, {"notes", "C4:e!80*16"}});
  const Project straight = f.project();
  result = f.run("clip.humanize", {{"clip", c1}, {"timing", 0.03}, {"velocity", 10}, {"seed", 7}});
  CHECK(result["selected"] == 16);
  CHECK(result["changed"].get<int>() > 10);
  const std::vector<Note> first = clipOf(f, c1).notes;
  bool timingMoved = false, velocityMoved = false;
  for (std::size_t i = 0; i < first.size(); ++i) {
    CHECK(std::fabs(first[i].start - i * 0.5) <= 0.03 + 1e-12);
    CHECK(std::abs(first[i].velocity - 80) <= 10);
    CHECK(first[i].start >= 0);
    timingMoved = timingMoved || first[i].start != i * 0.5;
    velocityMoved = velocityMoved || first[i].velocity != 80;
  }
  CHECK(timingMoved);
  CHECK(velocityMoved);
  CHECK(f.session.undo());
  CHECK(sameContent(straight, f.project()));
  f.run("clip.humanize", {{"clip", c1}, {"timing", 0.03}, {"velocity", 10}, {"seed", 7}});
  CHECK(clipOf(f, c1).notes == first);
  CHECK(f.session.undo());
  f.run("clip.humanize", {{"clip", c1}, {"timing", 0.03}, {"velocity", 10}, {"seed", 8}});
  CHECK(clipOf(f, c1).notes != first);
  // Timing only.
  CHECK(f.session.undo());
  f.run("clip.humanize", {{"clip", c1}, {"velocity", 0}});
  for (const auto& note : clipOf(f, c1).notes) CHECK(note.velocity == 80);
}

TEST_CASE("clip.cc and clip.bend", "[commands][clip]") {
  CoreFixture f;
  const std::string t1 = addTrack(f);
  const std::string c1 = f.run("clip.add", {{"track", t1}, {"length", 4}})["id"];
  const auto events = [](std::initializer_list<std::array<double, 3>> rows) {
    json out = json::array();
    for (const auto& row : rows) out.push_back(json::array({row[0], row[1], row[2]}));
    return out;
  };

  json result = f.run("clip.cc", {{"clip", c1}, {"events", events({{2, 64, 0}, {0, 64, 127}, {0, 1, 10}})}});
  CHECK(result == json{{"clip", c1}, {"added", 3}, {"removed", 0}, {"cc", 3}});
  CHECK(clipOf(f, c1).cc == std::vector<CcEvent>{{0, 64, 127}, {0, 1, 10}, {2, 64, 0}});  // sorted by beat

  // replace only touches the controllers being written.
  result = f.run("clip.cc", {{"clip", c1}, {"events", events({{1, 64, 100}})}});
  CHECK(result["removed"] == 2);
  CHECK(clipOf(f, c1).cc == std::vector<CcEvent>{{0, 1, 10}, {1, 64, 100}});
  // merge keeps them, replacing an event at the same beat.
  f.run("clip.cc", {{"clip", c1}, {"mode", "merge"}, {"events", events({{1, 64, 50}, {3, 64, 0}})}});
  CHECK(clipOf(f, c1).cc == std::vector<CcEvent>{{0, 1, 10}, {1, 64, 50}, {3, 64, 0}});
  // Clearing one controller, then everything.
  f.run("clip.cc", {{"clip", c1}, {"events", json::array()}, {"controller", 64}});
  CHECK(clipOf(f, c1).cc == std::vector<CcEvent>{{0, 1, 10}});
  f.run("clip.cc", {{"clip", c1}, {"events", json::array()}});
  CHECK(clipOf(f, c1).cc.empty());
  // Events past the end make the clip longer.
  f.run("clip.cc", {{"clip", c1}, {"events", events({{6, 11, 90}})}});
  CHECK(clipOf(f, c1).length == 8);

  auto error = expectError([&] { f.run("clip.cc", {{"clip", c1}, {"events", events({{0, 128, 0}})}}); });
  CHECK_THAT(error.hint, ContainsSubstring("controller 0..127"));
  CHECK(expectError([&] { f.run("clip.cc", {{"clip", c1}, {"events", events({{0, 1, 200}})}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("clip.cc", {{"clip", c1}, {"events", events({{-1, 1, 0}})}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("clip.cc", {{"clip", c1}, {"events", events({{0, 1.5, 0}})}}); }).code == errc::invalid);
  error = expectError([&] { f.run("clip.cc", {{"clip", c1}, {"events", json::array({json::array({0, 1})})}}); });
  CHECK_THAT(error.what(), ContainsSubstring("events[0] must be [beat, controller, value]"));
  error = expectError([&] { f.run("clip.cc", {{"clip", c1}, {"events", events({{0, 1, 0}})}, {"controller", 64}}); });
  CHECK_THAT(error.what(), ContainsSubstring("'controller' is 64"));

  const auto bends = [](std::initializer_list<std::array<double, 2>> rows) {
    json out = json::array();
    for (const auto& row : rows) out.push_back(json::array({row[0], row[1]}));
    return out;
  };
  result = f.run("clip.bend", {{"clip", c1}, {"events", bends({{1, 8191}, {0, -8192}})}});
  CHECK(result == json{{"clip", c1}, {"added", 2}, {"removed", 0}, {"bend", 2}});
  CHECK(clipOf(f, c1).bend == std::vector<BendEvent>{{0, -8192}, {1, 8191}});
  f.run("clip.bend", {{"clip", c1}, {"mode", "merge"}, {"events", bends({{1, 0}, {2, 100}})}});
  CHECK(clipOf(f, c1).bend == std::vector<BendEvent>{{0, -8192}, {1, 0}, {2, 100}});
  f.run("clip.bend", {{"clip", c1}, {"events", bends({{0, 0}})}});
  CHECK(clipOf(f, c1).bend == std::vector<BendEvent>{{0, 0}});
  f.run("clip.bend", {{"clip", c1}, {"events", json::array()}});
  CHECK(clipOf(f, c1).bend.empty());
  CHECK(expectError([&] { f.run("clip.bend", {{"clip", c1}, {"events", bends({{0, 8192}})}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("clip.bend", {{"clip", c1}, {"events", bends({{0, 0.5}})}}); }).code == errc::invalid);
}

TEST_CASE("clip commands work inside an atomic batch and undo as one step", "[commands][clip]") {
  CoreFixture f;
  const std::string t1 = addTrack(f);
  const Project before = f.project();
  const json commands = json::array({
      {{"cmd", "clip.write"}, {"params", {{"track", t1}, {"notes", "C4:q E4 G4 C5"}}}},
      {{"cmd", "clip.add"}, {"params", {{"track", t1}, {"start", 4}, {"notes", "kick:q*4"}}}},
      {{"cmd", "marker.add"}, {"params", {{"beat", 0}, {"name", "A"}}}},
  });
  const json results = f.registry.runBatch(f.context, commands, true);
  CHECK(results.size() == 3);
  CHECK(f.project().tracks[0].clips.size() == 2);
  CHECK(f.session.undo());
  CHECK(sameContent(before, f.project()));

  // One bad notation rolls the whole batch back.
  json bad = commands;
  bad[1]["params"]["notes"] = "kick:q*";
  CHECK(expectError([&] { f.registry.runBatch(f.context, bad, true); }).code == errc::invalid);
  CHECK(sameContent(before, f.project()));
}
