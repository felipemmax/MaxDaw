#include "core/music/Theory.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>

#include "core/commands/CommandError.h"
#include "core/util/Text.h"

namespace maxdaw::music {

namespace {

constexpr std::array<int, 7> kLetterPitchClass = {0, 2, 4, 5, 7, 9, 11};  // C D E F G A B
constexpr std::array<char, 7> kLetters = {'C', 'D', 'E', 'F', 'G', 'A', 'B'};
constexpr std::array<const char*, 12> kSharpNames = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
constexpr std::array<const char*, 12> kFlatNames = {"C", "Db", "D", "Eb", "E", "F", "Gb", "G", "Ab", "A", "Bb", "B"};

int mod12(int value) { return ((value % 12) + 12) % 12; }

int letterIndex(char c) {
  switch (c) {
    case 'C': case 'c': return 0;
    case 'D': case 'd': return 1;
    case 'E': case 'e': return 2;
    case 'F': case 'f': return 3;
    case 'G': case 'g': return 4;
    case 'A': case 'a': return 5;
    case 'B': case 'b': return 6;
    default: return -1;
  }
}

// Letter + accidental spelling of `pitchClass` on a given letter; empty when it
// would need more than a double accidental.
std::string spellOnLetter(int letter, int pitchClass) {
  int accidental = mod12(pitchClass - kLetterPitchClass[static_cast<std::size_t>(letter)]);
  if (accidental > 6) accidental -= 12;
  if (std::abs(accidental) > 2) return {};
  std::string out(1, kLetters[static_cast<std::size_t>(letter)]);
  for (int i = 0; i < accidental; ++i) out += '#';
  for (int i = 0; i < -accidental; ++i) out += 'b';
  return out;
}

std::string rootSpelling(const ParsedPitchClass& root) {
  return spellOnLetter(root.letter, root.pitchClass);
}

std::string trim(std::string_view s) {
  std::size_t begin = 0, end = s.size();
  while (begin < end && (s[begin] == ' ' || s[begin] == '\t' || s[begin] == '-' || s[begin] == '_')) ++begin;
  while (end > begin && (s[end - 1] == ' ' || s[end - 1] == '\t')) --end;
  return std::string(s.substr(begin, end - begin));
}

// Lower case with '-', '_' and runs of spaces turned into one space.
std::string normaliseWords(std::string_view s) {
  std::string out;
  for (const char raw : s) {
    const char c = (raw == '-' || raw == '_' || raw == '\t') ? ' ' : raw;
    if (c == ' ' && (out.empty() || out.back() == ' ')) continue;
    out += static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
  }
  while (!out.empty() && out.back() == ' ') out.pop_back();
  return out;
}

struct ChordQuality {
  const char* name;                  // canonical
  std::vector<const char*> aliases;  // matched exactly (case matters: "M7" vs "m7")
  std::vector<int> intervals;
};

const std::vector<ChordQuality>& chordQualityTable() {
  static const std::vector<ChordQuality> table = {
      {"", {"maj", "M", "major"}, {0, 4, 7}},
      {"m", {"min", "-", "minor"}, {0, 3, 7}},
      {"dim", {"o", "°"}, {0, 3, 6}},
      {"aug", {"+"}, {0, 4, 8}},
      {"sus2", {}, {0, 2, 7}},
      {"sus4", {"sus"}, {0, 5, 7}},
      {"5", {}, {0, 7}},
      {"6", {"maj6", "M6"}, {0, 4, 7, 9}},
      {"m6", {"min6", "-6"}, {0, 3, 7, 9}},
      {"6/9", {"69"}, {0, 4, 7, 9, 14}},
      {"7", {"dom7"}, {0, 4, 7, 10}},
      {"maj7", {"M7", "Δ", "Δ7", "major7"}, {0, 4, 7, 11}},
      {"m7", {"min7", "-7", "minor7"}, {0, 3, 7, 10}},
      {"mMaj7", {"mM7", "minMaj7", "m(maj7)", "-Δ"}, {0, 3, 7, 11}},
      {"dim7", {"o7", "°7"}, {0, 3, 6, 9}},
      {"m7b5", {"ø", "ø7", "min7b5", "-7b5"}, {0, 3, 6, 10}},
      {"aug7", {"7#5", "+7"}, {0, 4, 8, 10}},
      {"7b5", {}, {0, 4, 6, 10}},
      {"7sus4", {"7sus"}, {0, 5, 7, 10}},
      {"add9", {"add2"}, {0, 4, 7, 14}},
      {"madd9", {"m(add9)", "minadd9"}, {0, 3, 7, 14}},
      {"9", {"dom9"}, {0, 4, 7, 10, 14}},
      {"maj9", {"M9"}, {0, 4, 7, 11, 14}},
      {"m9", {"min9", "-9"}, {0, 3, 7, 10, 14}},
      {"7b9", {}, {0, 4, 7, 10, 13}},
      {"7#9", {}, {0, 4, 7, 10, 15}},
      {"7#11", {}, {0, 4, 7, 10, 18}},
      {"maj7#11", {"M7#11"}, {0, 4, 7, 11, 18}},
      {"11", {}, {0, 4, 7, 10, 14, 17}},
      {"m11", {"min11", "-11"}, {0, 3, 7, 10, 14, 17}},
      {"13", {}, {0, 4, 7, 10, 14, 21}},
      {"maj13", {"M13"}, {0, 4, 7, 11, 14, 21}},
      {"m13", {"min13", "-13"}, {0, 3, 7, 10, 14, 21}},
  };
  return table;
}

const ChordQuality* findChordQuality(std::string_view text) {
  const auto& table = chordQualityTable();
  for (const auto& quality : table) {
    if (text == quality.name) return &quality;
    for (const char* alias : quality.aliases)
      if (text == alias) return &quality;
  }
  // Second chance for "Maj7", "MIN", "Sus4": case-insensitive, but never for the
  // spellings where case is the whole difference ("M7" is not "m7").
  const std::string lowered = text::toLower(text);
  for (const auto& quality : table) {
    if (lowered == text::toLower(quality.name) && std::string_view(quality.name) != "m") return &quality;
    for (const char* alias : quality.aliases) {
      const std::string_view candidate(alias);
      if (candidate.size() <= 3 && candidate.find('M') != std::string_view::npos) continue;
      if (lowered == text::toLower(candidate)) return &quality;
    }
  }
  return nullptr;
}

// Which scale degree (letter offset from the root) an interval is spelled on.
int chordDegreeOffset(int interval, std::string_view quality) {
  const bool augmented = quality.find("aug") != std::string_view::npos || quality.find("#5") != std::string_view::npos;
  switch (mod12(interval)) {
    case 0: return 0;
    case 1: case 2: return 1;
    case 3: return interval > 12 ? 1 : 2;  // #9 above the octave, minor third below
    case 4: return 2;
    case 5: return 3;
    case 6: return interval > 12 ? 3 : 4;  // #11 vs b5
    case 7: return 4;
    case 8: return augmented ? 4 : 5;
    case 9: return quality == "dim7" ? 6 : 5;
    default: return 6;  // 10, 11
  }
}

}  // namespace

std::string pitchClassName(int pitchClass, bool flats) {
  const auto index = static_cast<std::size_t>(mod12(pitchClass));
  return flats ? kFlatNames[index] : kSharpNames[index];
}

std::string noteName(int pitch, bool flats) {
  const int octave = static_cast<int>(std::floor(pitch / 12.0)) - 1;
  return pitchClassName(pitch, flats) + std::to_string(octave);
}

std::optional<ParsedPitchClass> parsePitchClass(std::string_view text) {
  if (text.empty()) return std::nullopt;
  ParsedPitchClass result;
  result.letter = letterIndex(text[0]);
  if (result.letter < 0) return std::nullopt;
  std::size_t i = 1;
  while (i < text.size()) {
    const char c = text[i];
    if (c == '#') {
      ++result.accidental;
      ++i;
    } else if (c == 'b') {
      --result.accidental;
      ++i;
    } else if (c == 'x' && i == 1) {
      result.accidental += 2;
      ++i;
    } else if (i + 2 < text.size() && static_cast<unsigned char>(c) == 0xE2 &&
               static_cast<unsigned char>(text[i + 1]) == 0x99) {
      const auto last = static_cast<unsigned char>(text[i + 2]);
      if (last == 0xAF) ++result.accidental;       // U+266F sharp
      else if (last == 0xAD) --result.accidental;  // U+266D flat
      else if (last != 0xAE) break;                // U+266E natural changes nothing
      i += 3;
    } else {
      break;
    }
  }
  result.pitchClass = mod12(kLetterPitchClass[static_cast<std::size_t>(result.letter)] + result.accidental);
  result.consumed = i;
  return result;
}

std::optional<ParsedNoteName> parseNoteName(std::string_view text) {
  const auto pitchClass = parsePitchClass(text);
  if (!pitchClass) return std::nullopt;
  std::size_t i = pitchClass->consumed;
  bool negative = false;
  if (i < text.size() && text[i] == '-') {
    negative = true;
    ++i;
  }
  const std::size_t digitsBegin = i;
  int octave = 0;
  while (i < text.size() && text[i] >= '0' && text[i] <= '9' && i - digitsBegin < 3) {
    octave = octave * 10 + (text[i] - '0');
    ++i;
  }
  if (i == digitsBegin) return std::nullopt;
  if (negative) octave = -octave;
  ParsedNoteName result;
  // The octave belongs to the letter: Cb4 is 59 and B#3 is 60.
  result.pitch = (octave + 1) * 12 + kLetterPitchClass[static_cast<std::size_t>(pitchClass->letter)] +
                 pitchClass->accidental;
  result.consumed = i;
  return result;
}

double pitchToHz(int pitch) { return 440.0 * std::pow(2.0, (pitch - 69) / 12.0); }

// --- drums ---------------------------------------------------------------------

const std::vector<DrumName>& drumNames() {
  static const std::vector<DrumName> names = {
      {"kick", 36, "Bass Drum 1"},
      {"snare", 38, "Acoustic Snare"},
      {"hh", 42, "Closed Hi-Hat"},
      {"ohh", 46, "Open Hi-Hat"},
      {"phh", 44, "Pedal Hi-Hat"},
      {"crash", 49, "Crash Cymbal 1"},
      {"ride", 51, "Ride Cymbal 1"},
      {"tomh", 50, "High Tom"},
      {"tomm", 47, "Low-Mid Tom"},
      {"toml", 45, "Low Tom"},
      {"tomf", 41, "Low Floor Tom"},
      {"clap", 39, "Hand Clap"},
      {"rim", 37, "Side Stick"},
      {"kick2", 35, "Acoustic Bass Drum"},
      {"snare2", 40, "Electric Snare"},
      {"crash2", 57, "Crash Cymbal 2"},
      {"ride2", 59, "Ride Cymbal 2"},
      {"bell", 53, "Ride Bell"},
      {"china", 52, "Chinese Cymbal"},
      {"splash", 55, "Splash Cymbal"},
      {"cowbell", 56, "Cowbell"},
      {"tamb", 54, "Tambourine"},
      {"vibraslap", 58, "Vibraslap"},
      {"bongoh", 60, "Hi Bongo"},
      {"bongol", 61, "Low Bongo"},
      {"congam", 62, "Mute Hi Conga"},
      {"congah", 63, "Open Hi Conga"},
      {"congal", 64, "Low Conga"},
      {"timbh", 65, "High Timbale"},
      {"timbl", 66, "Low Timbale"},
      {"agogoh", 67, "High Agogo"},
      {"agogol", 68, "Low Agogo"},
      {"cabasa", 69, "Cabasa"},
      {"maracas", 70, "Maracas"},
      {"guiro", 73, "Short Guiro"},
      {"claves", 75, "Claves"},
      {"woodh", 76, "Hi Wood Block"},
      {"woodl", 77, "Low Wood Block"},
      {"triangle", 81, "Open Triangle"},
      // Aliases (never printed).
      {"bd", 36, "Bass Drum 1"},
      {"sd", 38, "Acoustic Snare"},
      {"chh", 42, "Closed Hi-Hat"},
      {"hat", 42, "Closed Hi-Hat"},
      {"hihat", 42, "Closed Hi-Hat"},
      {"openhat", 46, "Open Hi-Hat"},
      {"sidestick", 37, "Side Stick"},
      {"shaker", 70, "Maracas"},
      {"tambourine", 54, "Tambourine"},
      {"clave", 75, "Claves"},
  };
  return names;
}

std::optional<int> drumPitch(std::string_view name) {
  const std::string lowered = text::toLower(name);
  for (const auto& drum : drumNames())
    if (lowered == drum.name) return drum.pitch;
  return std::nullopt;
}

const char* drumNameForPitch(int pitch) {
  for (const auto& drum : drumNames())
    if (drum.pitch == pitch) return drum.name;
  return nullptr;
}

const char* gmPercussionName(int pitch) {
  static constexpr std::array<const char*, 47> names = {
      "Acoustic Bass Drum", "Bass Drum 1", "Side Stick", "Acoustic Snare", "Hand Clap", "Electric Snare",
      "Low Floor Tom", "Closed Hi-Hat", "High Floor Tom", "Pedal Hi-Hat", "Low Tom", "Open Hi-Hat",
      "Low-Mid Tom", "Hi-Mid Tom", "Crash Cymbal 1", "High Tom", "Ride Cymbal 1", "Chinese Cymbal",
      "Ride Bell", "Tambourine", "Splash Cymbal", "Cowbell", "Crash Cymbal 2", "Vibraslap",
      "Ride Cymbal 2", "Hi Bongo", "Low Bongo", "Mute Hi Conga", "Open Hi Conga", "Low Conga",
      "High Timbale", "Low Timbale", "High Agogo", "Low Agogo", "Cabasa", "Maracas",
      "Short Whistle", "Long Whistle", "Short Guiro", "Long Guiro", "Claves", "Hi Wood Block",
      "Low Wood Block", "Mute Cuica", "Open Cuica", "Mute Triangle", "Open Triangle"};
  if (pitch < 35 || pitch > 81) return nullptr;
  return names[static_cast<std::size_t>(pitch - 35)];
}

// --- programs --------------------------------------------------------------------

const char* gmProgramName(int program) {
  static constexpr std::array<const char*, 128> names = {
      "Acoustic Grand Piano", "Bright Acoustic Piano", "Electric Grand Piano", "Honky-tonk Piano",
      "Electric Piano 1", "Electric Piano 2", "Harpsichord", "Clavinet",
      "Celesta", "Glockenspiel", "Music Box", "Vibraphone",
      "Marimba", "Xylophone", "Tubular Bells", "Dulcimer",
      "Drawbar Organ", "Percussive Organ", "Rock Organ", "Church Organ",
      "Reed Organ", "Accordion", "Harmonica", "Tango Accordion",
      "Acoustic Guitar (nylon)", "Acoustic Guitar (steel)", "Electric Guitar (jazz)", "Electric Guitar (clean)",
      "Electric Guitar (muted)", "Overdriven Guitar", "Distortion Guitar", "Guitar Harmonics",
      "Acoustic Bass", "Electric Bass (finger)", "Electric Bass (pick)", "Fretless Bass",
      "Slap Bass 1", "Slap Bass 2", "Synth Bass 1", "Synth Bass 2",
      "Violin", "Viola", "Cello", "Contrabass",
      "Tremolo Strings", "Pizzicato Strings", "Orchestral Harp", "Timpani",
      "String Ensemble 1", "String Ensemble 2", "Synth Strings 1", "Synth Strings 2",
      "Choir Aahs", "Voice Oohs", "Synth Voice", "Orchestra Hit",
      "Trumpet", "Trombone", "Tuba", "Muted Trumpet",
      "French Horn", "Brass Section", "Synth Brass 1", "Synth Brass 2",
      "Soprano Sax", "Alto Sax", "Tenor Sax", "Baritone Sax",
      "Oboe", "English Horn", "Bassoon", "Clarinet",
      "Piccolo", "Flute", "Recorder", "Pan Flute",
      "Blown Bottle", "Shakuhachi", "Whistle", "Ocarina",
      "Lead 1 (square)", "Lead 2 (sawtooth)", "Lead 3 (calliope)", "Lead 4 (chiff)",
      "Lead 5 (charang)", "Lead 6 (voice)", "Lead 7 (fifths)", "Lead 8 (bass + lead)",
      "Pad 1 (new age)", "Pad 2 (warm)", "Pad 3 (polysynth)", "Pad 4 (choir)",
      "Pad 5 (bowed)", "Pad 6 (metallic)", "Pad 7 (halo)", "Pad 8 (sweep)",
      "FX 1 (rain)", "FX 2 (soundtrack)", "FX 3 (crystal)", "FX 4 (atmosphere)",
      "FX 5 (brightness)", "FX 6 (goblins)", "FX 7 (echoes)", "FX 8 (sci-fi)",
      "Sitar", "Banjo", "Shamisen", "Koto",
      "Kalimba", "Bagpipe", "Fiddle", "Shanai",
      "Tinkle Bell", "Agogo", "Steel Drums", "Woodblock",
      "Taiko Drum", "Melodic Tom", "Synth Drum", "Reverse Cymbal",
      "Guitar Fret Noise", "Breath Noise", "Seashore", "Bird Tweet",
      "Telephone Ring", "Helicopter", "Applause", "Gunshot"};
  if (program < 0 || program > 127) return nullptr;
  return names[static_cast<std::size_t>(program)];
}

// --- scales ------------------------------------------------------------------------

const std::vector<ScaleType>& scaleTypes() {
  static const std::vector<ScaleType> types = {
      {"major", {"ionian", "maj"}, {0, 2, 4, 5, 7, 9, 11}},
      {"minor", {"aeolian", "min", "natural minor"}, {0, 2, 3, 5, 7, 8, 10}},
      {"dorian", {}, {0, 2, 3, 5, 7, 9, 10}},
      {"phrygian", {}, {0, 1, 3, 5, 7, 8, 10}},
      {"lydian", {}, {0, 2, 4, 6, 7, 9, 11}},
      {"mixolydian", {}, {0, 2, 4, 5, 7, 9, 10}},
      {"locrian", {}, {0, 1, 3, 5, 6, 8, 10}},
      {"harmonic minor", {"harmonic"}, {0, 2, 3, 5, 7, 8, 11}},
      {"melodic minor", {"melodic", "jazz minor"}, {0, 2, 3, 5, 7, 9, 11}},
      {"phrygian dominant", {"spanish", "freygish"}, {0, 1, 4, 5, 7, 8, 10}},
      {"double harmonic", {"byzantine", "double harmonic major"}, {0, 1, 4, 5, 7, 8, 11}},
      {"hungarian minor", {"double harmonic minor"}, {0, 2, 3, 6, 7, 8, 11}},
      {"major pentatonic", {"pentatonic", "pentatonic major"}, {0, 2, 4, 7, 9}},
      {"minor pentatonic", {"pentatonic minor"}, {0, 3, 5, 7, 10}},
      {"blues", {"minor blues"}, {0, 3, 5, 6, 7, 10}},
      {"major blues", {}, {0, 2, 3, 4, 7, 9}},
      {"whole tone", {"wholetone"}, {0, 2, 4, 6, 8, 10}},
      {"diminished", {"whole half", "octatonic"}, {0, 2, 3, 5, 6, 8, 9, 11}},
      {"half whole", {"dominant diminished"}, {0, 1, 3, 4, 6, 7, 9, 10}},
      {"chromatic", {}, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11}},
  };
  return types;
}

Scale parseScale(std::string_view key) {
  const std::string trimmed = trim(key);
  const auto root = parsePitchClass(trimmed);
  const auto knownTypes = [] {
    std::vector<std::string> names;
    for (const auto& type : scaleTypes()) names.emplace_back(type.name);
    return names;
  };
  if (!root)
    throw CommandError(errc::invalid, "Scale '" + std::string(key) + "' must start with a note name A-G",
                       "Write the root then the scale type, e.g. 'D minor', 'F# dorian', 'Bb major pentatonic'.");

  const std::string rest = trim(std::string_view(trimmed).substr(root->consumed));
  const ScaleType* found = nullptr;
  const auto& types = scaleTypes();
  if (rest.empty() || rest == "M") {
    found = &types[0];
  } else if (rest == "m") {
    found = &types[1];
  } else {
    const std::string wanted = normaliseWords(rest);
    for (const auto& type : types) {
      if (wanted == type.name) found = &type;
      for (const char* alias : type.aliases)
        if (wanted == alias) found = &type;
      if (found != nullptr) break;
    }
    if (found == nullptr) {
      std::string hint = text::didYouMean(wanted, knownTypes());
      if (!hint.empty()) hint += " ";
      throw CommandError(errc::invalid, "Unknown scale type '" + rest + "' in '" + std::string(key) + "'",
                         hint + "Known types: " + text::join(knownTypes(), ", ") + ".");
    }
  }

  Scale scale;
  scale.root = rootSpelling(*root);
  scale.rootPitchClass = root->pitchClass;
  scale.type = found->name;
  scale.intervals = found->intervals;

  // Seven-note scales get one letter per degree (D minor: D E F G A Bb C). Other
  // scales use plain sharp or flat names, following the spelling of the root.
  bool spelled = false;
  if (scale.intervals.size() == 7) {
    spelled = true;
    for (std::size_t degree = 0; degree < 7 && spelled; ++degree) {
      const std::string name = spellOnLetter((root->letter + static_cast<int>(degree)) % 7,
                                             root->pitchClass + scale.intervals[degree]);
      if (name.empty()) spelled = false;
      scale.notes.push_back(name);
    }
  }
  if (!spelled) {
    scale.notes.clear();
    const bool flats = root->accidental < 0 || (root->accidental == 0 && root->letter == 3);
    for (std::size_t degree = 0; degree < scale.intervals.size(); ++degree)
      scale.notes.push_back(degree == 0 ? scale.root
                                        : pitchClassName(root->pitchClass + scale.intervals[degree], flats));
  }
  return scale;
}

std::vector<std::string> diatonicTriads(const Scale& scale) {
  std::vector<std::string> triads;
  if (scale.intervals.size() != 7 || scale.notes.size() != 7) return triads;
  for (std::size_t degree = 0; degree < 7; ++degree) {
    const auto at = [&](std::size_t steps) {
      const std::size_t index = degree + steps;
      return scale.intervals[index % 7] + (index >= 7 ? 12 : 0);
    };
    const int third = at(2) - at(0);
    const int fifth = at(4) - at(0);
    std::string suffix;
    if (third == 3 && fifth == 7) suffix = "m";
    else if (third == 3 && fifth == 6) suffix = "dim";
    else if (third == 4 && fifth == 8) suffix = "aug";
    else if (third == 4 && fifth == 7) suffix = "";
    else if (third == 4 && fifth == 6) suffix = "(b5)";
    else suffix = "?";
    triads.push_back(scale.notes[degree] + suffix);
  }
  return triads;
}

// --- chords ------------------------------------------------------------------------

std::vector<std::string> chordQualities() {
  std::vector<std::string> names;
  for (const auto& quality : chordQualityTable()) names.emplace_back(*quality.name == '\0' ? "(major)" : quality.name);
  return names;
}

Chord parseChord(std::string_view name) {
  const std::string trimmed = trim(name);
  const auto root = parsePitchClass(trimmed);
  if (!root)
    throw CommandError(errc::invalid, "Chord '" + std::string(name) + "' must start with a note name A-G",
                       "Examples: C, Am, Cmaj7, F#m7b5, Bb7/D, Gsus4.");

  std::string rest = trimmed.substr(root->consumed);
  std::optional<ParsedPitchClass> bass;
  if (const auto slash = rest.rfind('/'); slash != std::string::npos) {
    const std::string after = rest.substr(slash + 1);
    const auto parsed = parsePitchClass(after);
    if (parsed && parsed->consumed == after.size()) {
      bass = parsed;
      rest = rest.substr(0, slash);
    }
  }
  rest = trim(rest);

  const ChordQuality* quality = findChordQuality(rest);
  if (quality == nullptr) {
    std::vector<std::string> known;
    for (const auto& entry : chordQualityTable())
      if (*entry.name != '\0') known.emplace_back(entry.name);
    std::string hint = text::didYouMean(rest, known);
    if (!hint.empty()) hint += " ";
    throw CommandError(errc::invalid, "Unknown chord quality '" + rest + "' in '" + std::string(name) + "'",
                       hint + "Known qualities: (none = major), " + text::join(known, ", ") +
                           ". A slash adds a bass note: C/E.");
  }

  Chord chord;
  chord.root = rootSpelling(*root);
  chord.rootPitchClass = root->pitchClass;
  chord.quality = quality->name;
  chord.intervals = quality->intervals;
  chord.name = chord.root + chord.quality;
  if (bass) {
    chord.bassPitchClass = bass->pitchClass;
    const std::string bassName = rootSpelling(*bass);
    chord.name += "/" + bassName;
    chord.notes.push_back(bassName);
  }
  for (const int interval : chord.intervals) {
    std::string spelled = spellOnLetter((root->letter + chordDegreeOffset(interval, chord.quality)) % 7,
                                        root->pitchClass + interval);
    if (spelled.empty()) spelled = pitchClassName(root->pitchClass + interval, root->accidental < 0);
    if (bass && mod12(root->pitchClass + interval) == bass->pitchClass) continue;  // already listed first
    chord.notes.push_back(std::move(spelled));
  }
  return chord;
}

std::vector<int> chordPitches(const Chord& chord, int octave, int inversion) {
  const int rootPitch = (octave + 1) * 12 + chord.rootPitchClass;
  std::vector<int> tones;
  for (const int interval : chord.intervals) tones.push_back(rootPitch + interval);
  if (!tones.empty()) {
    const int count = static_cast<int>(tones.size());
    const int turns = ((inversion % count) + count) % count;
    for (int i = 0; i < turns; ++i) {
      tones.push_back(tones.front() + 12);
      tones.erase(tones.begin());
    }
  }
  if (chord.bassPitchClass && !tones.empty()) {
    // The bass goes below everything else; the same pitch class is not doubled
    // when it would land on the lowest chord tone.
    int bassPitch = tones.front() - mod12(tones.front() - *chord.bassPitchClass);
    if (bassPitch == tones.front()) bassPitch -= 12;
    tones.erase(std::remove_if(tones.begin(), tones.end(),
                               [&](int pitch) { return mod12(pitch) == *chord.bassPitchClass; }),
                tones.end());
    tones.insert(tones.begin(), bassPitch);
  }
  tones.erase(std::remove_if(tones.begin(), tones.end(), [](int pitch) { return pitch < kMinPitch || pitch > kMaxPitch; }),
              tones.end());
  std::sort(tones.begin(), tones.end());
  return tones;
}

}  // namespace maxdaw::music
