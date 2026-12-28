#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "core/live/LiveFolder.h"
#include "core/live/Messages.h"
#include "core/live/Said.h"
#include "core/model/Project.h"

// The live folder as the window shows it: by song, for a song is made by many hosts.

namespace maxdaw::live {

// Something of a song to listen to.
struct Take {
  enum class Kind { Mix, Part, Recording };
  Kind kind = Kind::Recording;
  std::string id;
  std::string what;  // "Violas"
  std::string part;  // of a recording: what the host that made it is about
  std::string by;
  std::int64_t at = 0;  // when it was finished
  std::filesystem::path file;
  bool ours = true;     // a copy in the live folder; else the agent's own file, which it may need
  bool handed = false;  // by the agent (live.say); else what a host recorded
  double soundFrom = 0;  // seconds: what is before and after is silence. 0, 0 = not known
  double soundTo = 0;
  double seconds = 0;    // 0 = not known
  double peak = 0;       // linear; 0 = not known
  double startBeat = 0;  // of a recording
  double endBeat = 0;
  double startSec = 0;   // where it begins, on the song's own clock
  bool alone = false;    // one instrument, or one part: it can be played together with others
  bool growing = false;  // it is still being made: `file` gets longer, then its name ends in .wav
  std::string source;    // where the agent has it, or had it
};

// What a host is doing right now.
struct Doing {
  long long pid = 0;
  std::string text;  // "recording"
  std::string what;  // "Violas"; empty when `text` says it all
  std::string by;
  std::int64_t since = 0;
  double fraction = -1;  // negative: unknown
  bool recording = false;
  bool ofSong = false;   // of a recording: the song is being mixed, all of it or some bars, not one of its instruments
  double startBeat = 0;  // of a recording, and where it is
  double endBeat = 0;
  double beat = 0;
  // Names of the tracks that are heard in it; nullopt: a MaxDaw of before did not say, so it can be any.
  std::optional<std::vector<std::string>> sounding;
  Take take;  // of a recording: what there is of it so far; without an id there is no copy to listen to
};

struct HostSeen {
  long long pid = 0;
  std::string instance;
  std::filesystem::path instances;  // where port and token are
  std::filesystem::path data;
  std::filesystem::path directory;  // of the project; empty: not saved
  std::filesystem::path media;      // where the audio of its clips is, besides `directory`
  std::string project;
  int number = 0;  // which of the projects this host has had open: Session::projectNumber
  std::string part;
  std::string song;  // the name the agent has given it in MAXDAW_SONG
  bool running = false;
  bool window = false;
  bool sound = false;
  std::int64_t startedAt = 0;
  std::int64_t lastWork = 0;
  std::uint64_t revision = 0;  // of its project
};

struct FeedLine {
  std::int64_t at = 0;
  std::string kind;  // ActivityEvent::kind, "message", "reply"
  std::string by;
  bool human = false;
  std::string text;
  int count = 1;
  std::string message;  // id, for "message" and "reply"
  std::string take;     // id of what can be heard here
  std::string file;     // that a recording was written to
  std::vector<std::string> tracks;  // of the host `pid`
  std::vector<std::string> clips;
  long long pid = 0;
};

struct Song {
  std::vector<std::string> keys;
  std::string title;
  std::int64_t lastWork = 0;
  std::vector<HostSeen> hosts;  // the one that worked last first
  std::vector<Doing> doing;     // the same order
  std::vector<FeedLine> feed;   // oldest first
  std::vector<Take> mixes;      // newest first, all three
  std::vector<Take> parts;      // one of each name
  std::vector<Take> recordings;
  std::vector<Message> messages;  // oldest first
  std::string saidText;  // what the agent said last, what it said would come then, and when
  std::string saidNext;
  std::int64_t saidAt = 0;
  int step = 0;
  int of = 0;

  bool running() const;
  // What to play when the human wants to hear the song: the mix, else all parts together, else
  // the last recording. Empty: nothing yet.
  std::vector<Take> toListenTo() const;
  // The parts as they are now: those the agent has handed over, and of each other instrument
  // the newest recording of all it plays.
  std::vector<Take> together() const;
  // When the music, or how it sounds, was last changed; 0 = not known.
  std::int64_t changedAt() const;
  const Take* findTake(const std::string& id) const;
};

struct View {
  std::vector<Song> songs;  // the one worked on last first
  // The first of the keys that a song has counts: a further one can have come to be another's, with
  // a sentence of which it has turned out whose it is.
  const Song* find(const std::vector<std::string>& keys) const;
};

// Not thread-safe. Files that have not changed are not read again: a day of work leaves
// hundreds of hosts behind.
class LiveReader {
 public:
  View read();
  // False when read() would say what it said the last time.
  bool changed();
  // What a host has or had open, as last written. nullptr when there is none.
  std::shared_ptr<const Project> project(long long pid);

 private:
  struct Stamp {
    std::filesystem::file_time_type time;
    std::uintmax_t size = 0;
    bool operator==(const Stamp&) const = default;
  };
  // A project that agents have worked on, in the host that has it open or had it before.
  struct Worked {
    std::string instance;
    std::string instances;
    std::vector<std::string> keys;
    std::string title;
    std::int64_t from = 0;  // ActivityLog::music
    std::int64_t to = 0;
  };
  struct HostFile {
    Stamp stamp;
    bool used = false;
    std::vector<std::string> keys;
    std::string title;
    long long startedAt = 0;
    bool ended = false;
    HostSeen host;
    std::vector<Doing> doing;
    std::vector<FeedLine> feed;
    std::vector<Take> takes;  // files of the agent's
    std::vector<Worked> worked;
  };
  struct TextFile {
    Stamp stamp;
    bool used = false;
    json content;
  };
  static HostFile parseHost(const json& status);
  const json& object(const std::filesystem::path& file, const Stamp& stamp);
  void readHosts(View& view);
  void readTakes(View& view);
  Song& songOf(View& view, const std::vector<std::string>& keys, const std::string& title);
  // The project that the agent meant when it gave a name to the song; empty: none that is known.
  std::vector<std::string> meantBy(const Said& said) const;

  std::map<std::filesystem::path, HostFile> hosts_;
  std::vector<Worked> worked_;
  std::map<std::filesystem::path, TextFile> texts_;
  std::vector<std::filesystem::file_time_type> folders_;  // as read() found them
  std::int64_t readAt_ = 0;
  std::int64_t lookAgainAt_ = 0;  // whatever the folders say; 0 = never
  bool someRunning_ = false;
  struct CachedProject {
    std::filesystem::file_time_type time;
    std::shared_ptr<const Project> project;
  };
  std::map<long long, CachedProject> projects_;
};

// One line per song with what is going on, for live.status.
json viewJson(const View& view);
std::string viewText(const View& view);

}  // namespace maxdaw::live
