#include <catch2/catch_approx.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "TestSupport.h"
#include "core/music/Theory.h"
#include "core/notation/Notation.h"

using namespace maxdaw;
using namespace maxdaw::test;
using Catch::Approx;
using Catch::Matchers::ContainsSubstring;

TEST_CASE("note names and numbers", "[music]") {
  CHECK(music::noteName(60) == "C4");
  CHECK(music::noteName(61) == "C#4");
  CHECK(music::noteName(61, true) == "Db4");
  CHECK(music::noteName(0) == "C-1");
  CHECK(music::noteName(127) == "G9");
  CHECK(music::noteName(21) == "A0");
  for (int pitch = 0; pitch <= 127; ++pitch) {
    INFO(pitch);
    const auto sharp = music::parseNoteName(music::noteName(pitch));
    const auto flat = music::parseNoteName(music::noteName(pitch, true));
    REQUIRE(sharp.has_value());
    REQUIRE(flat.has_value());
    CHECK(sharp->pitch == pitch);
    CHECK(flat->pitch == pitch);
  }
  CHECK(music::parseNoteName("cb4")->pitch == 59);  // the octave belongs to the letter
  CHECK(music::parseNoteName("B#3")->pitch == 60);
  CHECK_FALSE(music::parseNoteName("H2").has_value());
  CHECK_FALSE(music::parseNoteName("C").has_value());
  CHECK_FALSE(music::parseNoteName("").has_value());
  CHECK(music::parsePitchClass("F#")->pitchClass == 6);
  CHECK(music::parsePitchClass("gb")->pitchClass == 6);
  CHECK(music::pitchToHz(69) == Approx(440.0));
  CHECK(music::pitchToHz(60) == Approx(261.6256).margin(1e-3));
}

TEST_CASE("GM drum map and program names", "[music]") {
  CHECK(music::drumPitch("kick") == 36);
  CHECK(music::drumPitch("SNARE") == 38);
  CHECK(music::drumPitch("hh") == 42);
  CHECK(music::drumPitch("ohh") == 46);
  CHECK(music::drumPitch("crash") == 49);
  CHECK(music::drumPitch("ride") == 51);
  CHECK(music::drumPitch("tomh") == 50);
  CHECK(music::drumPitch("tomm") == 47);
  CHECK(music::drumPitch("toml") == 45);
  CHECK(music::drumPitch("clap") == 39);
  CHECK(music::drumPitch("rim") == 37);
  CHECK(music::drumPitch("bd") == 36);  // alias
  CHECK_FALSE(music::drumPitch("cowbell-solo").has_value());
  CHECK(std::string(music::drumNameForPitch(36)) == "kick");
  CHECK(music::drumNameForPitch(1) == nullptr);
  // Every name the printer may write is read back to the same pitch.
  for (int pitch = 0; pitch <= 127; ++pitch)
    if (const char* name = music::drumNameForPitch(pitch)) CHECK(music::drumPitch(name) == pitch);
  for (const auto& drum : music::drumNames()) CHECK(notation::parse(drum.name).notes[0].pitch == drum.pitch);

  CHECK(std::string(music::gmPercussionName(38)) == "Acoustic Snare");
  CHECK(std::string(music::gmProgramName(0)) == "Acoustic Grand Piano");
  CHECK(std::string(music::gmProgramName(127)) == "Gunshot");
  CHECK(music::gmProgramName(128) == nullptr);
  CHECK(music::gmProgramName(-1) == nullptr);
}

TEST_CASE("scales", "[music]") {
  using Names = std::vector<std::string>;
  CHECK(music::parseScale("C major").notes == Names{"C", "D", "E", "F", "G", "A", "B"});
  CHECK(music::parseScale("C").notes == Names{"C", "D", "E", "F", "G", "A", "B"});
  CHECK(music::parseScale("D minor").notes == Names{"D", "E", "F", "G", "A", "Bb", "C"});
  CHECK(music::parseScale("Dm").type == "minor");
  CHECK(music::parseScale("F# major").notes == Names{"F#", "G#", "A#", "B", "C#", "D#", "E#"});
  CHECK(music::parseScale("Eb major").notes == Names{"Eb", "F", "G", "Ab", "Bb", "C", "D"});
  CHECK(music::parseScale("A harmonic minor").notes == Names{"A", "B", "C", "D", "E", "F", "G#"});
  CHECK(music::parseScale("d dorian").notes == Names{"D", "E", "F", "G", "A", "B", "C"});
  CHECK(music::parseScale("A minor pentatonic").notes.size() == 5);
  CHECK(music::parseScale("C major").intervals == std::vector<int>{0, 2, 4, 5, 7, 9, 11});
  CHECK(music::diatonicTriads(music::parseScale("C major")) == Names{"C", "Dm", "Em", "F", "G", "Am", "Bdim"});
  CHECK(music::diatonicTriads(music::parseScale("A minor")) == Names{"Am", "Bdim", "C", "Dm", "Em", "F", "G"});
  CHECK(music::diatonicTriads(music::parseScale("A minor pentatonic")).empty());
  CHECK(music::scaleTypes().size() >= 15);

  auto error = expectError([] { music::parseScale("C wobble"); });
  CHECK(error.code == errc::invalid);
  CHECK_THAT(error.hint, ContainsSubstring("dorian"));
  CHECK(expectError([] { music::parseScale("H major"); }).code == errc::invalid);
  CHECK(expectError([] { music::parseScale(""); }).code == errc::invalid);
}

TEST_CASE("chords", "[music]") {
  using Names = std::vector<std::string>;
  using Pitches = std::vector<int>;
  CHECK(music::parseChord("C").notes == Names{"C", "E", "G"});
  CHECK(music::parseChord("Am").notes == Names{"A", "C", "E"});
  CHECK(music::parseChord("Cmaj7").notes == Names{"C", "E", "G", "B"});
  CHECK(music::parseChord("G7").notes == Names{"G", "B", "D", "F"});
  CHECK(music::parseChord("F#m7b5").notes == Names{"F#", "A", "C", "E"});
  CHECK(music::parseChord("Bbm").notes == Names{"Bb", "Db", "F"});
  CHECK(music::parseChord("Cdim7").notes == Names{"C", "Eb", "Gb", "Bbb"});
  CHECK(music::parseChord("Gsus4").notes == Names{"G", "C", "D"});
  CHECK(music::parseChord("eb").root == "Eb");  // a lower-case root is still a root, not a quality

  CHECK(music::chordPitches(music::parseChord("C")) == Pitches{60, 64, 67});
  CHECK(music::chordPitches(music::parseChord("C"), 3) == Pitches{48, 52, 55});
  CHECK(music::chordPitches(music::parseChord("C"), 4, 1) == Pitches{64, 67, 72});
  CHECK(music::chordPitches(music::parseChord("C"), 4, 2) == Pitches{67, 72, 76});
  CHECK(music::chordPitches(music::parseChord("Am7"), 3) == Pitches{57, 60, 64, 67});
  // A slash bass goes below the root.
  const auto slash = music::chordPitches(music::parseChord("C/E"), 4);
  REQUIRE(slash.size() >= 3);
  CHECK(slash.front() == 52);
  CHECK(music::parseChord("C/E").name == "C/E");
  CHECK(music::chordQualities().size() >= 25);

  auto error = expectError([] { music::parseChord("Cwobble"); });
  CHECK(error.code == errc::invalid);
  CHECK_THAT(error.hint, ContainsSubstring("maj7"));
  CHECK(expectError([] { music::parseChord("H7"); }).code == errc::invalid);
  CHECK(expectError([] { music::parseChord(""); }).code == errc::invalid);
}

TEST_CASE("music.* commands", "[commands][music]") {
  CoreFixture f;
  json result = f.run("music.scale", {{"key", "D minor"}});
  CHECK(result["key"] == "D minor");
  CHECK(result["notes"] == json::array({"D", "E", "F", "G", "A", "Bb", "C"}));
  CHECK(result["pitchClasses"] == json::array({2, 4, 5, 7, 9, 10, 0}));
  CHECK(result["pitches"] == json::array({62, 64, 65, 67, 69, 70, 72, 74}));
  CHECK(result["chords"][0] == "Dm");
  // The notation field can be pasted straight into clip.write.
  CHECK(notation::parse(result["notation"].get<std::string>()).notes.size() == 8);
  CHECK(f.run("music.scale", {{"key", "C major"}, {"octave", 2}})["pitches"][0] == 36);
  CHECK(expectError([&] { f.run("music.scale", {{"key", "C nonsense"}}); }).code == errc::invalid);

  result = f.run("music.chord", {{"name", "F#m7b5"}});
  CHECK(result["notes"] == json::array({"F#", "A", "C", "E"}));
  CHECK(result["pitches"] == json::array({66, 69, 72, 76}));
  const auto chord = notation::parse(result["notation"].get<std::string>()).notes;
  REQUIRE(chord.size() == 4);
  CHECK(chord[3].start == 0);  // one chord token
  CHECK(f.run("music.chord", {{"name", "C"}, {"octave", 3}, {"inversion", 1}})["pitches"] == json::array({52, 55, 60}));
  CHECK(f.run("music.chord", {{"name", "C"}})["quality"] == "major");
  CHECK(expectError([&] { f.run("music.chord", {{"name", "Xyz"}}); }).code == errc::invalid);

  result = f.run("music.note", {{"note", "C#4"}});
  CHECK(result["number"] == 61);
  CHECK(result["name"] == "C#4");
  CHECK(result["flat"] == "Db4");
  CHECK(result["hz"] == 277.18);
  CHECK(f.run("music.note", {{"note", 69}})["name"] == "A4");
  CHECK(f.run("music.note", {{"note", "36"}})["drum"] == "kick");
  CHECK(f.run("music.note", {{"note", "snare"}})["number"] == 38);
  CHECK_FALSE(f.run("music.note", {{"note", "C4"}}).contains("flat"));
  CHECK(expectError([&] { f.run("music.note", {{"note", "H4"}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("music.note", {{"note", 128}}); }).code == errc::invalid);

  result = f.run("music.drums");
  CHECK(result["drums"].size() >= 13);
  CHECK(result["drums"].size() <= music::drumNames().size());
  bool kick = false;
  for (const auto& drum : result["drums"]) kick = kick || (drum["name"] == "kick" && drum["pitch"] == 36 && drum["note"] == "C2");
  CHECK(kick);
  CHECK(result["aliases"].is_object());

  CHECK(f.run("music.programs")["programs"].size() == 128);
  result = f.run("music.programs", {{"query", "PIANO"}});
  CHECK(result["programs"].size() >= 6);
  CHECK(result["programs"][0] == json{{"program", 0}, {"name", "Acoustic Grand Piano"}});
  CHECK(f.run("music.programs", {{"query", "zzzz"}})["programs"].empty());

  CHECK(f.run("music.duration", {{"value", "q."}}) == json{{"beats", 1.5}, {"notation", "q."}});
  CHECK(f.run("music.duration", {{"value", "e3"}})["beats"].get<double>() == Approx(1.0 / 3.0));
  CHECK(f.run("music.duration", {{"value", "0.75"}})["notation"] == "e.");
  CHECK(expectError([&] { f.run("music.duration", {{"value", "zz"}}); }).code == errc::invalid);

  // None of them touches the project.
  for (const char* name : {"music.scale", "music.chord", "music.note", "music.drums", "music.programs", "music.duration"})
    CHECK_FALSE(f.registry.find(name)->mutates);
  CHECK(f.session.undoLabels().empty());
}

TEST_CASE("every music-module command is registered with help that fits", "[commands][music]") {
  CoreFixture f;
  const std::vector<std::string> expected = {
      "clip.add", "clip.remove", "clip.list", "clip.get", "clip.show", "clip.set", "clip.duplicate", "clip.split",
      "clip.write", "clip.quantize", "clip.transpose", "clip.humanize", "clip.velocity", "clip.cc", "clip.bend",
      "note.add", "note.remove", "note.set", "note.move", "note.resize",
      "tempo.set", "tempo.remove", "tempo.list", "timesig.set", "timesig.remove", "timesig.list",
      "marker.add", "marker.set", "marker.remove", "marker.list", "loop.set",
      "send.add", "send.set", "send.remove", "send.list",
      "automation.set", "automation.add", "automation.clear", "automation.list",
      "midi.import", "midi.export",
      "music.scale", "music.chord", "music.note", "music.drums", "music.programs", "music.duration"};
  for (const auto& name : expected) {
    INFO(name);
    const CommandSpec* spec = f.registry.find(name);
    REQUIRE(spec != nullptr);
    CHECK_FALSE(spec->summary.empty());
    CHECK(spec->summary.size() <= 80);
    CHECK_FALSE(spec->examples.empty());
    const bool reads = name.ends_with(".list") || name.ends_with(".get") || name.ends_with(".show") ||
                       name.starts_with("music.") || name == "midi.export";
    CHECK(spec->mutates == !reads);
  }
}
