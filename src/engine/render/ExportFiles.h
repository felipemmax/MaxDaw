#pragma once

#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace maxdaw {

// The file name an export gets from a project's name: letters of any alphabet, spaces and
// dots stay ("Refrão v1.2"); what Windows forbids in a file name becomes '_'. Never empty.
std::string exportFileName(const std::string& projectName);

// Throws E_IO when `directory`'s drive has less than `bytes` free, and a little more: `purpose`
// ("the export") needs them. A drive that does not say how much is free passes.
void requireFreeSpace(const std::filesystem::path& directory, double bytes,
                      const std::string& purpose, const std::string& hint);

// The files one export writes (mix, stems, images). Each is written beside its target as
// "<target>.part"; commit() then puts all of them in place, or none when one of the files
// they replace cannot be moved. Until then every target is untouched, and whatever was
// not committed is removed with this object, so a cancelled or failed export leaves
// nothing behind.
class ExportFiles {
 public:
  // With `historyDirectory`, the audio files being replaced go there as
  // "<name> YYYY-MM-DD HH-MM-SS.<ext>", the time being when each was last written; with an
  // empty path they are gone.
  explicit ExportFiles(std::filesystem::path historyDirectory = {})
      : history_(std::move(historyDirectory)) {}
  ~ExportFiles();
  ExportFiles(const ExportFiles&) = delete;
  ExportFiles& operator=(const ExportFiles&) = delete;

  // Announces a file and returns where to write it. Checks, before minutes of rendering
  // go into it, that it can be written, and that a file already there can be replaced and
  // kept: every name commit() will need can be created, and the history has room. Creates
  // its directory. Throws E_IO; E_INVALID when two files of the export are the same.
  // `audio`: a replaced one is worth keeping (an image of the audio is not).
  std::filesystem::path add(const std::filesystem::path& target, bool audio = true);

  // Puts all of them in place. Throws E_IO, with every old file back where it was.
  void commit();

  // Where commit() put the file `target` replaced; empty when there was none, or it is gone.
  std::filesystem::path previousOf(const std::filesystem::path& target) const;

 private:
  struct File {
    std::filesystem::path target;
    std::filesystem::path part;
    std::filesystem::path
        aside;  // the replaced file while commit() runs, when it is not in the history
    std::filesystem::path kept;  // the replaced file, in the history
    bool audio = true;
    bool placed = false;  // `part` is now `target`
  };
  void requireKeepable(const File& file);
  void stepAside(File& file);
  void undo();

  std::filesystem::path history_;
  bool madeHistory_ = false;
  double bytesToCopy_ = 0;  // into a history on another drive
  std::vector<File> files_;
};

}  // namespace maxdaw
