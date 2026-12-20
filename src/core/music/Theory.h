#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Small music-theory helpers: note names, scales, chords, the General MIDI drum map
// and program names. Pure functions over MIDI note numbers (C4 = 60, C-1 = 0).
// They back the music.* commands and the note notation (core/notation/Notation.h).

namespace maxdaw::music {

inline constexpr int kMinPitch = 0;
inline constexpr int kMaxPitch = 127;

// --- note names ---------------------------------------------------------------

// "C#4" (or "Db4" with flats). C4 = 60, so 0 = "C-1" and 127 = "G9".
std::string noteName(int pitch, bool flats = false);
// "C#" / "Db" for a pitch class 0..11.
std::string pitchClassName(int pitchClass, bool flats = false);

struct ParsedPitchClass {
  int pitchClass = 0;        // 0..11
  int letter = 0;            // 0..6 for C D E F G A B
  int accidental = 0;        // semitones, negative = flat
  std::size_t consumed = 0;  // bytes of the input that were used
};
// Reads a letter A-G (any case) and its accidentals at the start of `text`:
// '#' or U+266F sharp, 'b' or U+266D flat, 'x' double sharp, U+266E natural.
// nullopt when `text` does not start with a note letter.
std::optional<ParsedPitchClass> parsePitchClass(std::string_view text);

struct ParsedNoteName {
  int pitch = 0;             // may be outside 0..127: the caller reports the range
  std::size_t consumed = 0;  // bytes used: letter, accidentals, octave
};
// "C4", "f#3", "Bb-1". nullopt when there is no letter or no octave number.
std::optional<ParsedNoteName> parseNoteName(std::string_view text);

// Equal-tempered frequency, A4 = 440 Hz.
double pitchToHz(int pitch);

// --- General MIDI drums ---------------------------------------------------------

struct DrumName {
  const char* name;  // notation name, e.g. "kick"
  int pitch;         // GM percussion key
  const char* gm;    // General MIDI name, e.g. "Bass Drum 1"
};
// The names the notation accepts, canonical ones first (the first entry for a
// pitch is the one the printer uses).
const std::vector<DrumName>& drumNames();
// Case-insensitive lookup of a notation drum name.
std::optional<int> drumPitch(std::string_view name);
// Canonical notation name for a GM percussion key, or nullptr when it has none.
const char* drumNameForPitch(int pitch);
// General MIDI name of a percussion key 35..81, or nullptr.
const char* gmPercussionName(int pitch);

// --- General MIDI programs -------------------------------------------------------

// Name of program 0..127 ("Acoustic Grand Piano"); nullptr outside that range.
const char* gmProgramName(int program);

// --- scales -------------------------------------------------------------------------

struct ScaleType {
  const char* name;                    // "major", "dorian", "harmonic minor", ...
  std::vector<const char*> aliases;    // "ionian", "maj", ...
  std::vector<int> intervals;          // semitones above the root, ascending, starts with 0
};
const std::vector<ScaleType>& scaleTypes();

struct Scale {
  std::string root;                 // as spelled by the caller, normalised: "F#", "Bb"
  int rootPitchClass = 0;
  std::string type;                 // canonical scale-type name
  std::vector<int> intervals;
  std::vector<std::string> notes;   // spelled degree names: D E F G A Bb C
};
// "D minor", "Dm", "F# dorian", "Bb", "A harmonic minor", "C minor pentatonic".
// Throws CommandError E_INVALID with the list of known scale types.
Scale parseScale(std::string_view key);

// Diatonic triads of a seven-note scale ("Dm", "Edim", "F", ...); empty otherwise.
std::vector<std::string> diatonicTriads(const Scale& scale);

// --- chords -------------------------------------------------------------------------

struct Chord {
  std::string name;                 // normalised: "F#m7b5/A"
  std::string root;
  int rootPitchClass = 0;
  std::string quality;              // "", "m", "maj7", ...
  std::vector<int> intervals;       // semitones above the root
  std::optional<int> bassPitchClass;  // slash bass
  std::vector<std::string> notes;   // chord tones spelled from the root (bass first when given)
};
// "C", "Am", "Cmaj7", "F#m7b5", "Bb7/D", "Gsus4", "Dadd9". Throws CommandError
// E_INVALID listing the known qualities.
Chord parseChord(std::string_view name);
// MIDI pitches with the root in `octave` (C4 = 60), ascending; a slash bass is
// placed below the root. `inversion` moves that many of the lowest chord tones
// up an octave. Pitches that would leave 0..127 are dropped.
std::vector<int> chordPitches(const Chord& chord, int octave = 4, int inversion = 0);

std::vector<std::string> chordQualities();

}  // namespace maxdaw::music
