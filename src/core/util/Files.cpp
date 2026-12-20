#include "core/util/Files.h"

#include <fstream>
#include <system_error>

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

void writeAtomic(const std::filesystem::path& path, const char* data, std::size_t size) {
  std::filesystem::path temp = path;
  temp += ".tmp";
  {
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    if (!out) throw CommandError(errc::io, "Cannot open file for writing: " + toUtf8(path));
    out.write(data, static_cast<std::streamsize>(size));
    out.flush();
    if (!out) throw CommandError(errc::io, "Failed writing file: " + toUtf8(path));
  }
  std::error_code ec;
  std::filesystem::rename(temp, path, ec);
  if (ec) {
    std::error_code ignored;
    std::filesystem::remove(temp, ignored);
    throw CommandError(errc::io, "Cannot replace file " + toUtf8(path) + ": " + ec.message());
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

void writeTextAtomic(const std::filesystem::path& path, std::string_view text) {
  writeAtomic(path, text.data(), text.size());
}

void writeBytesAtomic(const std::filesystem::path& path, const std::vector<std::uint8_t>& bytes) {
  writeAtomic(path, reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

void createDirectories(const std::filesystem::path& path) {
  std::error_code ec;
  std::filesystem::create_directories(path, ec);
  if (ec) throw CommandError(errc::io, "Cannot create directory " + toUtf8(path) + ": " + ec.message());
}

}  // namespace maxdaw::files
