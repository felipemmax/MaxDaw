#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "core/model/Project.h"

// Standard MIDI File (.mid) reading and writing, types 0 and 1.
//
// Reading gives one ImportedTrack per (file track, MIDI channel) that has events,
// with beats counted from the start of the file, plus the file's tempo and
// time-signature maps. Channel 10 is the General MIDI drum channel.
//
// Writing produces a type 1 file at 480 ticks per quarter note: a conductor track
// (tempo, time signatures, markers) and one track per project track with MIDI
// clips. Notes are written as the clips play them: a note that starts past the end
// of its clip is left out and one that rings past it is cut there.
//
// Track hints kept in Track::extra (no model change): "midiChannel" (1..16; 10 marks
// a drum track) and "gmProgram" (0..127). Import sets them, export honours them.

namespace maxdaw::midifile {

inline constexpr int kTicksPerQuarter = 480;
inline constexpr const char* kExtraChannel = "midiChannel";
inline constexpr const char* kExtraProgram = "gmProgram";

struct ImportedTrack {
  std::string name;
  int channel = 1;   // 1..16
  bool drums = false;
  int program = -1;  // first program change on the channel, -1 when there is none
  std::vector<Note> notes;      // sorted by start, then pitch
  std::vector<CcEvent> cc;
  std::vector<BendEvent> bend;
};

struct Imported {
  int format = 1;                     // 0, 1 or 2 as stored in the file
  std::vector<TempoPoint> tempo;      // valid for Project::tempo: starts at beat 0, strictly increasing
  std::vector<TimeSigPoint> timeSig;  // valid for Project::timeSig
  bool hasTempo = false;              // the file carried tempo events (otherwise `tempo` is the 120 default)
  bool hasTimeSig = false;
  std::vector<ImportedTrack> tracks;  // only tracks that have notes, controllers or bends
  double lengthBeats = 0;             // last event of the file, end-of-track included
};

// Both throw CommandError: E_NOT_FOUND / E_IO for the file, E_INVALID for bytes
// that are not a Standard MIDI File.
Imported read(const std::vector<std::uint8_t>& bytes);
Imported readFile(const std::filesystem::path& path);

struct ExportOptions {
  std::vector<std::string> tracks;                 // track ids; empty = every track with MIDI clips
  std::optional<std::pair<double, double>> range;  // project beats [start, end); the file starts at `start`
};

struct ExportSummary {
  int tracks = 0;
  int notes = 0;
  double lengthBeats = 0;
};

// Throws CommandError E_NOT_FOUND for an unknown track id and E_INVALID for an
// empty range.
std::vector<std::uint8_t> write(const Project& project, const ExportOptions& options, ExportSummary* summary = nullptr);

}  // namespace maxdaw::midifile
