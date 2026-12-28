#pragma once

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <juce_graphics/juce_graphics.h>

#include "core/live/Instruments.h"
#include "core/live/LiveView.h"
#include "ui/live/LiveModel.h"
#include "ui/live/TrackSound.h"

namespace maxdaw::ui {

// One instrument of a song.
struct SongLine {
  // A track that is this instrument in the project of some host.
  struct Source {
    long long pid = 0;
    int number = 0;     // which project of that host: HostSeen::number
    std::string track;  // id
    std::string name;   // of the track
  };
  std::string key;   // of what it is a line, also when another host goes on with it
  std::string line;  // its name in TakePlayer::Hearing
  juce::String name;
  live::Family family = live::Family::Other;
  juce::Colour colour;
  std::vector<Source> sources;  // the one that is shown first; empty: there is only a recording
  std::shared_ptr<const Project> project;  // that one's; nullptr without one
  const Track* data = nullptr;   // in `project`
  std::string take;              // id of what can be heard of it; empty: nothing
  std::shared_ptr<const TrackSound> sound;  // of the track itself, when it is made of audio

  bool isFrom(long long pid, const std::string& track) const;
  // Whether it is in what that host records: `sounding` as in live::Doing.
  bool isHeardIn(long long pid, const std::optional<std::vector<std::string>>& sounding) const;
  bool isHeard() const { return !take.empty() || sound != nullptr; }
};

// The song as its instruments, out of all the projects that agents keep for it: a small one for
// each instrument, since many do not fit into memory together, and those in which the parts are
// put together. Of these the one worked on last is the song itself; each instrument is there
// once, with its family, and has the same place whichever host works on it. A host for a section
// ("Cordas") is none of them, however many tracks it has.
struct SongLines {
  std::vector<SongLine> lines;
  std::shared_ptr<const Project> ruler;    // whose bars are numbered; nullptr: nobody knows them
  const live::HostSeen* main = nullptr;    // in the song: whose project is the song; nullptr: none is
  double seconds = 0;                      // how long it is

  static SongLines of(const live::Song& song, const LiveModel::Snapshot& snapshot);
  // What plays when lines are muted or heard alone: of each line that has a sound.
  struct Voices {
    std::vector<live::Take> takes;
    std::vector<std::string> lines;
    std::map<std::string, std::shared_ptr<const TrackSound>> tracks;
    // Of each line that is heard, the one in `lines` with whose sound: a recording of a section is
    // that of several lines, which can only be muted together.
    std::map<std::string, std::string> with;
  };
  // The tracks of a version of now, which know better than any recording: by their ids, with the
  // names they had. A host that has another project open since gives the same ids to other tracks.
  struct Rendered {
    long long pid = 0;
    int number = 0;  // of the project in that host; -1: not known
    std::map<std::string, live::Take> tracks;
    std::map<std::string, std::string> names;
  };
  Voices voices(const live::Song& song, const Rendered& rendered = {}) const;
  // The same for one of them.
  Voices voice(const live::Song& song, const SongLine& line) const;
  const SongLine* find(const std::string& line) const;
  // Those that somebody means by a name: "Violas", also when that is a track of "Cordas", or all of
  // "Cordas".
  std::vector<const SongLine*> called(const std::string& name) const;
  // Of the take that voice() makes of a track.
  static std::string trackId(const SongLine& line) { return "track:" + line.line; }
};

}  // namespace maxdaw::ui
