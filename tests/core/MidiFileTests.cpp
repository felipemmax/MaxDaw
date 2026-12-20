#include <catch2/catch_approx.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "TestSupport.h"
#include "core/midi/MidiFile.h"

using namespace maxdaw;
using namespace maxdaw::test;
using Catch::Approx;
using Catch::Matchers::ContainsSubstring;

namespace {

// Builds a Standard MIDI File by hand, so the reader is checked against the format
// itself and not only against our own writer.
class SmfBuilder {
 public:
  explicit SmfBuilder(int format, int division = 480) : format_(format), division_(division) {}

  SmfBuilder& track() {
    tracks_.emplace_back();
    return *this;
  }
  SmfBuilder& delta(unsigned ticks) {
    std::vector<std::uint8_t> bytes{static_cast<std::uint8_t>(ticks & 0x7f)};
    while ((ticks >>= 7) != 0) bytes.insert(bytes.begin(), static_cast<std::uint8_t>((ticks & 0x7f) | 0x80));
    append(bytes);
    return *this;
  }
  SmfBuilder& bytes(std::initializer_list<int> values) {
    for (const int value : values) tracks_.back().push_back(static_cast<std::uint8_t>(value));
    return *this;
  }
  SmfBuilder& meta(int type, const std::string& text) {
    bytes({0xff, type, static_cast<int>(text.size())});
    for (const char c : text) tracks_.back().push_back(static_cast<std::uint8_t>(c));
    return *this;
  }
  SmfBuilder& tempo(double bpm) {
    const auto micros = static_cast<unsigned>(60000000.0 / bpm + 0.5);
    return bytes({0xff, 0x51, 3, static_cast<int>((micros >> 16) & 0xff), static_cast<int>((micros >> 8) & 0xff),
                  static_cast<int>(micros & 0xff)});
  }
  SmfBuilder& timeSig(int num, int denPower) { return bytes({0xff, 0x58, 4, num, denPower, 24, 8}); }
  SmfBuilder& noteOn(int channel, int pitch, int velocity) { return bytes({0x90 | (channel - 1), pitch, velocity}); }
  SmfBuilder& noteOff(int channel, int pitch) { return bytes({0x80 | (channel - 1), pitch, 0}); }
  SmfBuilder& end() { return bytes({0xff, 0x2f, 0}); }

  std::vector<std::uint8_t> build() const {
    std::vector<std::uint8_t> out = {'M', 'T', 'h', 'd', 0, 0, 0, 6};
    push16(out, format_);
    push16(out, static_cast<int>(tracks_.size()));
    push16(out, division_);
    for (const auto& track : tracks_) {
      out.insert(out.end(), {'M', 'T', 'r', 'k'});
      const auto size = static_cast<unsigned>(track.size());
      for (const int shift : {24, 16, 8, 0}) out.push_back(static_cast<std::uint8_t>((size >> shift) & 0xff));
      out.insert(out.end(), track.begin(), track.end());
    }
    return out;
  }

 private:
  static void push16(std::vector<std::uint8_t>& out, int value) {
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xff));
    out.push_back(static_cast<std::uint8_t>(value & 0xff));
  }
  void append(const std::vector<std::uint8_t>& bytes) {
    tracks_.back().insert(tracks_.back().end(), bytes.begin(), bytes.end());
  }

  int format_;
  int division_;
  std::vector<std::vector<std::uint8_t>> tracks_;
};

std::vector<std::uint8_t> typeOneFile() {
  SmfBuilder smf(1, 96);
  // Conductor: 100 bpm, 3/4, then 150 bpm at beat 3.
  smf.track().delta(0).meta(3, "Song").delta(0).tempo(100).delta(0).timeSig(3, 2).delta(288).tempo(150).delta(0).end();
  // Piano on channel 1: program 0, C4 for a beat, a chord, sustain pedal, pitch bend.
  smf.track().delta(0).meta(3, "Piano").delta(0).bytes({0xc0, 4});
  smf.delta(0).noteOn(1, 60, 100).delta(96).noteOff(1, 60);
  smf.delta(0).noteOn(1, 64, 80).delta(0).noteOn(1, 67, 81).delta(48).bytes({0xb0, 64, 127});
  smf.delta(48).noteOff(1, 64).delta(0).bytes({0x90, 67, 0});  // note-on with velocity 0 is a note-off
  smf.delta(0).bytes({0xe0, 0x00, 0x60});                      // bend 0x3000 - 8192 = 4096
  smf.delta(96).end();
  // Drums on channel 10, running status.
  smf.track().delta(0).meta(3, "Kit").delta(0).bytes({0x99, 36, 110}).delta(24).bytes({36, 0}).delta(72).bytes({38, 90});
  smf.delta(24).bytes({38, 0}).delta(0).end();
  return smf.build();
}

}  // namespace

TEST_CASE("MIDI file reader: type 1", "[midi]") {
  const midifile::Imported file = midifile::read(typeOneFile());
  CHECK(file.format == 1);
  CHECK(file.hasTempo);
  CHECK(file.hasTimeSig);
  REQUIRE(file.tempo.size() == 2);
  CHECK(file.tempo[0].beat == 0);
  CHECK(file.tempo[0].bpm == Approx(100).margin(1e-6));
  CHECK(file.tempo[1].beat == 3);
  CHECK(file.tempo[1].bpm == Approx(150).margin(1e-6));
  CHECK(file.timeSig == std::vector<TimeSigPoint>{{0, 3, 4}});
  CHECK(file.lengthBeats == 3);

  REQUIRE(file.tracks.size() == 2);
  const auto& piano = file.tracks[0];
  CHECK(piano.name == "Piano");
  CHECK(piano.channel == 1);
  CHECK_FALSE(piano.drums);
  CHECK(piano.program == 4);
  CHECK(piano.notes == std::vector<Note>{{0, 1, 60, 100}, {1, 1, 64, 80}, {1, 1, 67, 81}});
  CHECK(piano.cc == std::vector<CcEvent>{{1.5, 64, 127}});
  CHECK(piano.bend == std::vector<BendEvent>{{2, 4096}});

  const auto& kit = file.tracks[1];
  CHECK(kit.name == "Kit");
  CHECK(kit.channel == 10);
  CHECK(kit.drums);
  CHECK(kit.program == -1);
  CHECK(kit.notes == std::vector<Note>{{0, 0.25, 36, 110}, {1, 0.25, 38, 90}});
}

TEST_CASE("MIDI file reader: type 0 splits channels, defaults, bad input", "[midi]") {
  SmfBuilder smf(0);
  smf.track().delta(0).noteOn(1, 60, 100).delta(0).noteOn(10, 36, 90).delta(0).noteOn(3, 48, 70);
  smf.delta(480).noteOff(1, 60).delta(0).noteOff(10, 36).delta(480).end();  // channel 3 is never switched off
  const midifile::Imported file = midifile::read(smf.build());
  CHECK(file.format == 0);
  CHECK_FALSE(file.hasTempo);
  CHECK(file.tempo == std::vector<TempoPoint>{{0, 120}});
  CHECK(file.timeSig == std::vector<TimeSigPoint>{{0, 4, 4}});
  CHECK(file.lengthBeats == 2);
  REQUIRE(file.tracks.size() == 3);
  CHECK(file.tracks[0].name == "Channel 1");
  CHECK(file.tracks[0].notes == std::vector<Note>{{0, 1, 60, 100}});
  CHECK(file.tracks[1].name == "Channel 3");
  CHECK(file.tracks[1].notes == std::vector<Note>{{0, 2, 48, 70}});  // ends with the track
  CHECK(file.tracks[2].name == "Drums");
  CHECK(file.tracks[2].drums);

  // A tempo that starts late gets the default in front; out-of-range values are clamped or dropped.
  SmfBuilder odd(1);
  odd.track().delta(960).tempo(90).delta(0).bytes({0xff, 0x58, 4, 5, 0, 24, 8}).delta(0).timeSig(7, 3).delta(0).end();
  odd.track().delta(0).noteOn(1, 60, 1).delta(1).noteOff(1, 60).delta(0).end();
  const midifile::Imported late = midifile::read(odd.build());
  REQUIRE(late.tempo.size() == 2);
  CHECK(late.tempo[0] == TempoPoint{0, 120});
  CHECK(late.tempo[1].beat == 2);
  CHECK(late.timeSig == std::vector<TimeSigPoint>{{0, 4, 4}, {2, 7, 8}});  // 5/1 was replaced at the same beat
  CHECK(late.tracks[0].name == "Channel 1");
  CHECK(late.tracks[0].notes[0].length == Approx(1.0 / 480.0));

  auto error = expectError([] { midifile::read({'n', 'o', 't', ' ', 'm', 'i', 'd', 'i'}); });
  CHECK(error.code == errc::invalid);
  CHECK_THAT(error.what(), ContainsSubstring("Not a Standard MIDI File"));
  CHECK(expectError([] { midifile::read({}); }).code == errc::invalid);
  CHECK(expectError([] { midifile::readFile("Z:/definitely/not/here.mid"); }).code == errc::notFound);
}

TEST_CASE("midi.export then midi.import gives the same music back", "[midi][commands]") {
  TempDir temp;
  const std::string path = temp.utf8() + "/out/song.mid";

  CoreFixture f;
  f.run("project.new", {{"name", "Round Trip"}, {"bpm", 96}, {"timeSig", "6/8"}});
  f.run("tempo.set", {{"bpm", 132.5}, {"beat", 12}});
  f.run("timesig.set", {{"num", 4}, {"den", 4}, {"bar", 5}});
  f.run("marker.add", {{"beat", 12}, {"name", "B"}});
  const std::string piano = f.run("track.add", {{"name", "Piano é"}})["id"];
  const std::string kit = f.run("track.add", {{"name", "Kit"}})["id"];
  const std::string empty = f.run("track.add", {{"name", "No clips"}})["id"];
  f.session.transact("hints", [&](Project& p) {
    p.requireTrack(kit).extra[midifile::kExtraChannel] = 10;
    p.requireTrack(piano).extra[midifile::kExtraProgram] = 4;
  });
  const std::string c1 = f.run("clip.write", {{"track", piano}, {"notes", "C4:e3!90 E4 G4 [C4 E4 G4]:q.!64 r:e B3:s*2 C4:h+e"}})["clip"];
  f.run("clip.cc", {{"clip", c1}, {"events", json::array({json::array({0, 64, 127}), json::array({2.5, 64, 0})})}});
  f.run("clip.bend", {{"clip", c1}, {"events", json::array({json::array({1, -8192}), json::array({1.25, 8191})})}});
  // A second clip later on the same track; one of its notes rings past the clip end.
  const std::string c2 = f.run("clip.write", {{"track", piano}, {"start", 12}, {"notes", "D4:w E4"}})["clip"];
  f.run("clip.set", {{"clip", c2}, {"length", 6}});
  f.run("clip.write", {{"track", kit}, {"notes", "(kick:e hh snare hh)*3"}});

  const json exported = f.run("midi.export", {{"file", path}});
  CHECK(exported["tracks"] == 2);  // the track without clips is not exported
  CHECK(exported["notes"] == 9 + 2 + 12);
  CHECK(exported["lengthBeats"] == 18.0);
  CHECK(std::filesystem::is_regular_file(files::fromUtf8(path)));

  // The file itself.
  const midifile::Imported file = midifile::readFile(files::fromUtf8(path));
  CHECK(file.format == 1);
  CHECK(file.tempo == std::vector<TempoPoint>{{0, 96}, {12, 132.5}});
  CHECK(file.timeSig == std::vector<TimeSigPoint>{{0, 6, 8}, {12, 4, 4}});
  CHECK(file.lengthBeats == 18);
  REQUIRE(file.tracks.size() == 2);
  CHECK(file.tracks[0].name == "Piano é");
  CHECK(file.tracks[0].program == 4);
  CHECK(file.tracks[1].drums);

  // Into an empty project: tracks, clips, tempo map and time signatures come back.
  CoreFixture g;
  const json imported = g.run("midi.import", {{"file", path}});
  REQUIRE(imported["tracks"].size() == 2);
  REQUIRE(imported["clips"].size() == 2);
  CHECK(imported["notes"] == 23);
  CHECK(imported["tempoImported"] == true);
  CHECK(imported["imported"][0]["name"] == "Piano é");
  CHECK(imported["imported"][0]["program"] == "Electric Piano 1");
  CHECK(imported["imported"][1]["drums"] == true);
  CHECK(g.project().tempo == f.project().tempo);
  CHECK(g.project().timeSig == f.project().timeSig);

  const Track& pianoIn = g.project().tracks[0];
  CHECK(pianoIn.name == "Piano é");
  CHECK(pianoIn.extra[midifile::kExtraProgram] == 4);
  CHECK_FALSE(pianoIn.extra.contains(midifile::kExtraChannel));
  REQUIRE(pianoIn.clips.size() == 1);
  const Clip& pianoClip = pianoIn.clips[0];
  CHECK(pianoClip.start == 0);
  CHECK(pianoClip.length == 20);  // 18 beats rounded up to the next bar line (4/4 from beat 12)

  // The two source clips arrive merged, notes at their project beats, on the 1/480 grid.
  const Clip& first = *f.project().requireClip(c1).clip;
  REQUIRE(pianoClip.notes.size() == first.notes.size() + 2);
  for (std::size_t i = 0; i < first.notes.size(); ++i) {
    INFO("note " << i);
    CHECK(pianoClip.notes[i].start == Approx(first.notes[i].start).margin(1.0 / 480));
    CHECK(pianoClip.notes[i].length == Approx(first.notes[i].length).margin(1.0 / 480));
    CHECK(pianoClip.notes[i].pitch == first.notes[i].pitch);
    CHECK(pianoClip.notes[i].velocity == first.notes[i].velocity);
  }
  CHECK(pianoClip.notes[first.notes.size()] == Note{12, 4, 62, 100});
  CHECK(pianoClip.notes[first.notes.size() + 1] == Note{16, 2, 64, 100});  // cut at the clip end, as it plays
  CHECK(pianoClip.cc == std::vector<CcEvent>{{0, 64, 127}, {2.5, 64, 0}});
  CHECK(pianoClip.bend == std::vector<BendEvent>{{1, -8192}, {1.25, 8191}});

  const Track& kitIn = g.project().tracks[1];
  CHECK(kitIn.extra[midifile::kExtraChannel] == 10);
  CHECK(kitIn.clips[0].notes.size() == 12);
  CHECK(kitIn.clips[0].notes[2] == Note{1, 0.5, 38, 100});
  // Imported drum tracks read back with drum names.
  CHECK_THAT(g.run("clip.get", {{"clip", kitIn.clips[0].id}})["notes"].get<std::string>(), ContainsSubstring("kick:e hh snare hh"));

  // One undo step removes the whole import, tempo map included.
  CHECK(g.session.undo());
  CHECK(g.project().tracks.empty());
  CHECK(g.project().tempo == std::vector<TempoPoint>{{0, 120}});

  // Exporting what was imported gives the same file again.
  CHECK(g.session.redo());
  const std::string again = temp.utf8() + "/again.mid";
  g.run("midi.export", {{"file", again}});
  const midifile::Imported second = midifile::readFile(files::fromUtf8(again));
  REQUIRE(second.tracks.size() == 2);
  CHECK(second.tracks[0].notes == file.tracks[0].notes);
  CHECK(second.tracks[1].notes == file.tracks[1].notes);
  CHECK(second.tracks[0].cc == file.tracks[0].cc);
  CHECK(second.tempo == file.tempo);
  CHECK(second.timeSig == file.timeSig);
  CHECK(second.lengthBeats == 20);
}

TEST_CASE("midi.import: placement, merging and the tempo rule", "[midi][commands]") {
  TempDir temp;
  const std::string path = temp.utf8() + "/in.mid";
  files::writeBytesAtomic(files::fromUtf8(path), typeOneFile());

  CoreFixture f;
  const std::string t1 = f.run("track.add", {{"name", "Existing"}})["id"];

  // Into one existing track at a later beat: one merged clip, the tempo map is left alone.
  json result = f.run("midi.import", {{"file", path}, {"track", t1}, {"start", 8}});
  CHECK(result["tracks"] == json::array({t1}));
  CHECK(result["tempoImported"] == false);
  CHECK(result["notes"] == 5);
  CHECK(f.project().tempo == std::vector<TempoPoint>{{0, 120}});
  REQUIRE(f.project().requireTrack(t1).clips.size() == 1);
  const Clip merged = f.project().requireTrack(t1).clips[0];
  CHECK(merged.name == "in");
  CHECK(merged.start == 8);
  CHECK(merged.length == 4);  // 3 beats of content, one 4/4 bar
  CHECK(merged.notes.size() == 5);
  CHECK(merged.notes[0] == Note{0, 0.25, 36, 110});
  CHECK(merged.cc.size() == 1);

  // As new tracks into a project that already has clips: no tempo takeover either.
  result = f.run("midi.import", {{"file", path}});
  CHECK(result["tracks"].size() == 2);
  CHECK(result["tempoImported"] == false);
  CHECK(f.project().tracks.size() == 3);
  CHECK(f.project().tracks[1].name == "Piano");
  CHECK(f.project().tracks[2].name == "Kit");
  CHECK(f.project().tempo.size() == 1);
  CHECK(result["imported"][0] == json{{"track", f.project().tracks[1].id}, {"clip", f.project().tracks[1].clips[0].id},
                                      {"name", "Piano"}, {"notes", 3}, {"channel", 1}, {"program", "Electric Piano 1"}});

  // 'tempo' forces it, but only at beat 0.
  result = f.run("midi.import", {{"file", path}, {"tempo", true}});
  CHECK(result["tempoImported"] == true);
  CHECK(f.project().tempo.size() == 2);
  CHECK(f.project().timeSig == std::vector<TimeSigPoint>{{0, 3, 4}});
  auto error = expectError([&] { f.run("midi.import", {{"file", path}, {"tempo", true}, {"start", 4}}); });
  CHECK_THAT(error.what(), ContainsSubstring("only be applied when importing at beat 0"));

  // And 'tempo: false' keeps an empty project's own map.
  CoreFixture g;
  CHECK(g.run("midi.import", {{"file", path}, {"tempo", false}})["tempoImported"] == false);
  CHECK(g.project().tempo == std::vector<TempoPoint>{{0, 120}});
  CHECK(g.project().tracks[0].clips[0].length == 4);

  // Errors.
  CHECK(expectError([&] { f.run("midi.import", {{"file", temp.utf8() + "/missing.mid"}}); }).code == errc::notFound);
  CHECK(expectError([&] { f.run("midi.import", {{"file", path}, {"track", "t99"}}); }).code == errc::notFound);
  CHECK(expectError([&] { f.run("midi.import", {{"file", "relative.mid"}}); }).code == errc::invalid);
  const std::string junk = temp.utf8() + "/junk.mid";
  files::writeTextAtomic(files::fromUtf8(junk), "this is not a midi file at all");
  CHECK(expectError([&] { f.run("midi.import", {{"file", junk}}); }).code == errc::invalid);
  SmfBuilder silent(1);
  silent.track().delta(0).tempo(100).delta(0).end();
  const std::string noNotes = temp.utf8() + "/silent.mid";
  files::writeBytesAtomic(files::fromUtf8(noNotes), silent.build());
  error = expectError([&] { f.run("midi.import", {{"file", noNotes}}); });
  CHECK_THAT(error.what(), ContainsSubstring("contains no notes"));
}

TEST_CASE("midi.export: track selection and range", "[midi][commands]") {
  TempDir temp;
  CoreFixture f;
  const std::string t1 = f.run("track.add", {{"name", "Lead"}})["id"];
  const std::string t2 = f.run("track.add", {{"name", "Bass"}})["id"];
  f.run("tempo.set", {{"bpm", 90}, {"beat", 4}});
  f.run("clip.write", {{"track", t1}, {"notes", "C4:q D4 E4 F4 | G4:w | A4:h B4"}});
  f.run("clip.write", {{"track", t2}, {"start", 4}, {"notes", "C2:w"}});

  const std::string one = temp.utf8() + "/lead.mid";
  json result = f.run("midi.export", {{"file", one}, {"tracks", json::array({t1})}});
  CHECK(result["tracks"] == 1);
  CHECK(result["notes"] == 7);
  CHECK(midifile::readFile(files::fromUtf8(one)).tracks.size() == 1);

  // A window: beats 3..10. F4 at 3, G4 (cut at 10 from its 4 beats to... it ends at 8), A4 at 8.
  const std::string part = temp.utf8() + "/part.mid";
  result = f.run("midi.export", {{"file", part}, {"range", json::array({3, 10})}});
  CHECK(result["lengthBeats"] == 7.0);
  CHECK(result["notes"] == 4);
  const midifile::Imported window = midifile::readFile(files::fromUtf8(part));
  REQUIRE(window.tracks.size() == 2);
  CHECK(window.tracks[0].notes == std::vector<Note>{{0, 1, 65, 100}, {1, 4, 67, 100}, {5, 2, 69, 100}});
  CHECK(window.tracks[1].notes == std::vector<Note>{{1, 4, 36, 100}});
  CHECK(window.tempo == std::vector<TempoPoint>{{0, 120}, {1, 90}});  // the tempo in force, then the change
  CHECK(window.lengthBeats == 7);

  // A range that cuts a note short.
  result = f.run("midi.export", {{"file", part}, {"range", json::array({4, 6})}});
  CHECK(midifile::readFile(files::fromUtf8(part)).tracks[0].notes == std::vector<Note>{{0, 2, 67, 100}});

  CHECK(expectError([&] { f.run("midi.export", {{"file", part}, {"range", json::array({6, 6})}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("midi.export", {{"file", part}, {"range", json::array({1})}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("midi.export", {{"file", part}, {"tracks", json::array({"t99"})}}); }).code == errc::notFound);
  CHECK(expectError([&] { f.run("midi.export", {{"file", "relative.mid"}}); }).code == errc::invalid);
  CoreFixture empty;
  const auto error = expectError([&] { empty.run("midi.export", {{"file", part}}); });
  CHECK(error.code == errc::state);
  CHECK_THAT(error.hint, ContainsSubstring("clip.write"));
  // Exporting does not touch the project.
  CHECK_FALSE(f.registry.find("midi.export")->mutates);
}
