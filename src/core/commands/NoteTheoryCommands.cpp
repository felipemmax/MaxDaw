#include <cmath>

#include "core/commands/CoreCommands.h"
#include "core/commands/Schema.h"
#include "core/music/Theory.h"
#include "core/notation/Notation.h"
#include "core/util/Text.h"

// music.*: small theory look-ups so an agent can ask instead of guessing: scales,
// chords, note names, the General MIDI drum map and program names. They read
// nothing from the project.

namespace maxdaw {

namespace {

json namesOf(const std::vector<int>& pitches, bool flats) {
  json names = json::array();
  for (const int pitch : pitches) names.push_back(music::noteName(pitch, flats));
  return names;
}

json musicScale(CommandContext&, const json& params) {
  const music::Scale scale = music::parseScale(params.at("key").get<std::string>());
  const int octave = params.at("octave").get<int>();
  const int rootPitch = (octave + 1) * 12 + scale.rootPitchClass;

  json pitches = json::array(), pitchClasses = json::array();
  std::string notation;
  for (std::size_t degree = 0; degree <= scale.intervals.size(); ++degree) {
    const int interval = degree < scale.intervals.size() ? scale.intervals[degree] : 12;
    const int pitch = rootPitch + interval;
    if (pitch > music::kMaxPitch) break;
    pitches.push_back(pitch);
    if (degree < scale.intervals.size()) pitchClasses.push_back((scale.rootPitchClass + interval) % 12);
    // The spelled name with the octave the pitch really is in (B# belongs to the octave below its sound).
    const std::string& spelled = scale.notes[degree % scale.notes.size()];
    const auto parsed = music::parsePitchClass(spelled);
    const int naturalOctave = static_cast<int>(std::floor((pitch - (parsed ? parsed->accidental : 0)) / 12.0)) - 1;
    if (!notation.empty()) notation += ' ';
    notation += spelled + std::to_string(naturalOctave);
  }

  json result = {{"key", scale.root + " " + scale.type}, {"root", scale.root}, {"type", scale.type},
                 {"notes", scale.notes},                 {"pitchClasses", pitchClasses}, {"pitches", pitches},
                 {"notation", notation}};
  const auto triads = music::diatonicTriads(scale);
  if (!triads.empty()) result["chords"] = triads;
  return result;
}

json musicChord(CommandContext&, const json& params) {
  const music::Chord chord = music::parseChord(params.at("name").get<std::string>());
  const std::vector<int> pitches = music::chordPitches(chord, params.at("octave").get<int>(), params.at("inversion").get<int>());
  const bool flats = chord.root.find('b') != std::string::npos;
  std::string notation = "[";
  for (std::size_t i = 0; i < pitches.size(); ++i) notation += (i > 0 ? " " : "") + music::noteName(pitches[i], flats);
  notation += "]";
  return json{{"name", chord.name}, {"root", chord.root}, {"quality", chord.quality.empty() ? "major" : chord.quality},
              {"notes", chord.notes}, {"pitches", pitches}, {"names", namesOf(pitches, flats)}, {"notation", notation}};
}

json musicNote(CommandContext&, const json& params) {
  const json& value = params.at("note");
  int pitch = 0;
  if (value.is_number_integer()) {
    pitch = value.get<int>();
  } else if (value.is_string()) {
    const std::string text = value.get<std::string>();
    if (const auto drum = music::drumPitch(text)) {
      pitch = *drum;
    } else if (const auto parsed = music::parseNoteName(text); parsed && parsed->consumed == text.size()) {
      pitch = parsed->pitch;
    } else if (!text.empty() && text.find_first_not_of("0123456789") == std::string::npos && text.size() <= 3) {
      pitch = std::stoi(text);
    } else {
      throw CommandError(errc::invalid, "music.note: '" + text + "' is not a note",
                         "Pass a name with octave (C4, F#3, Bb2), a MIDI number (60) or a drum name (kick).");
    }
  } else {
    throw CommandError(errc::invalid, "music.note: 'note' must be a note name or a MIDI number", "Examples: C4, 60, kick.");
  }
  if (pitch < music::kMinPitch || pitch > music::kMaxPitch)
    throw CommandError(errc::invalid, "music.note: pitch " + std::to_string(pitch) + " is outside the MIDI range 0..127",
                       "C-1 is 0, C4 (middle C) is 60, G9 is 127.");
  json result = {{"number", pitch}, {"name", music::noteName(pitch)}, {"hz", std::round(music::pitchToHz(pitch) * 100.0) / 100.0}};
  const std::string flat = music::noteName(pitch, true);
  if (flat != result["name"].get<std::string>()) result["flat"] = flat;
  if (const char* drum = music::drumNameForPitch(pitch)) result["drum"] = drum;
  return result;
}

json musicDrums(CommandContext&, const json&) {
  json drums = json::array();
  json aliases = json::object();
  for (const auto& drum : music::drumNames()) {
    if (std::string_view(music::drumNameForPitch(drum.pitch)) == drum.name) {
      drums.push_back({{"name", drum.name}, {"pitch", drum.pitch}, {"note", music::noteName(drum.pitch)}, {"gm", drum.gm}});
    } else {
      aliases[drum.name] = music::drumNameForPitch(drum.pitch);
    }
  }
  return json{{"drums", drums}, {"aliases", aliases}};
}

json musicPrograms(CommandContext&, const json& params) {
  const std::string query = text::toLower(params.value("query", std::string()));
  json programs = json::array();
  for (int program = 0; program < 128; ++program) {
    const std::string name = music::gmProgramName(program);
    if (!query.empty() && text::toLower(name).find(query) == std::string::npos) continue;
    programs.push_back({{"program", program}, {"name", name}});
  }
  return json{{"programs", programs}};
}

json musicDuration(CommandContext&, const json& params) {
  const double beats = notation::parseDuration(params.at("value").get<std::string>());
  return json{{"beats", beats}, {"notation", notation::durationText(beats)}};
}

}  // namespace

void registerNoteTheoryCommands(CommandRegistry& registry) {
  const auto octaveParam = [] {
    return schema::integer("octave", "Octave of the root (C4 = middle C = 60)").min(-1).max(9).def(4);
  };
  {
    CommandSpec spec;
    spec.name = "music.scale";
    spec.summary = "Notes of a scale or key: names, MIDI pitches and its diatonic chords";
    spec.details =
        "key is a root and a scale type: 'D minor', 'Dm', 'F# dorian', 'Bb' (major), 'A harmonic minor', "
        "'C minor pentatonic'. Types: major, minor, dorian, phrygian, lydian, mixolydian, locrian, harmonic "
        "minor, melodic minor, phrygian dominant, double harmonic, hungarian minor, major pentatonic, minor "
        "pentatonic, blues, major blues, whole tone, diminished, half whole, chromatic. Returns the spelled "
        "notes, one octave of pitches from the root in 'octave' (as numbers and as notation text) and, for "
        "seven-note scales, the triads on each degree.";
    spec.params = schema::object({schema::str("key", "Root and scale type, e.g. 'D minor'").required().nonEmpty(), octaveParam()});
    spec.examples = {"maxdaw music.scale --key \"D minor\"", "maxdaw music.scale --key \"F# dorian\" --octave 3"};
    registry.add(std::move(spec), musicScale);
  }
  {
    CommandSpec spec;
    spec.name = "music.chord";
    spec.summary = "Notes of a chord symbol: names, MIDI pitches and ready-to-paste notation";
    spec.details =
        "name is a chord symbol: C, Am, Cmaj7, F#m7b5, Bb7/D (slash = bass note), Gsus4, Dadd9. Qualities: "
        "(none) m dim aug sus2 sus4 5 6 m6 6/9 7 maj7 m7 mMaj7 dim7 m7b5 aug7 7b5 7sus4 add9 madd9 9 maj9 m9 "
        "7b9 7#9 7#11 maj7#11 11 m11 13 maj13 m13. 'notation' is the chord as a bracket to paste into "
        "clip.write, e.g. [C4 E4 G4 B4].";
    spec.params = schema::object({
        schema::str("name", "Chord symbol, e.g. Cmaj7").required().nonEmpty(),
        octaveParam(),
        schema::integer("inversion", "Move this many of the lowest chord tones up an octave").min(0).max(6).def(0),
    });
    spec.examples = {"maxdaw music.chord --name Cmaj7", "maxdaw music.chord --name F#m7b5 --octave 3 --inversion 1"};
    registry.add(std::move(spec), musicChord);
  }
  {
    CommandSpec spec;
    spec.name = "music.note";
    spec.summary = "Convert between a note name and its MIDI number (C4 = 60)";
    spec.params = schema::object({schema::any("note", "Note name (C4, F#3, Bb2), MIDI number (60) or drum name (kick)").required()});
    spec.examples = {"maxdaw music.note --note F#3", "maxdaw music.note --note 60"};
    registry.add(std::move(spec), musicNote);
  }
  {
    CommandSpec spec;
    spec.name = "music.drums";
    spec.summary = "The drum names of the notation with their General MIDI keys";
    spec.params = schema::none();
    spec.examples = {"maxdaw music.drums"};
    registry.add(std::move(spec), musicDrums);
  }
  {
    CommandSpec spec;
    spec.name = "music.programs";
    spec.summary = "General MIDI program names (0-127), optionally filtered";
    spec.params = schema::object({schema::str("query", "Only names containing this text")});
    spec.examples = {"maxdaw music.programs --query bass"};
    registry.add(std::move(spec), musicPrograms);
  }
  {
    CommandSpec spec;
    spec.name = "music.duration";
    spec.summary = "Beats of a notation duration: q. -> 1.5, e3 -> 0.333, h+e -> 2.5";
    spec.params = schema::object({schema::str("value", "Duration as written in notation (q, e3, h+e, 1.5)").required().nonEmpty()});
    spec.examples = {"maxdaw music.duration --value e3"};
    registry.add(std::move(spec), musicDuration);
  }
}

}  // namespace maxdaw
