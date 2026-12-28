#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "core/live/LiveFolder.h"

// What an agent tells the human who watches: which step it is at, a finished part, a mix. It is
// kept in the live folder, not in a host: between two hosts the agent goes on working (it
// writes notes, puts recordings together), and what it says there is seen all the same.

namespace maxdaw::live {

struct Said {
  std::string id;
  std::int64_t at = 0;
  std::string by;
  std::vector<std::string> keys;  // Identity::keys
  // Of the project that was open when the agent gave a name to the song. It can be that song, or
  // the one before it ("Vou começar a Neblina"): what comes after tells, see LiveReader::meantBy.
  std::vector<std::string> beside;
  std::string instance;   // Identity::instance: where the agent worked then,
  std::string instances;  // and whose; set by tell()
  std::string title;
  std::string text;
  std::string next;  // what the agent will do then
  int step = 0;  // step 3 of 8; 0 = not given
  int of = 0;
  std::string part;             // what the audio is: a finished part, ...
  bool mix = false;             // ... or the whole song
  std::filesystem::path audio;  // our copy of it; empty without audio
  std::string source;           // where the agent has it
};

// Writes it down. Audio is copied, for the agent may write its file again or delete it at any
// moment, and a part that comes again replaces the one before. Throws E_NOT_FOUND, E_IO.
Said tell(Said what, const std::filesystem::path& audio);
Said saidFromJson(const std::string& id, const json& content);
// Words that so far are known by nothing but some of the `names` belong to a song: those from
// `since` on. An agent says what it is going to do before there is a host that knows the song.
void adoptSaid(const std::vector<std::string>& names, const std::vector<std::string>& keys, std::int64_t since);

}  // namespace maxdaw::live
