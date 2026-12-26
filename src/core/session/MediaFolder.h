#pragma once

#include <cstdint>
#include <filesystem>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

// Where a project's big files live.
//
// A project folder is meant for Git: project.json and plugin-state/ are small and
// versioned. Audio is neither, so it can live elsewhere, on another drive: with a media
// root set, a project's audio is in
//   <media root>/<media id>/audio     files its clips play (imports, recordings)
//                          /renders   exports
//                          /history   older exports kept for comparison
// and project.json holds only the id ("media") and paths like "audio/vox.wav". The same
// project.json therefore works on every computer, wherever its media root is. Without a
// media root the three folders are inside the project folder (and ignored by its
// .gitignore).
//
// Whose folder, which places, which name. The id is the identity of the SONG and travels with
// project.json, so one computer can have several project folders with the same id: a copy made
// in Explorer, two clones or worktrees of one repository. Three rules cover all of it.
//
// 1. Whose a media folder is, its marker says (maxdaw-media.json): the project folder it was
//    written for, by path and by the number the file system gave that folder, which survives a
//    rename or a move on its drive and is new in a copy (util/FolderIdentity.h). In this order:
//      the folder with that number, whatever it is called now, if it still holds this song;
//      the folder with that path, if it does, or if its drive is not connected;
//      else its project is gone, and the next one that opens the song takes the folder over.
//        The marker then also names the project that is gone ("from"), whose recordings may be
//        in it: it can have been moved to another drive. media.move copies those that this one
//        does not use, and leaves them there; on the way into the project folder, where that
//        project would find nothing, it leaves all of them. What was written after the takeover
//        ("takenOver") is this project's like anything else.
//    A project that finds somebody else's name is a copy, and gets a folder of its own,
//    "<song>-2". Which one is its own a project remembers in its .maxdaw/media.json (never in
//    Git, never in project.json, which says "<song>"), and it takes an id that project.json
//    brings from elsewhere (a git merge) for its own from then on. A project without an id takes
//    the one that the same folder has in another worktree of its repository, so that both say
//    the same when they are merged; else, when versions of it are in Git, the one that every
//    clone makes from its first commit; else a random one, never one guessed from its path. It
//    is written at the first save, with or without a media root: clones made later agree on it.
//
// 2. A file is looked up in the project's own places first: its media folder, the project
//    folder, its folders below earlier media roots and under earlier ids. Only then in borrowed
//    ones, which are read and never written to or emptied: those of the projects it was copied
//    from ("reads"), then every other folder of the song on this computer ("<song>",
//    "<song>-N"), then the same project folder in the other worktrees of its Git repository,
//    because a merge brings the clips of a worktree but not their audio. The next save, or
//    media.move, copies what is used from them. So nobody ever plays another one's file while
//    having one of that name, and choosing another root makes nothing disappear. Clones that
//    keep their audio in the project folders do not find each other's: it has to be copied.
//
// 3. A name like "audio/vox.wav" has to mean one recording for everybody who gets the
//    project.json. When somebody else could give it to another one (the project is in a Git
//    repository, the song has other folders here, or a media root is not connected),
//    Session::storeAudio adds what the content hashes to: "audio/vox-3fa2c1.wav".

namespace maxdaw::media {

struct Root {
  std::filesystem::path path;  // empty: no media root, audio stays in the project folders
  std::string source;          // "env" (MAXDAW_MEDIA_DIR), "settings" (media.set) or ""
};

// The media root of this computer: MAXDAW_MEDIA_DIR, else "mediaRoot" in settings.json.
Root configuredRoot();
// Writes "mediaRoot" to settings.json; an empty path removes it. The root it replaces is
// remembered in formerRoots(). Throws E_IO.
void configureRoot(const std::filesystem::path& root);
// The media roots of this computer before the present one, newest first ("formerMediaRoots"
// in settings.json). The answer may be a second old: it is asked while painting.
std::vector<std::filesystem::path> formerRoots();

inline constexpr const char* kMarkerFileName = "maxdaw-media.json";  // in a media folder: whose it is
inline constexpr const char* kLocalFileName = "media.json";          // in <project>/.maxdaw: which one is its own

// "Cinzas-3fa2c1": the folder's name and a random suffix; no folder below `root` or a former
// root has that name.
std::string newId(const std::filesystem::path& projectDirectory, const std::filesystem::path& root);
// The id for a project that is in Git already, from versions without one: made from the commit
// that brought it, so every clone gives it the same and merging them does not conflict over it.
// "" when it is in none. Runs git; never throws.
std::string idFromGit(const std::filesystem::path& projectDirectory);

// A place that was another project's, which is gone.
struct TakenOver {
  std::filesystem::path place;
  std::filesystem::path project;
  // When, in milliseconds since 1970: a file written later is none of that project's.
  std::int64_t at = std::numeric_limits<std::int64_t>::max();
};

// The media folder of one project folder, and where else its audio is looked for.
struct Home {
  std::string id;                               // its name below the media root; "" = none
  std::string song;                             // what project.json has to say: the id without the "-2" of a copy
  std::filesystem::path folder;                 // audio/, renders/ and history/ are here
  std::vector<std::filesystem::path> places;    // where files are looked up, in this order; `folder` first
  std::vector<std::filesystem::path> borrowed;  // the last of them: not its own
  // Those of `borrowed` that belong to this folder in the main worktree, when it is in another
  // one: they stay when this one is removed.
  std::vector<std::filesystem::path> ofMainTree;
  std::vector<TakenOver> takenOver;  // own ones
  std::vector<std::string> reads;  // what it was copied from: media ids, and full paths of project folders
  std::filesystem::path original;  // the project it is a copy of, when there is one
  bool hasRelatives = false;       // other media folders of the song are, or were, on this computer
  bool available = true;           // the media root is there now
  bool settled = true;             // whose folder it is could be written down
};

// Finds the media folder of `projectDirectory`, whose project.json says `songId` ("" = it has
// none), and makes it its own: creates it with its marker, or updates the marker. With an
// empty `root` that is a folder it still has below a former root, or the project folder.
// `drawnId`: the song (Home::song) that a project without one got from the last call, for when it
// could not be written down. `emptied` is a folder media.move is about to give up. Never throws: what
// cannot be written now (settled = false) is for the next call.
Home claimHome(const std::filesystem::path& projectDirectory, const std::string& songId, const std::filesystem::path& root,
               const std::string& drawnId = {}, const std::filesystem::path& emptied = {});
// Whether `folder`, which need not be there, is or was one that this song's audio/, renders/
// and history/ are in: one of its places, or named like one of its media folders or like the
// project folder, for one on another computer.
bool isFolderOfSong(const Home& home, const std::filesystem::path& projectDirectory, const std::filesystem::path& folder);
// Another project is being saved into this folder: what .maxdaw/ said is replaced. `id` is its
// new media folder ("" = none), `reads` what it is a copy of (Home::reads; empty = it is none).
void startHome(const std::filesystem::path& projectDirectory, const std::string& id, const std::vector<std::string>& reads);
// media.move has taken what the project uses out of a folder it had taken over. The rest is
// not its own: the folder goes back to the project that is gone, and nobody takes it over again.
void leaveBehind(const std::filesystem::path& mediaFolder);
// Removes a project's own media folder when nothing but the marker is left in it.
void removeIfEmpty(const std::filesystem::path& mediaFolder);

// "Cinzas-3fa2c1": the folder's name and a hash of its path, for names that have to be the
// same every time (instances, locks). Not a media id.
std::string idForDirectory(const std::filesystem::path& projectDirectory);
// Whether `id`, read from a project.json, is a plain folder name (it becomes a path).
bool isValidId(std::string_view id);

// Absolute path of `file` as a clip names it. Relative: in the first of the project's places
// that has it (Home::places, as the last claimHome() for this folder found them), else where
// it belongs (`mediaDirectory`). Absolute paths are returned unchanged. A relative path that
// leads out of the project's folders names no file.
std::filesystem::path resolve(const std::filesystem::path& projectDirectory, const std::filesystem::path& mediaDirectory,
                              std::string_view file);

// Throws CommandError E_IO, with a hint, when `mediaDirectory` is on a drive or below a
// root that is not there now (a disconnected disk). Creates nothing.
void requireAvailable(const std::filesystem::path& mediaDirectory);

}  // namespace maxdaw::media
