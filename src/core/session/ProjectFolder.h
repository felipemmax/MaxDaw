#pragma once

#include <filesystem>
#include <string>
#include <vector>

// What MaxDaw keeps in a project folder besides the project itself, so that the folder
// can be a Git repository (or be inside one) and a human can open it with a double-click:
//
//   .gitignore           audio, exports and this computer's files stay out of Git
//   .gitattributes       project.json always with LF, plugin state as binary
//   Open in MaxDaw.exe   opens the project in the MaxDaw window (src/launcher); a copy of
//                        maxdaw-open.exe, which sits next to maxdaw-host.exe
//   .maxdaw/open.ini     for the launcher: the data directory when MAXDAW_DATA_DIR names one,
//                        and the MaxDaw that saved the project last, for when apps.txt
//                        below knows none (OpenInfo.h)
//
// The first two are written when they are missing and never touched again: the user may
// edit them. The last two belong to this computer and are ignored by Git.

namespace maxdaw {

inline constexpr const char* kLauncherFileName = "Open in MaxDaw.exe";
inline constexpr const char* kLauncherSourceName = "maxdaw-open.exe";
inline constexpr const char* kLocalDir = ".maxdaw";
inline constexpr const char* kOpenInfoFileName = "open.ini";
// <data>/apps.txt: paths of the MaxDaw programs that ran on this computer. The launcher
// starts the first one that is still there.
inline constexpr const char* kAppListFileName = "apps.txt";

struct PreparedFolder {
  std::vector<std::string> written;   // names of the files created or refreshed
  std::vector<std::string> problems;  // what could not be written, and why
};

// Copies maxdaw-open.exe, which sits next to this program, to `target`, unless that is the same
// already: false. Throws E_IO, also when there is none.
bool copyLauncher(const std::filesystem::path& target);

// Creates what is missing in `projectDirectory`. Never throws: a project that was saved
// is saved, whatever happens to these.
PreparedFolder prepareProjectFolder(const std::filesystem::path& projectDirectory);

// Remembers `hostExecutable` in <data>/apps.txt; never throws. Called by a host when it
// starts. One that a human opened goes first: after an update "open the new MaxDaw once" is
// all it takes. The others (an agent's, a build of its own) only go to the end, when they
// are not listed yet: an agent does not decide which MaxDaw opens the human's projects.
// `data`: another data directory than that of this process.
void rememberApp(const std::filesystem::path& hostExecutable, bool openedByHuman, const std::filesystem::path& data = {});

}  // namespace maxdaw
