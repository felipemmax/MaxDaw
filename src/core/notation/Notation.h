#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "core/model/Project.h"

// The compact note notation of docs/ARCHITECTURE.md section 7: what agents write
// (clip.write) and read (clip.get, clip.show). It is an I/O format, not storage:
// parse() turns text into notes with clip-relative beats, print() turns notes back
// into canonical text that parse() reads to the same notes.
//
// GRAMMAR (EBNF; tokens are separated by whitespace, newlines included)
//
//   sequence = { item } ;
//   item     = note | chord | rest | cursor | bar | group ;
//   note     = pitch , suffixes ;
//   chord    = "[" , member , { ws , member } , "]" , suffixes ;
//   member   = pitch , [ "!" , velocity ] ;              (* no duration inside a chord *)
//   rest     = "r" , [ [ ":" ] , duration ] , [ "*" , count ] ;
//   cursor   = "@" , number                              (* go to this beat of the clip *)
//            | "@+" , number | "@-" , number             (* move forward / back *)
//            | "@b" , integer , [ "+" , number ] ;       (* start of bar N of the clip, plus beats *)
//   bar      = "|" ;
//   group    = "(" , sequence , ")" , [ "*" , count ] ;  (* repeat: as if written out count times *)
//   suffixes = { ":" , duration | "!" , velocity } , [ "~" | "*" , count ] ;
//   pitch    = letter , { accidental } , octave          (* C4 = 60; c4, Db3, F#-1, B♭2 *)
//            | integer                                   (* MIDI note number 0..127 *)
//            | drum ;                                    (* kick snare hh ohh crash ride ... *)
//   letter   = "A".."G" | "a".."g" ;
//   accidental = "#" | "b" | "x" | "♯" | "♭" ;
//   octave   = [ "-" ] , digit , { digit } ;             (* -1 .. 9 *)
//   duration = atom , { "+" , atom } ;                   (* "+" ties: h+e = 2.5 beats *)
//   atom     = ( "w" | "h" | "q" | "e" | "s" | "t" ) , [ "3" ] , { "." }
//            | number ;                                  (* beats: 1.5, 0.25, 2/3 *)
//   velocity = integer                                   (* 1..127 *)
//            | "ppp" | "pp" | "p" | "mp" | "mf" | "f" | "ff" | "fff" ;
//   number   = digits , [ "." , digits ] | digits , "/" , digits ;
//   count    = integer ;                                 (* 1..1000 *)
//
// SEMANTICS
//
//   * A cursor starts at beat 0 of the clip. A note or chord is placed at the cursor
//     and the cursor advances by its duration; a rest only advances.
//   * w h q e s t = 4, 2, 1, 0.5, 0.25, 0.125 beats (a beat is a quarter note). "3" makes
//     a triplet (e3 = 1/3 beat), each "." adds half of the previous value (q. = 1.5).
//     After a letter or octave digit the ":" may be dropped: C4q, rq, C4e. are fine;
//     a numeric duration always needs it (C4:1.5).
//   * Duration and velocity are STICKY: when omitted they are those of the previous
//     note, chord or rest (duration) / note or chord (velocity). They start at q and 100.
//     ppp..fff = 16 33 49 64 80 96 112 127.
//   * "~" after a note or chord: do not advance, so the next item starts at the same
//     beat (layering). "@" moves the cursor freely, e.g. "@0" to write a second voice.
//   * "*N" repeats a note, chord or rest N times in a row; "( ... )*N" repeats a group.
//   * "|" is a bar line. In the middle of a bar it advances to the next bar line (the
//     rest of the bar stays silent). On a bar line it does nothing, except right after
//     another "|", where it skips one empty bar. It doubles as a check: when the notes
//     since the previous bar line overflowed the bar, ParseResult::warnings names the
//     bar, because the jump to the following bar line then leaves a hole.
//   * Commas are treated as whitespace.
//   * A velocity inside a chord ("[C4 E4!60 G4]") applies to that member only.
//
// Parsed times within 1e-9 of a multiple of 1/960 beat are snapped to it, so sums of
// triplets and dotted values land exactly on the grid.

namespace maxdaw::notation {

// Where the bar lines are, in clip-relative beats.
struct BarGrid {
  // First bar line strictly after `beat`.
  std::function<double(double beat)> next;

  // Bars of `barLength` beats; `firstBarLine` is any one bar line (0 = the clip
  // starts on a bar line).
  static BarGrid uniform(double barLength = 4.0, double firstBarLine = 0.0);
  // The project's bar lines as seen from a clip starting at `clipStart`.
  static BarGrid forClip(const Project& project, double clipStart);

  bool isBarLine(double beat) const;
  // The bar line at or before `beat` (bar lines exist before 0 too).
  double barStart(double beat) const;
};

struct ParseOptions {
  BarGrid grid = BarGrid::uniform();
  double defaultDuration = 1.0;
  int defaultVelocity = 100;
};

struct ParseResult {
  std::vector<Note> notes;  // sorted by start, then pitch
  double cursor = 0;        // where the cursor ended
  double end = 0;           // furthest beat reached by the cursor or by a note end
  std::vector<std::string> warnings;  // overfull bars; at most a handful
};

// Throws CommandError E_INVALID: "notation: token 5 'H4' (column 17): ..." with a
// hint that says what was expected.
ParseResult parse(std::string_view text, const ParseOptions& options = {});

struct PrintOptions {
  BarGrid grid = BarGrid::uniform();
  bool drums = false;         // print GM drum names (kick, snare, hh, ...) where one exists
  bool flats = false;         // Db4 instead of C#4
  double defaultDuration = 1.0;  // must match the reader's defaults
  int defaultVelocity = 100;
};

// Canonical text for `notes` (any order). Simultaneous notes of equal length become
// chords; overlapping material is written as extra voices, one per line, each
// starting with "@<beat>". parse(print(x)) gives x back (times within 1e-9 beat).
std::string print(const std::vector<Note>& notes, const PrintOptions& options = {});

// Beats for a duration written in the notation ("q", "e3", "h+e", "1.5", "2/3").
// Throws CommandError E_INVALID.
double parseDuration(std::string_view text);
// Shortest notation for a duration or beat position: "q.", "e3", "2.5", "23/96".
std::string durationText(double beats);
std::string numberText(double value);

// Rounds to the nearest 1/960 beat when within 1e-9 of it; otherwise unchanged.
double snapBeat(double beat);

// The grammar and semantics above as help text (used by `help clip.write`).
const char* grammarHelp();

}  // namespace maxdaw::notation
