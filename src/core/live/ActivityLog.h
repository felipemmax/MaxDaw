#pragma once

#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "core/Json.h"
#include "core/commands/CommandContext.h"

namespace maxdaw {

// One thing that happened in a project, in words for somebody who makes music.
struct ActivityEvent {
  std::uint64_t id = 0;   // stays the same when the event is repeated
  std::uint64_t seq = 0;  // grows with every change of the log: ActivityLog::since
  std::int64_t at = 0;    // ms since 1970, of the last repetition
  std::string by;         // caller name
  std::string byKind = "agent";
  std::string kind;  // "edit" | "comment" | "sound" | "recording" | "measure" | "project"
  std::string text;
  int count = 1;     // how many times in a row (setting one plugin parameter after the other)
  std::vector<std::string> tracks;  // ids of what changed, for the picture
  std::vector<std::string> clips;
  std::optional<double> start;  // project beats
  std::optional<double> end;
  std::string file;     // audio to listen to,
  std::string what;     // what sounds in it: "Violas",
  bool mix = false;     // that it is the whole song,
  bool alone = false;   // or one instrument
  bool silent = false;  // nothing sounds in it
  // Events that follow each other with the same non-empty key are one that is repeated; it then
  // says `repeatedText`, when there is one, instead of its last step.
  std::string key;
  std::string repeatedText;

  json toJson() const;
};

// What a host did and is doing, for a window that shows it to the human (docs/ARCHITECTURE.md
// section 12). Thread-safe, and never waits for the message thread: it can be read while a
// plugin takes half a minute to load there.
class ActivityLog {
 public:
  static constexpr std::size_t kMaxEvents = 200;
  static constexpr std::int64_t kRepeatWindowMs = 15000;

  // A command that takes long enough to be looked at, while it runs.
  struct Work {
    std::uint64_t id = 0;
    std::string command;
    std::string text;  // "recording", "loading Kontakt 8"
    std::string by;
    std::string byKind = "agent";
    std::int64_t since = 0;
    double fraction = -1;  // 0..1; negative: unknown
    std::string message;
  };

  // Sets id, seq and, when it is 0, `at`.
  void add(ActivityEvent event);

  std::uint64_t begin(std::string command, std::string text, const CallerInfo& caller);
  void progress(std::uint64_t work, double fraction, const std::string& message);
  void end(std::uint64_t work);

  // The project, or what a plugin in it does, is not what it was.
  void projectTouched();
  std::uint64_t revision() const;
  // When an agent last did something that counts as work, ms since 1970; 0 = never.
  std::int64_t lastAgentWork() const;
  // From when to when agents have worked on the music that is open: edits, sounds, recordings, not
  // saving it. 0, 0 = not at all.
  struct Span {
    std::int64_t from = 0;
    std::int64_t to = 0;
  };
  Span music() const;
  // The same, at its end: another project is open, and since() tells no more of the one before.
  Span turn();

  // {"seq", "revision", "lastAgentWork", "running": [...], "events": [...]}: the events with a
  // seq above `after`, oldest first, at most the last `limit`.
  json since(std::uint64_t after, std::size_t limit = kMaxEvents) const;

  static std::int64_t now();

 private:
  mutable std::mutex mutex_;
  std::deque<ActivityEvent> events_;  // by seq
  std::vector<Work> running_;
  std::uint64_t seq_ = 0;
  std::uint64_t lastEventId_ = 0;
  std::uint64_t lastWorkId_ = 0;
  std::uint64_t revision_ = 1;
  std::int64_t lastAgentWork_ = 0;
  Span music_;
  std::uint64_t turnedAt_ = 0;  // seq
};

}  // namespace maxdaw
