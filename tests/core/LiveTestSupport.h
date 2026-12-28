#pragma once

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include "TestSupport.h"
#include "core/live/LiveFolder.h"
#include "core/model/Project.h"
#include "core/rpc/InstanceDiscovery.h"
#include "core/util/AppPaths.h"

// For the tests of MaxDaw Live. TestEnvironment.cpp switches it off for all others.

namespace maxdaw::test {

// Sets an environment variable of this process and puts back what was there. On Windows an
// empty value is the same as none.
class ScopedVariable {
 public:
  ScopedVariable(std::string name, const std::string& value) : name_(std::move(name)), before_(environmentVariable(name_)) { set(value); }
  ~ScopedVariable() { set(before_); }
  ScopedVariable(const ScopedVariable&) = delete;
  ScopedVariable& operator=(const ScopedVariable&) = delete;

  void set(const std::string& value) {
#if defined(_WIN32)
    _wputenv_s(files::fromUtf8(name_).c_str(), files::fromUtf8(value).c_str());
#else
    value.empty() ? unsetenv(name_.c_str()) : setenv(name_.c_str(), value.c_str(), 1);
#endif
  }

 private:
  std::string name_;
  std::string before_;
};

// MaxDaw Live is on, in an empty live folder of its own that does not exist yet, speaks
// English, and this process is about no song in particular. All of it ends with the scope.
class LiveScope {
 public:
  LiveScope() { actAs("default"); }
  ~LiveScope() { actAs("default"); }
  LiveScope(const LiveScope&) = delete;
  LiveScope& operator=(const LiveScope&) = delete;

  // The live folder. Its name has an accent, as a user's home folder can.
  std::filesystem::path path() const { return temp_.path() / files::fromUtf8("ao vivo ção"); }
  // For what is not in the live folder: an agent's own files, a data directory.
  const std::filesystem::path& outside() const { return temp_.path(); }

  // What live::identity() says: this process is the host `instance`, working on `song`.
  void actAs(const std::string& instance, const std::string& song = {}) { live::setIdentity(live::identityFromNames(instance, song)); }
  void speak(const std::string& language) { language_.set(language); }
  void nameSong(const std::string& song) { song_.set(song); }

 private:
  TempDir temp_;
  ScopedVariable on_{"MAXDAW_LIVE", "on"};
  ScopedVariable folder_{"MAXDAW_LIVE_DIR", files::toUtf8(path())};
  ScopedVariable song_{"MAXDAW_SONG", ""};
  ScopedVariable language_{"MAXDAW_LANG", "en"};
};

// As if the file (or folder) had been written that long ago.
inline void makeOlder(const std::filesystem::path& file, std::chrono::milliseconds age) {
  std::filesystem::last_write_time(file, std::filesystem::file_time_type::clock::now() - age);
}

// The parts of a small project: "Violas" with 48 notes in the first 32 beats is
//   Project project = smallProject("Samuel");
//   addNotes(project, addTrack(project, "Violas"), 0, 32, 48);
inline Project smallProject(const std::string& name) {
  Project project;
  project.name = name;
  return project;
}

// Returns the id of the track.
inline std::string addTrack(Project& project, const std::string& name) {
  Track track;
  track.id = project.allocId(idPrefix::track);
  track.name = name;
  project.tracks.push_back(std::move(track));
  return project.tracks.back().id;
}

// A MIDI clip with `count` notes spread evenly over it. Returns its id.
inline std::string addNotes(Project& project, const std::string& track, double start, double length, int count) {
  Clip clip;
  clip.id = project.allocId(idPrefix::clip);
  clip.start = start;
  clip.length = length;
  for (int i = 0; i < count; ++i) clip.notes.push_back({length * i / count, length / count, 60 + i % 12, 90});
  Track& owner = project.requireTrack(track);
  owner.clips.push_back(std::move(clip));
  return owner.clips.back().id;
}

// What a host writes to hosts/<pid>.json (HostLink::publish), for one that need not exist.
// It runs when `startedAt` is that of a process: json status = hostStatus(...); then change it.
inline json hostStatus(long long pid, const live::Identity& who, std::int64_t lastWork = live::nowMs()) {
  return {{"pid", pid},
          {"startedAt", 1},
          {"instance", who.instance},
          {"instances", "C:/nowhere/instances"},
          {"data", "C:/nowhere"},
          {"version", "0.0.0"},
          {"keys", who.keys},
          {"title", who.title},
          {"part", who.part},
          {"song", who.song},
          {"window", false},
          {"sound", false},
          {"dir", ""},
          {"project", "k"},
          {"log", {{"seq", 0}, {"revision", 1}, {"lastAgentWork", lastWork}, {"running", json::array()}, {"events", json::array()}}}};
}

inline void writeHost(const json& status) {
  live::writeObject(live::directory() / "hosts" / (std::to_string(status.at("pid").get<long long>()) + ".json"), status);
}

}  // namespace maxdaw::test
