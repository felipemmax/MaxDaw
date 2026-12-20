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
void writeTextAtomic(const std::filesystem::path& path, std::string_view text);
void writeBytesAtomic(const std::filesystem::path& path, const std::vector<std::uint8_t>& bytes);
void createDirectories(const std::filesystem::path& path);

}  // namespace maxdaw::files
