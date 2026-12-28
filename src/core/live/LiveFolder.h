#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "core/Json.h"

// Where the hosts of a user and the live window (docs/ARCHITECTURE.md section 12) meet:
//   <home>/.maxdaw/live/hosts/<pid>.json     what a host in which an agent works is doing, or did last
//                      /projects/<pid>.json  its project, for the picture
//                      /said/<id>.json       what an agent told the human with live.say
//                      /audio/               the parts and mixes it handed over
//                      /recordings/          copies of what the hosts recorded while the window ran
//                      /messages/<id>.json   what the human told the agents, who read it, the answers
//                      /requests/            what the window is asked to do
//                      /viewer.json          the window runs
//                      /settings.json        what the human chose in it
//                      /app/, /listen/       the window's own program, and the copy it renders to listen to
//                      /Open MaxDaw Live.exe what the human's icon starts (LiveShortcut.h)
//
// Files only: hosts come and go by the minute and have data directories of their own
// (MAXDAW_DATA_DIR), so no instances/ folder knows them all, and what they did has to outlive
// them. This folder does not follow MAXDAW_DATA_DIR.

namespace maxdaw::live {

// MAXDAW_LIVE_DIR, else the folder above.
std::filesystem::path directory();
// Whether that is the folder above: the one of the window that the human uses.
bool isUsersDirectory();
// False with MAXDAW_LIVE=off (tests, CI, the host that renders for the window): this process
// takes no part in any of it.
bool enabled();

// The object in a file; {} when it is not there, is being replaced, or is no JSON object.
json readObject(const std::filesystem::path& file);
// Atomically, creating the folder. A reader that is in the way for a moment is waited for.
// Throws E_IO.
void writeObject(const std::filesystem::path& file, const json& content);
// The .json files of a folder by name; none when it does not exist.
std::vector<std::filesystem::path> jsonFiles(const std::filesystem::path& folder);
template <typename T>
T valueOr(const json& object, const char* key, T fallback) {
  const auto it = object.is_object() ? object.find(key) : object.end();
  if (it == object.end()) return fallback;
  try {
    return it->template get<T>();
  } catch (const json::exception&) {
    return fallback;
  }
}

// Which song an agent works on. A song is recorded by many hosts, one after the other and side
// by side, so what belongs to it is found by a name that they share.
struct Identity {
  std::string instance;
  std::string song;               // MAXDAW_SONG or live.say --song: the name the agent gives it
  std::vector<std::string> keys;  // the newest first: the names under which it is known
  std::string title;              // for the human
  std::string part;               // what this host is about ("Violinos"), when its name says so
  std::vector<std::string> awaited = {};  // names it had, under which something the human said still waits
  bool shares(const std::vector<std::string>& others) const;
  // Under which there can be messages for it: also its title, for an agent that says what it is
  // going to do gives a name to a song that has no project yet, and the human answers there.
  std::vector<std::string> heardAs() const;
};
// From the names alone: "ni-samuel-violinos" is the part "Violinos" of "Samuel".
Identity identityFromNames(const std::string& instance, const std::string& song);
// Nothing else is known of them than some of these names.
bool onlyKnownBy(const std::vector<std::string>& keys, const std::vector<std::string>& names);
// Of one project, whatever its instance is called and whatever else that has open.
bool isProjectKey(const std::string& key);
// One text for a project's folder, by whatever path it was opened (a junction, a short name of
// Windows): what the human says to its agents has to reach the next host as well.
std::string folderKey(const std::filesystem::path& folder);
// Whether two hosts have the same instances/ folder, so that a name means one of them.
bool sameInstances(const std::string& a, const std::string& b);
// The same with a project that has a folder: that is what it is known by. The instance's name
// counts as well only when it can be about this music: for a project called "k", or one whose
// name or folder has the title in it. "opus-neblina" can be who works on what. It stays a part
// of the song unless it is called just like the song: "ni-samuel-violinos" in D:/Samuel/strings.
Identity identityOfProject(Identity base, const std::filesystem::path& directory, const std::string& name);
// Whether a project of that name is the music of the song itself, and not an instrument of it that
// has a project of its own. `song`: the name that the agent has given it, or none.
bool isSongItself(const std::string& project, const std::string& song);
// The same for a song the agent has named just now.
Identity withSong(Identity base, const std::string& song);
// What the instance's host says of itself, also when it has ended, else identityFromNames.
Identity identityOf(const std::string& instance, const std::filesystem::path& instances, const std::string& song);
// A host keeps its own up to date; elsewhere (the CLI) that of the instance it is told to use.
void setIdentity(Identity identity);
Identity identity();

// --- the window ------------------------------------------------------------------------
// The window holds the lock of that name for as long as it runs.
std::string viewerLockName();
void writeViewer(bool sound);  // this process; throws E_IO
void removeViewer();
bool viewerRuns();
std::string viewerVersion();  // of the MaxDaw whose window runs; empty: none does
// Asks the window for something: {"do": "show" | "listen" | "stop", ...}.
// The file is gone when the window has taken it. Throws E_IO.
std::filesystem::path request(const json& what);
std::vector<json> takeRequests();
// Starts it, unless it runs. Its program is a copy: a build folder with a running .exe in it
// can be neither rebuilt nor deleted. Throws E_NOT_FOUND without a maxdaw-host next to this
// program, E_IO. `automatic`: not the human but a host or an agent does, so it leaves a
// game or a film alone. An agent's environment is for its own hosts, and MAXDAW_AUDIO=off would
// make the window silent: it does not get that, unless it was the human who started this process,
// with `sameEnvironment`.
void startWindow(bool automatic = false, bool sameEnvironment = false);
// Somebody asks for it: it comes to the front, started if need be, and from now on by itself again.
// False when it ran already. Throws like startWindow(), and E_STATE when the one that runs hangs.
bool showWindow(bool byHuman, bool sameEnvironment = false);
// This process runs from such a copy.
bool isWindowProgram();
// Somebody could see it: this process is on the desktop the human looks at.
bool onHumansDesktop();

struct Settings {
  bool automatic = true;       // the window comes up when an agent works
  bool sound = false;          // recordings are heard while they are made
  bool withSong = false;       // and with them the rest of the song
  double volume = 0.8;         // 0..1
  bool onTop = false;
  std::string bounds;          // window position, as the window wrote it
  std::int64_t closedAt = 0;   // ms since 1970: the human closed it; 0 = they opened it since
  bool operator==(const Settings&) const = default;
};
// `known`: what holds for a setting that the file does not have. An earlier version writes only
// those that it knows, and a change of others does not make up for it.
Settings settings(const Settings& known = {});
void changeSettings(const std::function<void(Settings&)>& change, const Settings& known = {});  // throws E_IO

std::filesystem::path recordingsDirectory();
// A name for a new file, sorted by time and unique among all processes.
std::string newId();
// Removes what is a week old, and the oldest audio above the limit; the newest mix of each
// song goes last. Only what MaxDaw has made: the folder can be anywhere (MAXDAW_LIVE_DIR).
void clean();
// The same, unless some process has done it within a day.
void cleanDaily();

std::int64_t nowMs();
// When a file was written last, on the same clock; 0 = there is none.
std::int64_t modifiedMs(const std::filesystem::path& file);

}  // namespace maxdaw::live
