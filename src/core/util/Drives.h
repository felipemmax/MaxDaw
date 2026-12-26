#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

// The disks of this computer: which one has room for audio, and which is an SSD.

namespace maxdaw {

struct DriveInfo {
  std::string root;   // "D:/", or the folder a volume is mounted at
  std::string label;  // the name Explorer shows; may be empty
  std::uint64_t freeBytes = 0;
  std::uint64_t totalBytes = 0;
  std::optional<bool> ssd;  // nullopt: the disk does not say, which is typical for USB disks
  std::string bus;          // "nvme", "sata", "usb", "sd", "network", ...; "" = unknown
  bool external = false;    // USB, a memory card, removable media
  std::optional<unsigned> disk;  // number of the physical disk: two drives of one disk share it
};

// Fixed and removable drives that are ready, by letter. Network and CD drives are left
// out without being touched: asking a disconnected one can take half a minute. On other
// platforms only the drive of the home directory.
std::vector<DriveInfo> listDrives();

// The drive `path` is on; the path itself need not exist yet. nullopt when it is not there.
std::optional<DriveInfo> driveOf(const std::filesystem::path& path);

// Whether both are the same physical disk, as far as they tell.
bool sameDisk(const DriveInfo& a, const DriveInfo& b);

// Where audio is best kept: an SSD with at least kEnoughFreeBytes on another disk than
// the project's, else the SSD with most room, else a hard disk; an external drive of
// unknown kind only when there is nothing else. nullptr without drives.
inline constexpr std::uint64_t kEnoughFreeBytes = 20ull << 30;
const DriveInfo* recommendDrive(const std::vector<DriveInfo>& drives, const std::optional<DriveInfo>& projectDrive);

// Throws CommandError E_IO, with a hint, unless `bytes` and some room to spare fit on the
// drive of `directory`, which need not exist yet. Does nothing when the drive does not tell.
void requireFreeSpace(const std::filesystem::path& directory, std::uint64_t bytes, const std::string& forWhat);

}  // namespace maxdaw
