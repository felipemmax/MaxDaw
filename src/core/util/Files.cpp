#include "core/util/Files.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <system_error>

#if defined(_WIN32)
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

#include "core/commands/CommandError.h"

namespace maxdaw::files {

namespace {

template <typename Container>
Container readAll(const std::filesystem::path& path) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec))
    throw CommandError(errc::notFound, "File not found: " + toUtf8(path));
  std::ifstream in(path, std::ios::binary);
  if (!in) throw CommandError(errc::io, "Cannot open file for reading: " + toUtf8(path));
  in.seekg(0, std::ios::end);
  const auto size = static_cast<std::size_t>(in.tellg());
  in.seekg(0, std::ios::beg);
  Container data(size, {});
  if (size > 0) in.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(size));
  if (!in) throw CommandError(errc::io, "Failed reading file: " + toUtf8(path));
  return data;
}

void writeAtomic(const std::filesystem::path& path, const char* data, std::size_t size, Flush flush) {
  std::filesystem::path temp = path;
  temp += ".tmp";
  {
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    if (!out) throw CommandError(errc::io, "Cannot open file for writing: " + toUtf8(path));
    out.write(data, static_cast<std::streamsize>(size));
    out.flush();
    if (!out) throw CommandError(errc::io, "Failed writing file: " + toUtf8(path));
  }
  try {
    if (flush == Flush::ToDisk) flushToDisk(temp);
    std::error_code ec;
    std::filesystem::rename(temp, path, ec);
    if (ec) throw CommandError(errc::io, "Cannot replace file " + toUtf8(path) + ": " + ec.message());
  } catch (const CommandError&) {
    std::error_code ignored;
    std::filesystem::remove(temp, ignored);
    throw;
  }
}

}  // namespace

std::filesystem::path fromUtf8(std::string_view utf8Path) {
  return std::filesystem::path(std::u8string(utf8Path.begin(), utf8Path.end()));
}

std::string toUtf8(const std::filesystem::path& path) {
  const std::u8string u8 = path.generic_u8string();
  return std::string(u8.begin(), u8.end());
}

std::string readText(const std::filesystem::path& path) { return readAll<std::string>(path); }

std::vector<std::uint8_t> readBytes(const std::filesystem::path& path) {
  return readAll<std::vector<std::uint8_t>>(path);
}

void writeTextAtomic(const std::filesystem::path& path, std::string_view text, Flush flush) {
  writeAtomic(path, text.data(), text.size(), flush);
}

void writeBytesAtomic(const std::filesystem::path& path, const std::vector<std::uint8_t>& bytes, Flush flush) {
  writeAtomic(path, reinterpret_cast<const char*>(bytes.data()), bytes.size(), flush);
}

void copyFile(const std::filesystem::path& from, const std::filesystem::path& to) {
  // Not just ".part": an export may be writing that one for a file of the same name.
  std::filesystem::path temp = to;
  temp += ".copy.part";
  std::error_code ec;
  createDirectories(to.parent_path());
  std::filesystem::copy_file(from, temp, std::filesystem::copy_options::overwrite_existing, ec);
  try {
    if (ec) throw CommandError(errc::io, "Cannot copy " + toUtf8(from) + " to " + toUtf8(to) + ": " + ec.message());
    // The copy of a write-protected file is one too, and could not be flushed or replaced.
    std::filesystem::permissions(temp, std::filesystem::perms::owner_write, std::filesystem::perm_options::add, ec);
    flushToDisk(temp);
    if (!renameNoReplace(temp, to)) throw CommandError(errc::io, "Cannot create " + toUtf8(to) + "; does it exist already?");
  } catch (const CommandError&) {
    std::filesystem::remove(temp, ec);
    throw;
  }
}

std::string contentHash(const std::filesystem::path& file) {
  std::ifstream in(file, std::ios::binary);
  if (!in) throw CommandError(errc::io, "Cannot open file for reading: " + toUtf8(file));
  std::uint64_t hash = 14695981039346656037ull;  // FNV-1a
  std::vector<char> block(std::size_t{1} << 20);
  while (in) {
    in.read(block.data(), static_cast<std::streamsize>(block.size()));
    for (std::streamsize i = 0; i < in.gcount(); ++i) hash = (hash ^ static_cast<unsigned char>(block[static_cast<std::size_t>(i)])) * 1099511628211ull;
  }
  if (in.bad()) throw CommandError(errc::io, "Failed reading file: " + toUtf8(file));
  char digits[8];
  std::snprintf(digits, sizeof digits, "%06x", static_cast<unsigned>((hash ^ (hash >> 24) ^ (hash >> 48)) & 0xffffffu));
  return digits;
}

bool renameNoReplace(const std::filesystem::path& from, const std::filesystem::path& to) {
#if defined(_WIN32)
  return MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_WRITE_THROUGH) != 0;
#else
  if (::link(from.c_str(), to.c_str()) != 0) return false;
  ::unlink(from.c_str());
  return true;
#endif
}

void flushToDisk(const std::filesystem::path& file) {
#if defined(_WIN32)
  const HANDLE handle = CreateFileW(file.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
  const bool flushed = handle != INVALID_HANDLE_VALUE && FlushFileBuffers(handle) != 0;
  if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
#else
  const int handle = ::open(file.c_str(), O_RDWR);
  const bool flushed = handle >= 0 && ::fsync(handle) == 0;
  if (handle >= 0) ::close(handle);
#endif
  if (!flushed) throw CommandError(errc::io, "Cannot finish writing " + toUtf8(file));
}

#if defined(_WIN32)
namespace {
std::wstring mapCase(const std::wstring& name, DWORD to) {
  if (name.empty()) return name;
  const int size = static_cast<int>(name.size());
  std::wstring mapped(name.size(), L'\0');
  return LCMapStringEx(LOCALE_NAME_INVARIANT, to, name.data(), size, mapped.data(), size, nullptr, nullptr, 0) == size ? mapped : name;
}
std::wstring lowerCase(const std::wstring& name) { return mapCase(name, LCMAP_LOWERCASE); }
}  // namespace
#endif

std::string lowerCase(std::string_view utf8) {
#if defined(_WIN32)
  return toUtf8(std::filesystem::path(lowerCase(fromUtf8(utf8).wstring())));
#else
  std::string lower(utf8);  // only ASCII here
  for (char& c : lower)
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  return lower;
#endif
}

std::string upperCase(std::string_view utf8) {
#if defined(_WIN32)
  return toUtf8(std::filesystem::path(mapCase(fromUtf8(utf8).wstring(), LCMAP_UPPERCASE)));
#else
  std::string upper(utf8);  // only ASCII here
  for (char& c : upper)
    if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
  return upper;
#endif
}

std::string nameKey(const std::filesystem::path& path) {
  std::filesystem::path normal = path.lexically_normal();
#if defined(_WIN32)
  return toUtf8(std::filesystem::path(lowerCase(normal.generic_wstring())));
#else
  return toUtf8(normal);
#endif
}

bool staysInside(std::string_view relative) {
  const std::filesystem::path path = fromUtf8(relative);
  if (path.empty() || path.has_root_name() || path.has_root_directory()) return false;
  return std::none_of(path.begin(), path.end(), [](const std::filesystem::path& part) {
    // Windows ignores spaces and dots at the end of a name: ".. " may be "..".
    const std::string name = toUtf8(part);
    return name != "." && !name.empty() && name.find_last_not_of(" .") == std::string::npos;
  });
}

void createDirectories(const std::filesystem::path& path) {
  std::error_code ec;
  std::filesystem::create_directories(path, ec);
  if (ec) throw CommandError(errc::io, "Cannot create directory " + toUtf8(path) + ": " + ec.message());
}

}  // namespace maxdaw::files
