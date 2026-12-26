#include "engine/render/ExportFiles.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <system_error>

#if defined(_WIN32)
#include <windows.h>
#endif

#include <juce_core/juce_core.h>

#include "core/commands/CommandError.h"
#include "core/util/Files.h"
#include "core/util/Text.h"

namespace maxdaw {

namespace {

constexpr std::size_t kMaxNameBytes = 120;
constexpr double kSpareBytes = 64.0 * 1024 * 1024;  // left free on a drive, whatever is exported
constexpr const char* kChooseAnother =
    "Pass another file. media.info shows the drives and where exports go; media.set chooses "
    "another folder for them.";

// Device names Windows does not accept as a file name, with any extension.
bool isReservedName(const std::string& name) {
  const std::string stem = text::toLower(name.substr(0, name.find('.')));
  if (stem == "con" || stem == "prn" || stem == "aux" || stem == "nul") return true;
  return stem.size() == 4 && (stem.rfind("com", 0) == 0 || stem.rfind("lpt", 0) == 0) &&
         stem[3] >= '1' && stem[3] <= '9';
}

bool isThere(const std::filesystem::path& path) {
  std::error_code ec;
  return std::filesystem::exists(path, ec);
}

// Where a replaced file waits until its replacement is in place.
std::filesystem::path asideOf(const std::filesystem::path& target) {
  std::filesystem::path aside = target;
  aside += ".old.part";
  return aside;
}

void removeQuietly(const std::filesystem::path& path) {
  std::error_code ec;
  std::filesystem::remove(path, ec);
}

// Case does not tell two files apart on Windows, in any alphabet: "Refrão É" is "refrÃo é".
bool sameFile(const std::filesystem::path& a, const std::filesystem::path& b) {
#if defined(_WIN32)
  return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
#else
  return a == b;
#endif
}

// Whether a file of this name can be made: its folder can be written, and Windows accepts
// the length of the path. One that is already there is left alone.
bool canCreate(const std::filesystem::path& path) {
  if (isThere(path)) return true;
  const bool created = std::ofstream(path, std::ios::binary).good();
  removeQuietly(path);
  return created;
}

std::string sizeText(double bytes) {
  const double megabytes = bytes / (1024.0 * 1024.0);
  return megabytes >= 1024.0 ? text::formatNumber(std::round(megabytes / 102.4) / 10.0) + " GB"
                             : text::formatNumber(std::ceil(megabytes)) + " MB";
}

// The part of an error that is the user's to solve.
std::string replaceHint(const std::error_code& ec) {
  if (ec == std::errc::no_such_file_or_directory)
    return "Check that its folder is still there and the path is not too long, or export to another file.";
  return "Close the program that has it open, or export to another file.";
}

// "Song 2026-07-24 18-05-33.wav" for a Song.wav written then.
std::filesystem::path historyFile(const std::filesystem::path& directory,
                                  const std::filesystem::path& file) {
  const juce::Time written = juce::File(juce::String::fromUTF8(files::toUtf8(file).c_str())).getLastModificationTime();
  const std::string base =
      files::toUtf8(file.stem()) + " " + written.formatted("%Y-%m-%d %H-%M-%S").toStdString();
  const std::string extension = files::toUtf8(file.extension());
  std::filesystem::path candidate = directory / files::fromUtf8(base + extension);
  for (int copy = 2; isThere(candidate); ++copy)
    candidate = directory / files::fromUtf8(base + " (" + std::to_string(copy) + ")" + extension);
  return candidate;
}

}  // namespace

std::string exportFileName(const std::string& projectName) {
  constexpr std::string_view kForbidden = "<>:\"/\\|?*";
  std::string out;
  for (const char c : projectName) {
    const auto byte = static_cast<unsigned char>(c);
    out += byte < 0x20 || byte == 0x7F || kForbidden.find(c) != std::string_view::npos ? '_' : c;
  }
  if (out.size() > kMaxNameBytes) {
    std::size_t end = kMaxNameBytes;
    while (end > 0 && (static_cast<unsigned char>(out[end]) & 0xC0) == 0x80)
      --end;  // not inside a character
    out.resize(end);
  }
  // Windows drops dots and spaces at the end of a name.
  while (!out.empty() && (out.back() == ' ' || out.back() == '.'))
    out.pop_back();
  out.erase(0, out.find_first_not_of(' '));
  if (out.empty()) return "render";
  return isReservedName(out) ? "_" + out : out;
}

void requireFreeSpace(const std::filesystem::path& directory, double bytes,
                      const std::string& purpose, const std::string& hint) {
  std::error_code ec;
  const std::filesystem::space_info space = std::filesystem::space(directory, ec);
  if (ec) return;
  const double needed = bytes + kSpareBytes;
  if (static_cast<double>(space.available) >= needed) return;
  throw CommandError(errc::io,
                     "Not enough space in " + files::toUtf8(directory) + ": " + purpose +
                         " needs about " + sizeText(needed) + " and " +
                         sizeText(static_cast<double>(space.available)) + " are free",
                     hint);
}

ExportFiles::~ExportFiles() {
  for (const auto& file : files_)
    if (!file.placed) removeQuietly(file.part);
  if (madeHistory_) removeQuietly(history_);  // only when nothing went into it
}

std::filesystem::path ExportFiles::add(const std::filesystem::path& target, bool audio) {
  File file;
  file.audio = audio;
  file.target = std::filesystem::absolute(target).lexically_normal();
  file.part = file.target;
  file.part += ".part";
  const std::string name = files::toUtf8(file.target);
  std::error_code ec;
  if (std::any_of(files_.begin(), files_.end(),
                  [&](const File& other) { return sameFile(other.target, file.target); }))
    throw CommandError(errc::invalid, "Two files of this export would be " + name,
                       "Give each its own name.");
  if (std::filesystem::is_directory(file.target, ec))
    throw CommandError(errc::io, name + " is a folder", "Pass the name of a file.");

  std::filesystem::create_directories(file.target.parent_path(), ec);
  if (!std::filesystem::is_directory(file.target.parent_path(), ec))
    throw CommandError(errc::io,
                       "The folder " + files::toUtf8(file.target.parent_path()) +
                           " is not there and cannot be created; is its drive connected?",
                       kChooseAnother);
  removeQuietly(file.part);  // left by a host that crashed
  if (!canCreate(file.part))
    throw CommandError(errc::io, "Cannot write to " + files::toUtf8(file.target.parent_path()),
                       kChooseAnother);
  if (std::filesystem::exists(file.target, ec)) {
    // Renaming a file to itself changes nothing, and fails when somebody holds it open.
    std::filesystem::rename(file.target, file.target, ec);
    if (ec)
      throw CommandError(errc::io,
                         name +
                             " cannot be replaced: another program has it open, or a clip of this "
                             "project plays it",
                         "Close it there, or export to another file.");
    if (!canCreate(asideOf(file.target)))
      throw CommandError(errc::io, "The path is too long to replace the file safely: " + name,
                         "Give the export a shorter name, or a folder nearer to the root of its "
                         "drive.");
    if (audio && !history_.empty()) requireKeepable(file);
  }
  files_.push_back(file);
  return file.part;
}

void ExportFiles::requireKeepable(const File& file) {
  if (!isThere(history_)) {
    files::createDirectories(history_);
    madeHistory_ = true;
  }
  const std::filesystem::path kept = historyFile(history_, file.target);
  if (!canCreate(kept))
    throw CommandError(errc::io, "The previous version cannot be kept as " + files::toUtf8(kept),
                       "Its folder must be writable and the path not too long: give the export a "
                       "shorter name, or leave out keepPrevious.");
  // What commit() will do with the old file: a move, or a copy when that is another drive.
  std::error_code ec;
  { const std::ofstream probe(file.part, std::ios::binary); }
  std::filesystem::rename(file.part, kept, ec);
  removeQuietly(ec ? file.part : kept);
  if (!ec) return;
  const auto size = std::filesystem::file_size(file.target, ec);
  if (!ec) bytesToCopy_ += static_cast<double>(size);
  requireFreeSpace(history_, bytesToCopy_, "keeping the previous version",
                   "Free some space there, or leave out keepPrevious.");
}

void ExportFiles::stepAside(File& file) {
  std::error_code ec;
  std::filesystem::path kept;
  if (file.audio && !history_.empty()) {
    files::createDirectories(history_);
    kept = historyFile(history_, file.target);
    std::filesystem::rename(file.target, kept, ec);
    if (!ec) {
      file.kept = kept;
      return;
    }
    // Another drive: copy it, then treat it like a file that is not kept.
    std::filesystem::copy_file(file.target, kept, ec);
    if (ec) {
      removeQuietly(kept);
      throw CommandError(errc::io,
                         "Could not keep the previous version in " + files::toUtf8(history_) + ": " +
                             ec.message(),
                         "Check the space on that drive, or export without keepPrevious.");
    }
  }
  const std::filesystem::path aside = asideOf(file.target);
  removeQuietly(aside);
  std::filesystem::rename(file.target, aside, ec);
  if (ec) {
    if (!kept.empty()) removeQuietly(kept);
    throw CommandError(errc::io,
                       "Could not replace " + files::toUtf8(file.target) + ": " + ec.message(),
                       replaceHint(ec));
  }
  file.aside = aside;
  file.kept = kept;
}

void ExportFiles::undo() {
  for (auto& file : files_) {
    std::error_code ec;
    if (file.placed) std::filesystem::rename(file.target, file.part, ec);
    file.placed = false;
    if (!file.aside.empty()) {
      std::filesystem::rename(file.aside, file.target, ec);
      if (!file.kept.empty()) removeQuietly(file.kept);  // it was only a copy
    } else if (!file.kept.empty()) {
      std::filesystem::rename(file.kept, file.target, ec);
    } else {
      continue;
    }
    file.aside.clear();
    file.kept.clear();
  }
}

void ExportFiles::commit() {
  try {
    for (auto& file : files_)
      if (isThere(file.target)) stepAside(file);
    for (auto& file : files_) {
      std::error_code ec;
      std::filesystem::rename(file.part, file.target, ec);
      if (ec)
        throw CommandError(errc::io,
                           "Could not write " + files::toUtf8(file.target) + ": " + ec.message(),
                           "Check the folder, or export to another file.");
      file.placed = true;
    }
  } catch (...) {
    undo();
    throw;
  }
  for (const auto& file : files_)
    if (!file.aside.empty()) removeQuietly(file.aside);
}

std::filesystem::path ExportFiles::previousOf(const std::filesystem::path& target) const {
  const std::filesystem::path wanted = std::filesystem::absolute(target).lexically_normal();
  const auto found = std::find_if(files_.begin(), files_.end(),
                                  [&](const File& file) { return file.target == wanted; });
  return found == files_.end() ? std::filesystem::path() : found->kept;
}

}  // namespace maxdaw
