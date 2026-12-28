#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

// Filesystem helpers. All std::string paths in MaxDaw are UTF-8; always convert
// through these functions (std::filesystem::path(std::string) would use the ANSI
// code page on Windows).

namespace maxdaw::files {

std::filesystem::path fromUtf8(std::string_view utf8Path);
// UTF-8 with forward slashes, so paths look the same in JSON on every platform.
std::string toUtf8(const std::filesystem::path& path);

// All of these throw CommandError E_IO (E_NOT_FOUND for a missing file on read).
std::string readText(const std::filesystem::path& path);
std::vector<std::uint8_t> readBytes(const std::filesystem::path& path);
// Write to "<path>.tmp" then rename over the target, so readers never see half a file.
// Flush::ToDisk waits until the drive has the content before it replaces the old file: for
// what must survive a power cut (a project, settings). It costs time on a hard disk.
enum class Flush { No, ToDisk };
void writeTextAtomic(const std::filesystem::path& path, std::string_view text, Flush flush = Flush::No);
void writeBytesAtomic(const std::filesystem::path& path, const std::vector<std::uint8_t>& bytes, Flush flush = Flush::No);
void createDirectories(const std::filesystem::path& path);
// Copies a big file; it is whole and on the disk before it gets its name. Throws E_IO when
// something has that name already.
void copyFile(const std::filesystem::path& from, const std::filesystem::path& to);
// Six hex digits of what is in the file: the same on every computer. Throws E_IO.
std::string contentHash(const std::filesystem::path& file);
// False when `to` exists, which std::filesystem::rename would replace.
bool renameNoReplace(const std::filesystem::path& from, const std::filesystem::path& to);
// Returns when the drive has what was written to `file`, not only the system's cache.
void flushToDisk(const std::filesystem::path& file);

// Two names of one file on Windows, which does not tell "REFRÃO.wav" from "refrão.wav", have
// the same key. The file system has the last word.
std::string nameKey(const std::filesystem::path& path);
// All letters small, accented ones too: "CANÇÃO" -> "canção".
std::string lowerCase(std::string_view utf8);
std::string upperCase(std::string_view utf8);

// True when `relative`, a path read from a project, leads to something below the folder it
// is relative to: not empty, not absolute, no drive, no "..". Asked when a project is read
// and again before anything is written there: a project.json can come from anybody.
bool staysInside(std::string_view relative);

}  // namespace maxdaw::files
