#include <algorithm>
#include <cmath>
#include <random>

#include <chrono>

#include <catch2/catch_approx.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "TestSupport.h"
#include "core/notation/Notation.h"
#include "core/notation/PianoRollText.h"

using namespace maxdaw;
using namespace maxdaw::test;
using Catch::Approx;
using Catch::Matchers::ContainsSubstring;
using notation::BarGrid;

namespace {

std::vector<Note> notesOf(const std::string& text, const notation::ParseOptions& options = {}) {
  return notation::parse(text, options).notes;
}

CommandError parseError(const std::string& text) {
  return expectError([&] { notation::parse(text); });
}

// Order that does not depend on tiny time differences.
std::vector<Note> canonical(std::vector<Note> notes) {
  for (auto& note : notes) {
    note.start = std::round(note.start * 1e6) / 1e6;
    note.length = std::round(note.length * 1e6) / 1e6;
  }
  std::sort(notes.begin(), notes.end(), [](const Note& a, const Note& b) {
    if (a.start != b.start) return a.start < b.start;
    if (a.pitch != b.pitch) return a.pitch < b.pitch;
    if (a.length != b.length) return a.length < b.length;
    return a.velocity < b.velocity;
  });
  return notes;
}

bool sameNotes(const std::vector<Note>& a, const std::vector<Note>& b) { return canonical(a) == canonical(b); }

}  // namespace

TEST_CASE("notation: the example of the architecture document", "[notation]") {
  const auto result = notation::parse("C4:q!mf E4 G4 [C4 E4 G4]:h | r:q kick:e hh hh snare");
  const auto& notes = result.notes;
  REQUIRE(notes.size() == 10);
  CHECK(notes[0] == Note{0, 1, 60, 80});
  CHECK(notes[1] == Note{1, 1, 64, 80});
  CHECK(notes[2] == Note{2, 1, 67, 80});
  // The chord: three notes at beat 3, two beats long, sticky velocity.
  CHECK(notes[3] == Note{3, 2, 60, 80});
  CHECK(notes[4] == Note{3, 2, 64, 80});
  CHECK(notes[5] == Note{3, 2, 67, 80});
  // The bar holds five beats, so '|' jumps to beat 8 and says so.
  CHECK(notes[6] == Note{9, 0.5, 36, 80});
  CHECK(notes[7] == Note{9.5, 0.5, 42, 80});
  CHECK(notes[8] == Note{10, 0.5, 42, 80});
  CHECK(notes[9] == Note{10.5, 0.5, 38, 80});
  CHECK(result.cursor == 11);
  REQUIRE(result.warnings.size() == 1);
  CHECK_THAT(result.warnings[0], ContainsSubstring("bar 1 is overfull"));
  CHECK_THAT(result.warnings[0], ContainsSubstring("token 5"));
  CHECK_THAT(result.warnings[0], ContainsSubstring("skipped to beat 8"));
}

TEST_CASE("notation: pitches", "[notation]") {
  CHECK(notesOf("C4")[0].pitch == 60);
  CHECK(notesOf("c4")[0].pitch == 60);
  CHECK(notesOf("C#4")[0].pitch == 61);
  CHECK(notesOf("Db4")[0].pitch == 61);
  CHECK(notesOf("db4")[0].pitch == 61);
  CHECK(notesOf("bb3")[0].pitch == 58);  // B flat, not two flats
  CHECK(notesOf("B3")[0].pitch == 59);
  CHECK(notesOf("Cb4")[0].pitch == 59);
  CHECK(notesOf("B#3")[0].pitch == 60);
  CHECK(notesOf("Fx4")[0].pitch == 67);
  CHECK(notesOf("F##4")[0].pitch == 67);
  CHECK(notesOf("C-1")[0].pitch == 0);
  CHECK(notesOf("G9")[0].pitch == 127);
  CHECK(notesOf("60")[0].pitch == 60);
  CHECK(notesOf("0")[0].pitch == 0);
  CHECK(notesOf("C\xE2\x99\xAF" "4")[0].pitch == 61);  // U+266F sharp
  CHECK(notesOf("B\xE2\x99\xAD" "2")[0].pitch == 46);  // U+266D flat
  CHECK(notesOf("kick")[0].pitch == 36);
  CHECK(notesOf("Snare")[0].pitch == 38);
  CHECK(notesOf("hh ohh crash ride tomh tomm toml clap rim").size() == 9);
  CHECK(notesOf("ride")[0].pitch == 51);  // not a rest
  CHECK(notesOf("rim")[0].pitch == 37);
}

TEST_CASE("notation: durations", "[notation]") {
  const auto lengthOf = [](const std::string& text) { return notesOf(text)[0].length; };
  CHECK(lengthOf("C4") == 1);
  CHECK(lengthOf("C4:w") == 4);
  CHECK(lengthOf("C4:h") == 2);
  CHECK(lengthOf("C4:q") == 1);
  CHECK(lengthOf("C4:e") == 0.5);
  CHECK(lengthOf("C4:s") == 0.25);
  CHECK(lengthOf("C4:t") == 0.125);
  CHECK(lengthOf("C4:q.") == 1.5);
  CHECK(lengthOf("C4:h..") == 3.5);
  CHECK(lengthOf("C4:e3") == Approx(1.0 / 3.0).margin(1e-12));
  CHECK(lengthOf("C4:q3") == Approx(2.0 / 3.0).margin(1e-12));
  CHECK(lengthOf("C4:1.5") == 1.5);
  CHECK(lengthOf("C4:.75") == 0.75);
  CHECK(lengthOf("C4:2/3") == Approx(2.0 / 3.0).margin(1e-12));
  CHECK(lengthOf("C4:h+e") == 2.5);
  CHECK(lengthOf("C4:w+w") == 8);
  CHECK(lengthOf("C4:Q") == 1);
  // The colon may be dropped before a duration letter.
  CHECK(lengthOf("C4h") == 2);
  CHECK(lengthOf("C4e.") == 0.75);
  CHECK(lengthOf("60s") == 0.25);
  CHECK(notation::parse("rh C4").notes[0].start == 2);

  CHECK(notation::parseDuration("q.") == 1.5);
  CHECK(notation::durationText(1.5) == "q.");
  CHECK(notation::durationText(1.0 / 3.0) == "e3");
  CHECK(notation::durationText(4) == "w");
  CHECK(notation::durationText(2.5) == "2.5");
  CHECK(notation::durationText(23.0 / 96.0) == "23/96");
  CHECK(notation::numberText(0.00001) == "0.00001");
  CHECK(expectError([] { notation::parseDuration("x"); }).code == errc::invalid);
}

TEST_CASE("notation: sticky duration and velocity, rests, cursor", "[notation]") {
  auto notes = notesOf("C4:e!30 D4 E4:q F4!ff G4");
  REQUIRE(notes.size() == 5);
  CHECK(notes[1] == Note{0.5, 0.5, 62, 30});
  CHECK(notes[2] == Note{1, 1, 64, 30});
  CHECK(notes[3] == Note{2, 1, 65, 112});
  CHECK(notes[4] == Note{3, 1, 67, 112});

  // Defaults: a quarter note at velocity 100. Either order of the suffixes.
  CHECK(notesOf("C4")[0] == Note{0, 1, 60, 100});
  CHECK(notesOf("C4!96:h")[0] == Note{0, 2, 60, 96});

  // A rest advances and its duration is sticky too.
  notes = notesOf("r:h C4 r D4");
  CHECK(notes[0] == Note{2, 2, 60, 100});
  CHECK(notes[1] == Note{6, 2, 62, 100});
  CHECK(notation::parse("C4 r:h.").end == 4);

  // '~' keeps the cursor; '@' moves it.
  notes = notesOf("C2:w~ E4:q G4 @2 C5 @+1 D5 @-4 B1:e @b2 A1 @b3+1.5 G1");
  CHECK(notes.size() == 8);
  const auto at = [&](int pitch) {
    return std::find_if(notes.begin(), notes.end(), [&](const Note& n) { return n.pitch == pitch; })->start;
  };
  CHECK(at(36) == 0);
  CHECK(at(64) == 0);
  CHECK(at(67) == 1);
  CHECK(at(72) == 2);
  CHECK(at(74) == 4);   // 3 after C5, +1
  CHECK(at(35) == 1);   // 5 - 4
  CHECK(at(33) == 4);   // bar 2
  CHECK(at(31) == 9.5); // bar 3 + 1.5

  // Chords: member velocities are local, the chord's velocity is sticky.
  notes = notesOf("[C4 E4!60 G4]:h!90 A4");
  CHECK(notes[0] == Note{0, 2, 60, 90});
  CHECK(notes[1] == Note{0, 2, 64, 60});
  CHECK(notes[2] == Note{0, 2, 67, 90});
  CHECK(notes[3] == Note{2, 2, 69, 90});
  CHECK(notesOf("[C4 c4 60]").size() == 1);  // the same pitch three times is one note
  CHECK(notesOf("[C4 E4]~ G4")[2].start == 0);
  CHECK(notesOf("C4,E4,G4").size() == 3);    // commas are whitespace
  CHECK(notesOf("").empty());
  CHECK(notesOf("  \n\t ").empty());
}

TEST_CASE("notation: repeats and groups", "[notation]") {
  auto notes = notesOf("hh:e*8");
  REQUIRE(notes.size() == 8);
  CHECK(notes[7] == Note{3.5, 0.5, 42, 100});

  notes = notesOf("(kick:e hh snare hh)*2 | [kick crash]:q");
  REQUIRE(notes.size() == 10);
  CHECK(notes[4] == Note{2, 0.5, 36, 100});
  CHECK(notes[8].start == 4);
  CHECK(notes[9].start == 4);

  // As if written out: the second pass starts with the sticky values of the first.
  notes = notesOf("(C4 D4:e)*2");
  CHECK(notes[2] == Note{1.5, 0.5, 60, 100});
  CHECK(notesOf("((C4:s)*2 D4:e)*3 E4").size() == 10);
  CHECK(notesOf("(C4:q r)*2")[1].start == 2);
  CHECK(notation::parse("r:q*3").end == 3);
  CHECK(notesOf("[C4 E4]:e*4").size() == 8);
}

TEST_CASE("notation: bar lines", "[notation]") {
  // Mid-bar: advance to the next bar line. On a line: nothing.
  auto result = notation::parse("C4:q | D4:w | E4");
  CHECK(result.notes[1].start == 4);
  CHECK(result.notes[2].start == 8);
  CHECK(result.warnings.empty());

  // A leading bar line and a bar line after a full bar are no-ops.
  CHECK(notesOf("| C4:w | D4")[1].start == 4);
  // '| |' skips one empty bar; so does '||'.
  CHECK(notesOf("C4:w | | D4")[1].start == 8);
  CHECK(notesOf("C4:w || D4")[1].start == 8);
  CHECK(notesOf("C4:q | | | D4")[1].start == 12);

  // Triplets add up to exactly one bar: the bar line is a no-op, not a skip.
  result = notation::parse("C4:e3*12 | D4:q");
  CHECK(result.notes[12].start == 4);
  CHECK(result.warnings.empty());

  // A whole number of bars may be filled by one long note.
  result = notation::parse("C4:8 | D4");
  CHECK(result.notes[1].start == 8);
  CHECK(result.warnings.empty());

  // Overfull bar: the '|' still advances, and the result says what happened.
  result = notation::parse("C4:q D4 E4 F4 G4 | A4");
  CHECK(result.notes[5].start == 8);
  REQUIRE(result.warnings.size() == 1);
  CHECK_THAT(result.warnings[0], ContainsSubstring("bar 1 is overfull"));
  CHECK_THAT(result.warnings[0], ContainsSubstring("column 18"));
  result = notation::parse("C4:w | D4:h. E4:h | F4");
  REQUIRE(result.warnings.size() == 1);
  CHECK_THAT(result.warnings[0], ContainsSubstring("bar 2 is overfull"));

  // '@' starts a fresh count.
  CHECK(notation::parse("C4:w D4:h @8 E4:w | F4").warnings.empty());

  // Other metres and clips that start inside a bar.
  notation::ParseOptions waltz;
  waltz.grid = BarGrid::uniform(3);
  CHECK(notesOf("C4:q | D4", waltz)[1].start == 3);
  notation::ParseOptions offset;
  offset.grid = BarGrid::uniform(4, 1);  // bar lines at 1, 5, 9 of the clip
  CHECK(notesOf("C4:q | D4 | E4", offset)[1].start == 1);
  CHECK(notesOf("C4:q | D4 | E4", offset)[2].start == 5);
  CHECK(notesOf("@b2 C4 @b3 D4", offset)[0].start == 1);
  CHECK(notesOf("@b2 C4 @b3 D4", offset)[1].start == 5);

  // Time-signature changes come from the project.
  Project project;
  project.timeSig = {{0, 4, 4}, {8, 3, 4}};
  notation::ParseOptions mixed;
  mixed.grid = BarGrid::forClip(project, 4);  // the clip starts at bar 2
  const auto notes = notesOf("C4:q | D4 | E4 | F4", mixed);
  CHECK(notes[1].start == 4);   // project beat 8
  CHECK(notes[2].start == 7);   // 3/4 from here on
  CHECK(notes[3].start == 10);
}

TEST_CASE("notation: errors say where, what and how to fix it", "[notation]") {
  auto error = parseError("C4:q H4 E4");
  CHECK(error.code == errc::invalid);
  CHECK_THAT(error.what(), ContainsSubstring("token 2 'H4' (column 6)"));
  CHECK_THAT(error.what(), ContainsSubstring("unknown note or drum name 'H4'"));
  CHECK_THAT(error.what(), ContainsSubstring("Near: \"C4:q H4 E4\""));
  CHECK_THAT(error.hint, ContainsSubstring("Expected a note (C4, F#3, Bb2)"));

  error = parseError("C4 D:q");
  CHECK_THAT(error.what(), ContainsSubstring("token 2"));
  CHECK_THAT(error.what(), ContainsSubstring("has no octave"));
  CHECK_THAT(error.hint, ContainsSubstring("C4 is middle C"));

  error = parseError("kik:e");
  CHECK_THAT(error.hint, ContainsSubstring("Did you mean 'kick'"));

  error = parseError("Cmaj7:h");
  CHECK_THAT(error.what(), ContainsSubstring("is not a note"));
  CHECK_THAT(error.hint, ContainsSubstring("music.chord"));

  error = parseError("c'4");
  CHECK_THAT(error.hint, ContainsSubstring("Octaves are numbers"));

  error = parseError("C4:x");
  CHECK_THAT(error.what(), ContainsSubstring("'x' is not a duration"));
  CHECK_THAT(error.what(), ContainsSubstring("column 3"));
  CHECK_THAT(error.hint, ContainsSubstring("w h q e s t"));

  error = parseError("C4:q3x");
  CHECK_THAT(error.what(), ContainsSubstring("unexpected 'x'"));
  CHECK_THAT(parseError("C4:0").what(), ContainsSubstring("greater than 0"));
  CHECK_THAT(parseError("C4::q").what(), ContainsSubstring("duration is missing"));
  CHECK_THAT(parseError("C4:q:h").what(), ContainsSubstring("two durations"));

  error = parseError("C4!200");
  CHECK_THAT(error.what(), ContainsSubstring("velocity 200 is outside 1..127"));
  CHECK_THAT(parseError("C4!0").what(), ContainsSubstring("outside 1..127"));
  CHECK_THAT(parseError("C4!loud").what(), ContainsSubstring("unknown velocity 'loud'"));
  CHECK_THAT(parseError("C4!loud").hint, ContainsSubstring("!mf"));

  // A number without a colon is never silently taken as a duration.
  error = parseError("C4 r2");
  CHECK_THAT(error.what(), ContainsSubstring("unexpected '2' after the pitch"));
  CHECK_THAT(error.hint, ContainsSubstring("needs a colon"));
  CHECK_THAT(parseError("C4 1.5").what(), ContainsSubstring("unexpected '.5'"));
  CHECK_THAT(parseError("128").what(), ContainsSubstring("outside 0..127"));
  CHECK_THAT(parseError("C10").what(), ContainsSubstring("outside the MIDI range"));
  CHECK_THAT(parseError("C-2").what(), ContainsSubstring("outside the MIDI range"));

  error = parseError("C4 [E4 G4");
  CHECK_THAT(error.what(), ContainsSubstring("token 2 '[' (column 4)"));
  CHECK_THAT(error.what(), ContainsSubstring("never closed"));
  error = parseError("[C4:q E4]");
  CHECK_THAT(error.what(), ContainsSubstring("inside a chord cannot have its own duration"));
  CHECK_THAT(error.hint, ContainsSubstring("C2:w~"));
  CHECK_THAT(parseError("[]:q").what(), ContainsSubstring("empty chord"));
  CHECK_THAT(parseError("C4 ]").what(), ContainsSubstring("without a matching '['"));

  error = parseError("C4 @-2");
  CHECK_THAT(error.what(), ContainsSubstring("before the start of the clip"));
  CHECK_THAT(parseError("@x").what(), ContainsSubstring("expected a beat number"));
  CHECK_THAT(parseError("@b0").what(), ContainsSubstring("bar number"));

  CHECK_THAT(parseError("(C4 D4").what(), ContainsSubstring("group is never closed"));
  CHECK_THAT(parseError("C4 )").what(), ContainsSubstring("without a matching '('"));
  CHECK_THAT(parseError("(C4)*0").what(), ContainsSubstring("repeat count"));
  CHECK_THAT(parseError("C4*0").what(), ContainsSubstring("repeat count"));
  CHECK_THAT(parseError("C4*2000").what(), ContainsSubstring("repeat count"));
  CHECK_THAT(parseError("C4~*2").what(), ContainsSubstring("'~' must be the last character"));
  CHECK_THAT(parseError("r!mf").what(), ContainsSubstring("rest cannot have a velocity"));
  CHECK_THAT(parseError("r~").what(), ContainsSubstring("rest cannot be held"));
  CHECK_THAT(parseError("((((((((((C4))))))))))").what(), ContainsSubstring("nested"));
  CHECK_THAT(parseError("((((C4*1000)*1000)*1000)*1000)*1000").what(), ContainsSubstring("more than"));
  // Work that writes no note counts too: nested empty groups and repeated rests fail fast
  // instead of keeping the host busy for minutes.
  const auto started = std::chrono::steady_clock::now();
  CHECK_THAT(parseError("(((()*1000)*1000)*1000)*10 C4").what(), ContainsSubstring("expand to more than"));
  CHECK_THAT(parseError("((((()*1000)*1000)*1000)*1000)*1000 C4").what(), ContainsSubstring("expand to more than"));
  CHECK_THAT(parseError("((r:t*1000)*1000)*1000 C4").what(), ContainsSubstring("expand to more than"));
  CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds(5));
  // The cursor never passes the parser's beat limit.
  error = parseError("(r:1000000*10)*2 C4");
  CHECK_THAT(error.what(), ContainsSubstring("would pass beat 10000000"));
  CHECK(notation::parse("r:1000000*10").cursor == 1.0e7);

  // The window around the problem is cut out of long input.
  const std::string longText = std::string(200, ' ') + "C4 D4 E4 Q9 F4 G4 A4 B4 C5 D5 E5 F5 G5 A5 B5";
  error = parseError(longText);
  CHECK_THAT(error.what(), ContainsSubstring("(column 210)"));
  CHECK_THAT(error.what(), ContainsSubstring("Near: \"..."));
  CHECK(std::string(error.what()).size() < 220);
}

TEST_CASE("notation: the printer writes short canonical text", "[notation]") {
  CHECK(notation::print({}) == "");
  CHECK(notation::print({{0, 1, 60, 100}, {1, 1, 64, 100}, {2, 1, 67, 100}, {3, 1, 72, 100},
                         {4, 2, 60, 100}, {4, 2, 64, 100}, {4, 2, 67, 100}}) == "C4 E4 G4 C5 | [C4 E4 G4]:h");
  // Sticky values are not repeated; a change is written once.
  CHECK(notation::print({{0, 0.5, 60, 80}, {0.5, 0.5, 62, 80}, {1, 1, 64, 96}, {2, 1, 65, 96}}) == "C4:e!80 D4 E4:q!96 F4");
  // Rests fill gaps inside a bar, bar lines cross to the next one, '@' jumps far.
  CHECK(notation::print({{1, 1, 60, 100}}) == "r C4");
  CHECK(notation::print({{0, 1, 60, 100}, {1.5, 0.5, 62, 100}}) == "C4 r:e D4");
  CHECK(notation::print({{0, 1, 60, 100}, {4, 1, 62, 100}}) == "C4 | D4");
  CHECK(notation::print({{0, 1, 60, 100}, {9, 1, 62, 100}}) == "C4 | | r D4");
  CHECK(notation::print({{0, 4, 60, 100}, {8, 1, 62, 100}}) == "C4:w | | D4:q");
  CHECK(notation::print({{8, 1, 60, 100}}) == "@8 C4");
  CHECK(notation::print({{0, 1, 60, 100}, {40, 1, 62, 100}}) == "C4 @40 D4");
  // A note ringing across a bar line: no bar check that would fail, a jump instead.
  CHECK(notation::print({{0, 6, 60, 100}, {9, 1, 62, 100}}) == "C4:w. @8 r:q D4");
  // Repeats.
  notation::PrintOptions drums;
  drums.drums = true;
  std::vector<Note> hats;
  for (int i = 0; i < 16; ++i) hats.push_back({i * 0.5, 0.5, 42, 100});
  CHECK(notation::print(hats, drums) == "hh:e*8 | hh*8");
  CHECK(notation::print({{0, 1, 36, 100}, {0, 1, 49, 110}, {1, 1, 38, 100}}, drums) == "[kick crash!110] snare");
  CHECK(notation::print({{0, 1, 36, 100}, {1, 1, 25, 100}}, drums) == "kick C#1");
  // Polyphony: one voice per line, the top line first.
  CHECK(notation::print({{0, 4, 36, 100}, {0, 1, 64, 100}, {1, 1, 67, 100}, {2, 1, 72, 100}, {3, 1, 76, 100}}) ==
        "E4 G4 C5 E5\n@0 C2:w");
  // Two identical notes cannot share a chord; the copy becomes its own voice.
  CHECK(notation::print({{0, 1, 60, 100}, {0, 1, 60, 100}}) == "C4\n@0 C4");
  // Uncommon lengths: fractions for grid values, exact decimals otherwise.
  CHECK(notation::print({{0, 1.0 / 3.0, 60, 100}, {1.0 / 3.0, 23.0 / 96.0, 62, 100}}) == "C4:e3 D4:23/96");
  notation::PrintOptions flats;
  flats.flats = true;
  CHECK(notation::print({{0, 1, 61, 100}}, flats) == "Db4");
  // Three-four time.
  notation::PrintOptions waltz;
  waltz.grid = BarGrid::uniform(3);
  CHECK(notation::print({{0, 3, 60, 100}, {3, 3, 62, 100}}, waltz) == "C4:h. | D4");
}

TEST_CASE("notation: print and parse round-trip over generated note sets", "[notation][property]") {
  const std::vector<double> lengths = {0.125, 0.25, 0.5, 1, 1.5, 2, 3, 4, 0.75, 1.0 / 3.0, 2.0 / 3.0,
                                       1.0 / 6.0, 2.5, 115.0 / 480.0, 0.1, 6, 0.3337};
  const std::vector<double> steps = {0.25, 0.5, 1.0 / 3.0, 0.125, 1.0 / 6.0, 1.0, 1.0 / 480.0, 0.0731};
  const std::vector<int> velocities = {100, 100, 80, 64, 127, 1};
  struct GridCase {
    BarGrid grid;
    const char* name;
  };
  Project mixedProject;
  mixedProject.timeSig = {{0, 4, 4}, {8, 7, 8}, {22, 3, 4}};
  const std::vector<GridCase> grids = {{BarGrid::uniform(4), "4/4"},
                                       {BarGrid::uniform(3), "3/4"},
                                       {BarGrid::uniform(3.5), "7/8"},
                                       {BarGrid::uniform(4, 1.5), "4/4 starting mid-bar"},
                                       {BarGrid::forClip(mixedProject, 2), "mixed metres"}};

  int checked = 0;
  for (unsigned seed = 1; seed <= 240; ++seed) {
    std::mt19937 random(seed);
    const auto pick = [&](std::size_t count) { return static_cast<std::size_t>(random() % count); };
    const GridCase& gridCase = grids[seed % grids.size()];
    const double step = steps[pick(steps.size())];
    const std::size_t count = 1 + pick(seed % 7 == 0 ? 120 : 24);
    const int pitchSpan = seed % 3 == 0 ? 4 : 40;  // narrow spans force unisons and chords
    const bool drums = seed % 5 == 0;

    std::vector<Note> notes;
    for (std::size_t i = 0; i < count; ++i) {
      Note note;
      note.start = step * static_cast<double>(pick(seed % 4 == 0 ? 400 : 48));
      note.length = lengths[pick(lengths.size())];
      note.pitch = (drums ? 35 : 48) + static_cast<int>(pick(static_cast<std::size_t>(pitchSpan)));
      note.velocity = seed % 2 == 0 ? velocities[pick(velocities.size())] : 1 + static_cast<int>(pick(127));
      notes.push_back(note);
    }

    notation::PrintOptions printOptions;
    printOptions.grid = gridCase.grid;
    printOptions.drums = drums;
    printOptions.flats = seed % 11 == 0;
    notation::ParseOptions parseOptions;
    parseOptions.grid = gridCase.grid;

    const std::string text = notation::print(notes, printOptions);
    INFO("seed " << seed << " (" << gridCase.name << "): " << text);
    notation::ParseResult parsed;
    REQUIRE_NOTHROW(parsed = notation::parse(text, parseOptions));
    REQUIRE(parsed.notes.size() == notes.size());
    REQUIRE(sameNotes(parsed.notes, notes));
    // The printer never writes a bar line that would be reported as overfull.
    REQUIRE(parsed.warnings.empty());
    // Canonical: printing what was read gives the same text again.
    REQUIRE(notation::print(parsed.notes, printOptions) == text);
    ++checked;
  }
  CHECK(checked == 240);
}

TEST_CASE("notation: hand-written text survives a parse/print/parse cycle", "[notation][property]") {
  const std::vector<std::string> samples = {
      "C4:q!mf E4 G4 [C4 E4 G4]:h | r:q kick:e hh hh snare",
      "(kick:e hh snare hh)*4 | [kick crash]:q hh:e*6",
      "C2:w~ E4:q G4 C5 E5 | G1:w~ [D4 G4 B4]:h r",
      "E5:e3 D5 C5 B4:q. A4:e | G4:h+e F4:s E4 @0 [A2 E3]:w | [E2 B2]",
      "@b3 C4:t*16 | D4:2/3 E4 F4 @1.25 G6:0.1!1",
      "bb3 Db4 F#4 Cb5 B#2 60 61:s 127!127",
  };
  for (const auto& sample : samples) {
    INFO(sample);
    const auto first = notation::parse(sample);
    const std::string printed = notation::print(first.notes);
    const auto second = notation::parse(printed);
    CHECK(sameNotes(first.notes, second.notes));
    CHECK(notation::print(second.notes) == printed);
  }
}

TEST_CASE("notation: snapBeat keeps grid sums exact", "[notation]") {
  double sum = 0;
  for (int i = 0; i < 12; ++i) sum = notation::snapBeat(sum + (0.5 * 2.0 / 3.0));
  CHECK(sum == 4.0);
  CHECK(notation::snapBeat(1.0 / 3.0) == 320.0 / 960.0);
  CHECK(notation::snapBeat(0.1234567) == 0.1234567);  // off the grid: untouched
}

TEST_CASE("ASCII piano roll", "[notation][pianoroll]") {
  const std::vector<Note> notes = {{0, 1, 60, 100}, {1, 1, 64, 100}, {2, 2, 67, 100}};
  notation::PianoRollOptions options;
  options.end = 4;
  const std::string expected = std::string("beats 0-4, 1 column = 0.25 beat, O = note start, - = sustain, | = bar line\n") +
                               "     |1\n" +
                               "G4   |........O-------|\n" +
                               "E4   |....O---........|\n" +
                               "C4   |O---............|\n";
  CHECK(notation::renderPianoRoll(notes, options) == expected);

  // Two bars, coarser grid, bar numbers of the project, drum names.
  notation::PianoRollOptions drums;
  drums.end = 8;
  drums.step = 0.5;
  drums.firstBar = 5;
  drums.drums = true;
  const std::string kit = notation::renderPianoRoll({{0, 0.5, 36, 100}, {2, 0.5, 38, 100}, {4, 0.5, 36, 100}, {6, 0.5, 38, 100},
                                                     {0, 0.5, 42, 100}, {1, 0.5, 42, 100}},
                                                    drums);
  CHECK_THAT(kit, ContainsSubstring("      |5       |6\n"));
  CHECK_THAT(kit, ContainsSubstring("hh    |O.O.....|........|\n"));
  CHECK_THAT(kit, ContainsSubstring("snare |....O...|....O...|\n"));
  CHECK_THAT(kit, ContainsSubstring("kick  |O.......|O.......|\n"));

  // A window into the clip, and automatic coarsening for long ranges.
  notation::PianoRollOptions window;
  window.start = 2;
  window.end = 4;
  const std::string part = notation::renderPianoRoll(notes, window);
  CHECK_THAT(part, ContainsSubstring("beats 2-4"));
  CHECK_THAT(part, ContainsSubstring("G4    O-------|\n"));
  CHECK_THAT(part, !ContainsSubstring("C4"));

  notation::PianoRollOptions wide;
  wide.end = 400;
  const std::string coarse = notation::renderPianoRoll(notes, wide);
  CHECK_THAT(coarse, ContainsSubstring("1 column = 4 beat"));

  CHECK(notation::renderPianoRoll({}, {}) == "(no notes)\n");
  notation::PianoRollOptions empty;
  empty.end = 4;
  CHECK_THAT(notation::renderPianoRoll({}, empty), ContainsSubstring("(no notes in this range)"));
}
