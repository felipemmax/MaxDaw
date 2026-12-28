#pragma once

#include <filesystem>
#include <optional>
#include <string>

// MaxDaw Live within reach of the human. Agents work without a window, so when they have closed
// the live window there may be no MaxDaw on the screen to open it from: an icon on the desktop
// does, and that, or the window, can be pinned to the taskbar.
//
// What it starts stays where it is when MaxDaw is updated into another folder, as nobody can
// change a button that was pinned: a copy of maxdaw-open.exe in the live folder, which finds the
// MaxDaw that the human has opened last (src/launcher/Main.cpp) and runs `maxdaw-host --live`.
//
// Not in the Start menu: a program that was started by an app from the Microsoft Store has an
// AppData of its own, and agents often are. What it puts there nobody else sees.

namespace maxdaw::live {

inline constexpr const char* kOpenerFileName = "Open MaxDaw Live.exe";
inline constexpr const char* kOpenerArgument = "--live";

// What Windows takes to be one program: the icon that was pinned and the window it opened are
// one button of the taskbar. Each live folder has its own.
std::string taskbarId();

std::filesystem::path openerFile();
// Puts it there, and this MaxDaw among those that it knows. Throws E_IO, also without a
// maxdaw-open.exe next to this program.
void installOpener();

struct Shortcut {
  std::filesystem::path program;
  std::string taskbarId;
};

// "MaxDaw Live.lnk" on the desktop of this user. Empty where MAXDAW_LIVE_DIR says to use another
// live folder: the icon opens the window of the user.
std::filesystem::path shortcutFile();
// nullopt: there is none, or something else has that name.
std::optional<Shortcut> readShortcut(const std::filesystem::path& file);
// Replaces the file. Throws E_IO, and E_UNSUPPORTED where there are no such files.
void writeShortcut(const std::filesystem::path& file, const std::filesystem::path& opener);
bool removeShortcut(const std::filesystem::path& file);  // false: readShortcut() finds none. Throws E_IO

}  // namespace maxdaw::live
