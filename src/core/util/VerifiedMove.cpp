#include "core/util/VerifiedMove.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <new>
#include <optional>
#include <set>
#include <system_error>
#include <thread>

#include <juce_core/juce_core.h>

#if defined(_WIN32)
#include <windows.h>
#endif

#include "core/commands/CommandError.h"
#include "core/util/Drives.h"
#include "core/util/Files.h"

namespace maxdaw::files {

namespace {

namespace fs = std::filesystem;

constexpr std::size_t kBlock = 1 << 20;
constexpr const char* kPartExtension = ".part";
// Not just ".part": an export may be writing that one for a file of the same name.
constexpr const char* kPartSuffix = ".moving.part";
constexpr const char* kNothingDeleted = "Every original is still in its place. ";

enum class ReadFrom {
  Anywhere,
  Disk,  // past the cache of the system: what the drive really holds
};

// Reads a file in blocks of kBlock bytes; only the last one is shorter.
class BlockReader {
 public:
  explicit BlockReader(const fs::path& file, ReadFrom from = ReadFrom::Anywhere) {
#if defined(_WIN32)
    const auto open = [&](DWORD flags) {
      return CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                         OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN | flags, nullptr);
    };
    if (from == ReadFrom::Disk) handle_ = open(FILE_FLAG_NO_BUFFERING);
    if (handle_ == INVALID_HANDLE_VALUE) handle_ = open(0);
    // Reading past the cache needs a buffer aligned to a disk sector: pages are.
    block_ = static_cast<char*>(VirtualAlloc(nullptr, kBlock, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (block_ == nullptr) throw std::bad_alloc();
#else
    (void)from;
    in_.open(file, std::ios::binary);
    buffer_.resize(kBlock);
    block_ = buffer_.data();
#endif
  }
  ~BlockReader() {
#if defined(_WIN32)
    if (handle_ != INVALID_HANDLE_VALUE) CloseHandle(handle_);
    if (block_ != nullptr) VirtualFree(block_, 0, MEM_RELEASE);
#endif
  }
  BlockReader(const BlockReader&) = delete;
  BlockReader& operator=(const BlockReader&) = delete;

  // Bytes now in data(); 0 at the end, nullopt when the file cannot be read (further).
  std::optional<std::size_t> next() {
#if defined(_WIN32)
    DWORD count = 0;
    if (handle_ == INVALID_HANDLE_VALUE || !ReadFile(handle_, block_, static_cast<DWORD>(kBlock), &count, nullptr))
      return std::nullopt;
    return count;
#else
    if (!in_.is_open() || in_.bad()) return std::nullopt;
    in_.read(block_, static_cast<std::streamsize>(kBlock));
    if (in_.bad()) return std::nullopt;
    return static_cast<std::size_t>(in_.gcount());
#endif
  }
  const char* data() const { return block_; }

 private:
#if defined(_WIN32)
  HANDLE handle_ = INVALID_HANDLE_VALUE;
#else
  std::ifstream in_;
  std::vector<char> buffer_;
#endif
  char* block_ = nullptr;
};

using OnBytes = std::function<void(std::uint64_t)>;  // may throw to stop

void copyBytes(const fs::path& from, const fs::path& to, const OnBytes& onBytes) {
  BlockReader in(from);
  auto count = in.next();
  if (!count) throw CommandError(errc::io, "Cannot read " + toUtf8(from) + "; is another program using it?");
  std::ofstream out(to, std::ios::binary | std::ios::trunc);
  if (!out) throw CommandError(errc::io, "Cannot write to " + toUtf8(to.parent_path()));
  for (; count && *count > 0; count = in.next()) {
    out.write(in.data(), static_cast<std::streamsize>(*count));
    if (!out) break;
    onBytes(*count);
  }
  if (!count) throw CommandError(errc::io, "Cannot read all of " + toUtf8(from));
  out.close();
  if (!out) throw CommandError(errc::io, "Cannot write all of " + toUtf8(to) + "; is the drive full?");
}

bool equalBytes(const fs::path& a, const fs::path& b, ReadFrom fromB, const OnBytes& onBytes) {
  std::error_code ecA, ecB;
  const auto sizeA = fs::file_size(a, ecA);
  const auto sizeB = fs::file_size(b, ecB);
  if (ecA || ecB || sizeA != sizeB) return false;
  BlockReader inA(a), inB(b, fromB);
  std::uint64_t compared = 0;
  for (;;) {
    const auto countA = inA.next();
    const auto countB = inB.next();
    if (!countA || !countB || *countA != *countB || std::memcmp(inA.data(), inB.data(), *countA) != 0) return false;
    if (*countA == 0) return compared == sizeA;
    compared += *countA;
    onBytes(*countA);
  }
}

// `path` is `directory` or below it, however either is written.
bool isInside(const fs::path& path, const fs::path& directory) {
  std::error_code ec;
  for (fs::path current = path; !current.empty(); current = current.parent_path()) {
    if (fs::equivalent(current, directory, ec)) return true;
    if (current == current.parent_path()) break;
  }
  return false;
}

}  // namespace

bool isLink(const fs::path& path) {
  std::error_code ec;
  const fs::file_type type = fs::symlink_status(path, ec).type();
#if defined(_WIN32)
  if (type == fs::file_type::junction) return true;
#endif
  return type == fs::file_type::symlink;
}

void walkFiles(const fs::path& directory, const std::function<void(const fs::path&)>& visit,
               const std::function<void(const fs::path&, const std::string&)>& onSkipped) {
  const auto skipped = [&](const fs::path& path, const std::string& why) {
    if (onSkipped) onSkipped(path, why);
  };
  std::error_code ec;
  if (!fs::exists(fs::symlink_status(directory, ec))) return;
  if (isLink(directory)) {
    skipped(directory, "it is a link; what it points to is left alone");
    return;
  }
  // Names first: `visit` may change the folder.
  std::vector<fs::path> found;
  fs::directory_iterator it(directory, ec);
  for (const fs::directory_iterator end; !ec && it != end; it.increment(ec)) found.push_back(it->path());
  if (ec) skipped(directory, "it cannot be read: " + ec.message());
  std::sort(found.begin(), found.end());
  for (const auto& path : found) {
    const fs::file_status status = fs::symlink_status(path, ec);
    if (isLink(path))
      skipped(path, "it is a link; what it points to is left alone");
    else if (fs::is_directory(status))
      walkFiles(path, visit, onSkipped);
    else if (fs::is_regular_file(status))
      visit(path);
    else
      skipped(path, "it is not a regular file");
  }
}

std::uint64_t folderBytes(const fs::path& directory) {
  std::uint64_t total = 0;
  walkFiles(directory, [&](const fs::path& file) {
    std::error_code ec;
    const auto size = fs::file_size(file, ec);
    if (!ec) total += size;
  });
  return total;
}

bool sameContent(const fs::path& a, const fs::path& b) {
  return equalBytes(a, b, ReadFrom::Anywhere, [](std::uint64_t) {});
}

fs::path unusedPath(const fs::path& wanted) {
  std::error_code ec;
  fs::path candidate = wanted;
  for (int n = 2; fs::exists(fs::symlink_status(candidate, ec)); ++n) {
    candidate = wanted.parent_path() / wanted.stem();
    candidate += fromUtf8("-" + std::to_string(n));
    candidate += wanted.extension();
  }
  return candidate;
}

VerifiedMove::VerifiedMove(std::vector<Folder> folders, const ReasonToKeep& reasonToKeep, const std::vector<Copy>& copies,
                           const IsNamed& isNamed)
    : folders_(std::move(folders)) {
  for (const auto& each : copies) {
    Entry entry;
    entry.from = each.from;
    entry.to = each.to;
    entry.copyOnly = true;
    add(std::move(entry), false);
  }
  for (std::size_t i = 0; i < folders_.size(); ++i) {
    const Folder& folder = folders_[i];
    std::error_code ec;
    if (fs::equivalent(folder.from, folder.to, ec)) continue;  // it is there already
    // Files would be moved into the folder that is being emptied, again and again.
    if (isInside(folder.to, folder.from))
      throw CommandError(errc::state, toUtf8(folder.to) + " is inside " + toUtf8(folder.from) + ", which would be moved into it",
                         "Choose a media folder outside the project: media.set --root <folder>.");
    walkFiles(
        folder.from,
        [&](const fs::path& file) {
          const bool named = isNamed && isNamed(file);
          Entry entry;
          entry.from = file;
          entry.to = folder.to / file.lexically_relative(folder.from);
          entry.folder = i;
          if (std::string reason = reasonToKeep ? reasonToKeep(file) : std::string(); !reason.empty()) {
            kept_.push_back({file, std::move(reason)});
            if (!named && !folder.copyKept) return;
            entry.copyOnly = true;  // it is needed at both places
          }
          add(std::move(entry), folder.renameOnConflict && !named);
        },
        [&](const fs::path& path, const std::string& why) { kept_.push_back({path, why}); });
  }
}

void VerifiedMove::add(Entry entry, bool renameOnConflict) {
  const fs::path file = entry.from;
  const fs::path wanted = entry.to;
  if (file.extension() == kPartExtension) {
    kept_.push_back({file, "it is an unfinished copy or export; delete it if none is running"});
    return;
  }

  std::error_code ec;
  entry.size = fs::file_size(file, ec);
  if (!ec) entry.modified = fs::last_write_time(file, ec);
  if (ec) {
    kept_.push_back({file, "it cannot be read: " + ec.message()});
    return;
  }

  for (int n = 2;; ++n) {
    // The name is free, or taken by a file on disk or by one that is about to go there.
    const auto claim = claimed_.find(nameKey(entry.to));
    const bool onDisk = fs::exists(fs::symlink_status(entry.to, ec));
    if (!onDisk && claim == claimed_.end()) break;
    const fs::path& holder = onDisk ? entry.to : claim->second;
    if (onDisk && fs::equivalent(file, entry.to, ec)) return;  // one file seen twice: nothing to move, nothing to delete
    if (sameContent(file, holder)) {
      entry.there = onDisk;
      break;
    }
    if (!renameOnConflict) {
      kept_.push_back({file, "another file of that name is already in " + toUtf8(entry.to.parent_path()), true});
      return;
    }
    entry.to = wanted.parent_path() / wanted.stem();
    entry.to += fromUtf8("-" + std::to_string(n));
    entry.to += wanted.extension();
  }
  claimed_.emplace(nameKey(entry.to), file);
  entries_.push_back(std::move(entry));
}

std::size_t VerifiedMove::count(bool copyOnly) const {
  return static_cast<std::size_t>(
      std::count_if(entries_.begin(), entries_.end(), [&](const Entry& entry) { return entry.copyOnly == copyOnly; }));
}

fs::path VerifiedMove::copyOf(const fs::path& file) const {
  std::error_code ec;
  const std::string key = nameKey(file);
  for (const auto& entry : entries_)
    if (entry.there && (nameKey(entry.from) == key || fs::equivalent(entry.from, file, ec))) return entry.to;
  return {};
}

void VerifiedMove::keep(const ReasonToKeep& reasonToKeep) {
  entries_.erase(std::remove_if(entries_.begin(), entries_.end(),
                                [&](const Entry& entry) {
                                  if (entry.copyOnly) return false;
                                  std::string reason = reasonToKeep(entry.from);
                                  if (reason.empty()) return false;
                                  kept_.push_back({entry.from, std::move(reason)});
                                  return true;
                                }),
                 entries_.end());
}

std::uint64_t VerifiedMove::bytes() const {
  std::uint64_t total = 0;
  for (const auto& entry : entries_) total += entry.size;
  return total;
}

// Two paths can lead to one folder in ways equivalent() does not see (a network share of
// this computer): then every file would look safely copied, and deleting the "original"
// would delete the only one. A file created in one folder must not appear in the other.
// This also finds out, before anything is copied, whether the destination can be written.
void VerifiedMove::requireSeparateFolders() {
  std::set<std::size_t> used;
  for (const auto& entry : entries_)
    if (!entry.copyOnly) used.insert(entry.folder);
  for (const std::size_t index : used) {
    const Folder& folder = folders_[index];
    createDirectories(folder.to);
    const fs::path name = fromUtf8("maxdaw-" + juce::Uuid().toString().toStdString() + kPartExtension);
    std::error_code ec;
    bool written = false;
    {
      std::ofstream probe(folder.to / name, std::ios::binary);
      written = static_cast<bool>(probe);
    }
    const bool same = fs::exists(folder.from / name, ec);
    fs::remove(folder.to / name, ec);
    if (!written)
      throw CommandError(errc::io, "Cannot write to " + toUtf8(folder.to),
                         "Check that the drive is not write-protected, or choose another folder: media.set --root <folder>.");
    if (same)
      throw CommandError(errc::state, toUtf8(folder.from) + " and " + toUtf8(folder.to) + " are the same folder",
                         "Nothing was moved: the files are where they should be.");
  }
}

void VerifiedMove::copy(const Progress& progress) {
  if (entries_.empty()) return;
  requireSeparateFolders();

  std::uint64_t total = 0;
  for (const auto& entry : entries_)
    if (!entry.there) total += entry.size;
  requireFreeSpace(entries_.front().to.parent_path(), total, "the audio being moved");

  // Every byte is written once and compared once.
  std::uint64_t done = 0;
  std::string message;
  auto lastReport = std::chrono::steady_clock::now() - std::chrono::hours(1);
  const auto report = [&](std::uint64_t count) {
    done += count;
    const auto now = std::chrono::steady_clock::now();
    if (!progress || now - lastReport < std::chrono::milliseconds(100)) return;
    lastReport = now;
    const double fraction = total == 0 ? 1.0 : static_cast<double>(done) / (2.0 * static_cast<double>(total));
    if (!progress(fraction, message))
      throw CommandError(errc::cancelled, "Moving the audio was stopped", std::string(kNothingDeleted) + "Run media.move again to go on.");
  };

  std::size_t index = 0;
  for (auto& entry : entries_) {
    ++index;
    if (entry.there) continue;
    if (sameContent(entry.from, entry.to)) {  // the same file came from another folder
      entry.there = true;
      report(2 * entry.size);
      continue;
    }
    message = "copying " + toUtf8(entry.from.filename()) + " (" + std::to_string(index) + " of " + std::to_string(entries_.size()) + ")";
    fs::path part = entry.to;
    part += kPartSuffix;
    std::error_code ec;
    try {
      report(0);
      createDirectories(entry.to.parent_path());
      copyBytes(entry.from, part, report);
      flushToDisk(part);
      if (!equalBytes(entry.from, part, ReadFrom::Disk, report))
        throw CommandError(errc::io, "The copy of " + toUtf8(entry.from) +
                                         " is not the same as the file: it changed meanwhile, or the drive has errors");
      fs::last_write_time(part, entry.modified, ec);
      if (!renameNoReplace(part, entry.to)) throw CommandError(errc::io, "Cannot create " + toUtf8(entry.to));
    } catch (const CommandError& e) {
      fs::remove(part, ec);
      throw CommandError(e.code, e.what(), e.hint.empty() ? std::string(kNothingDeleted) + "Run media.move again when it is solved." : e.hint);
    }
    entry.there = true;
  }
  if (progress) progress(1.0, "copied");
}

// Its copy is in place, and it is what was copied.
bool VerifiedMove::isStillTheOriginal(const Entry& entry) const {
  std::error_code ec;
  if (!entry.there || fs::file_size(entry.to, ec) != entry.size || ec) return false;
  if (fs::equivalent(entry.from, entry.to, ec) || ec) return false;
  if (fs::file_size(entry.from, ec) != entry.size || ec) return false;
  return fs::last_write_time(entry.from, ec) == entry.modified && !ec;
}

void VerifiedMove::removeOriginals(std::chrono::milliseconds patience) {
  const auto deadline = std::chrono::steady_clock::now() + patience;
  std::vector<const Entry*> waiting;
  for (const auto& entry : entries_) {
    if (entry.copyOnly) continue;
    if (isStillTheOriginal(entry))
      waiting.push_back(&entry);
    else
      kept_.push_back({entry.from, "it, or its copy, changed while it was being moved"});
  }
  std::set<fs::path> emptied;
  for (;;) {
    std::vector<const Entry*> left;
    for (const Entry* entry : waiting) {
      std::error_code ec;
      fs::remove(entry->from, ec);
      if (ec) {
        left.push_back(entry);
        continue;
      }
      ++movedFiles_;
      movedBytes_ += entry->size;
      emptied.insert(entry->from.parent_path());
    }
    waiting = std::move(left);
    if (waiting.empty() || std::chrono::steady_clock::now() >= deadline) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  for (const Entry* entry : waiting)
    kept_.push_back({entry->from, "it is still in use; its copy is in place, run media.move again to remove it"});

  // remove() only takes a folder that is empty.
  for (const auto& folder : folders_) emptied.insert(folder.from);
  for (auto it = emptied.rbegin(); it != emptied.rend(); ++it) {
    std::error_code ec;
    fs::path directory = *it;
    const auto inside = [&] {
      return std::any_of(folders_.begin(), folders_.end(), [&](const Folder& folder) {
        const fs::path relative = directory.lexically_relative(folder.from);
        return !relative.empty() && *relative.begin() != "..";
      });
    };
    while (inside() && fs::is_directory(fs::symlink_status(directory, ec)) && fs::remove(directory, ec))
      directory = directory.parent_path();
  }
}

}  // namespace maxdaw::files
