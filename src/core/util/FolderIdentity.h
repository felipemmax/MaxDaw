#pragma once

#include <filesystem>
#include <string>

// Which folder this is, whatever it is called now. The number the file system gave it stays
// when the folder is renamed or moved on its drive; a copy, a clone or a folder made anew has
// another one.

namespace maxdaw::files {

// "<volume>:<number>"; "" when the folder is not there, or its file system has no such number
// (FAT, exFAT, most network drives; every one on other platforms than Windows).
std::string folderIdentity(const std::filesystem::path& folder);

// Where the folder is now. Empty when it is on no drive that is connected, or in the Recycle
// Bin, which counts as deleted. `lastSeen`, where it once was, says which drive to ask first.
std::filesystem::path findFolder(const std::string& identity, const std::filesystem::path& lastSeen = {});

}  // namespace maxdaw::files
