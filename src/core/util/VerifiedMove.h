#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>

// Moving big files that exist only once (a musician's recordings) to another folder,
// usually on another drive, so that there is a complete copy at every moment.

namespace maxdaw::files {

// A symbolic link or a junction.
bool isLink(const std::filesystem::path& path);

// Calls `visit` for every regular file below `directory` (nothing when it is missing).
// Links are never followed; they, and folders that cannot be read, go to `onSkipped`.
void walkFiles(const std::filesystem::path& directory, const std::function<void(const std::filesystem::path&)>& visit,
               const std::function<void(const std::filesystem::path&, const std::string& why)>& onSkipped = {});
// What the files below `directory` add up to.
std::uint64_t folderBytes(const std::filesystem::path& directory);

// Byte for byte; false also when one of them cannot be read.
bool sameContent(const std::filesystem::path& a, const std::filesystem::path& b);
// `wanted`, or "name-2.ext", "name-3.ext"... when something has that name already.
std::filesystem::path unusedPath(const std::filesystem::path& wanted);

// Moves the files of some folders in two steps, between which the caller makes whoever
// reads them use the copies:
//
//   VerifiedMove move(folders);     // looks; changes nothing
//   move.copy(progress);            // all or nothing: throws with every original in place
//   ...                             // the program now reads the copies
//   move.removeOriginals(2s);       // only those whose copy is there
//
// copy() writes "<name>.moving.part", compares what the disk then holds with the original
// and only then gives it its name, never replacing a file. Killed at any moment, it can simply be run again: files
// that are at both places are recognised by their content.
class VerifiedMove {
 public:
  struct Folder {
    std::filesystem::path from;
    std::filesystem::path to;
    // Another file already has the name: true = take a free name, false = leave both.
    bool renameOnConflict = false;
    // What has to stay in `from` (ReasonToKeep) is copied to `to` all the same.
    bool copyKept = false;
  };
  // A file of somebody else: copied like the others, but it also stays where it is.
  struct Copy {
    std::filesystem::path from;
    std::filesystem::path to;
  };
  struct Kept {
    std::filesystem::path file;  // where it still is
    std::string reason;
    bool conflict = false;  // another file has its name at the destination
  };
  // Fraction 0..1 and what is being done; return false to stop (E_CANCELLED).
  using Progress = std::function<bool(double fraction, const std::string& message)>;

  // Says why a file must stay where it is; "" = it may go.
  using ReasonToKeep = std::function<std::string(const std::filesystem::path&)>;
  // Whether a file is known by its name: it cannot take another one, and it is copied even
  // when it must also stay.
  using IsNamed = std::function<bool(const std::filesystem::path&)>;

  // Earlier folders win when two have a file of the same name, `copies` before all of them.
  // Throws E_STATE when a destination is inside a folder to be emptied.
  explicit VerifiedMove(std::vector<Folder> folders, const ReasonToKeep& reasonToKeep = {}, const std::vector<Copy>& copies = {},
                        const IsNamed& isNamed = {});

  std::size_t files() const { return count(false); }   // to be moved
  std::size_t copies() const { return count(true); }   // to be copied only
  std::uint64_t bytes() const;                         // of both

  void copy(const Progress& progress = {});
  // Where the copy of `file` is, "" when it is none of those moved or copied.
  std::filesystem::path copyOf(const std::filesystem::path& file) const;
  // Asks once more, now that everything is copied: leaves the originals it gives a reason for.
  void keep(const ReasonToKeep& reasonToKeep);
  // Retries files that are still open until `patience` has passed; what cannot be deleted
  // then is added to kept(). Removes folders that end up empty.
  void removeOriginals(std::chrono::milliseconds patience);

  std::size_t movedFiles() const { return movedFiles_; }
  std::uint64_t movedBytes() const { return movedBytes_; }
  // Files left where they are, and why.
  const std::vector<Kept>& kept() const { return kept_; }

 private:
  struct Entry {
    std::filesystem::path from;
    std::filesystem::path to;
    std::size_t folder = 0;
    std::uint64_t size = 0;
    std::filesystem::file_time_type modified;
    bool there = false;  // `to` holds the same content
    bool copyOnly = false;  // the original stays, and `folder` means nothing
  };

  void add(Entry entry, bool renameOnConflict);
  std::size_t count(bool copyOnly) const;
  void requireSeparateFolders();
  bool isStillTheOriginal(const Entry& entry) const;

  std::vector<Folder> folders_;
  std::vector<Entry> entries_;
  std::map<std::string, std::filesystem::path> claimed_;  // destination (lower case) -> the file going there
  std::vector<Kept> kept_;
  std::size_t movedFiles_ = 0;
  std::uint64_t movedBytes_ = 0;
};

}  // namespace maxdaw::files
