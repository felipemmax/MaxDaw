#include "core/util/Drives.h"

#include <algorithm>
#include <cstdlib>
#include <system_error>

#if defined(_WIN32)
#include <windows.h>
#include <winioctl.h>
#endif

#include "core/commands/CommandError.h"
#include "core/util/AppPaths.h"
#include "core/util/Files.h"
#include "core/util/Text.h"

namespace maxdaw {

namespace {

// What stays free on a drive a big file is written to: Windows and other programs need some.
constexpr std::uint64_t kSpareBytes = 200ull << 20;

// The nearest folder of `path` that exists; empty when not even its drive does.
std::filesystem::path existingAncestor(const std::filesystem::path& path) {
  std::error_code ec;
  std::filesystem::path current = std::filesystem::absolute(path, ec).lexically_normal();
  while (!current.empty() && !std::filesystem::exists(current, ec)) {
    const std::filesystem::path parent = current.parent_path();
    if (parent == current) return {};
    current = parent;
  }
  return current;
}

#if defined(_WIN32)

// An empty card reader answers with an error instead of a "please insert a disk" dialog.
class QuietErrors {
 public:
  QuietErrors() { SetThreadErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX, &previous_); }
  ~QuietErrors() { SetThreadErrorMode(previous_, nullptr); }
  QuietErrors(const QuietErrors&) = delete;
  QuietErrors& operator=(const QuietErrors&) = delete;

 private:
  DWORD previous_ = 0;
};

const char* busName(STORAGE_BUS_TYPE bus) {
  switch (bus) {
    case BusTypeNvme: return "nvme";
    case BusTypeSata: return "sata";
    case BusTypeAta: return "ata";
    case BusTypeAtapi: return "atapi";
    case BusTypeUsb: return "usb";
    case BusType1394: return "firewire";
    case BusTypeSd: return "sd";
    case BusTypeMmc: return "mmc";
    case BusTypeScsi: return "scsi";
    case BusTypeSas: return "sas";
    case BusTypeRAID: return "raid";
    case BusTypeSpaces: return "spaces";
    case BusTypeVirtual:
    case BusTypeFileBackedVirtual: return "virtual";
    case BusTypeiScsi: return "iscsi";
    case BusTypeFibre: return "fibre";
    default: return "";
  }
}

// What the disk behind the volume `root` ("D:\") says about itself. Opening the volume
// with no access rights needs no administrator and does not wake a sleeping disk.
void askDisk(const std::wstring& root, DriveInfo& drive) {
  wchar_t volume[MAX_PATH] = {};
  if (!GetVolumeNameForVolumeMountPointW(root.c_str(), volume, MAX_PATH)) return;  // subst, network
  std::wstring device = volume;
  while (!device.empty() && device.back() == L'\\') device.pop_back();
  const HANDLE handle =
      CreateFileW(device.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
  if (handle == INVALID_HANDLE_VALUE) return;

  DWORD returned = 0;
  STORAGE_PROPERTY_QUERY query{};
  query.QueryType = PropertyStandardQuery;
  query.PropertyId = StorageDeviceProperty;
  STORAGE_DEVICE_DESCRIPTOR descriptor{};
  descriptor.Size = sizeof descriptor;
  if (DeviceIoControl(handle, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof query, &descriptor, sizeof descriptor, &returned,
                      nullptr)) {
    drive.bus = busName(descriptor.BusType);
    if (descriptor.RemovableMedia || drive.bus == "usb" || drive.bus == "firewire" || drive.bus == "sd" || drive.bus == "mmc")
      drive.external = true;
  }

  query.PropertyId = StorageDeviceSeekPenaltyProperty;
  DEVICE_SEEK_PENALTY_DESCRIPTOR penalty{};
  if (DeviceIoControl(handle, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof query, &penalty, sizeof penalty, &returned, nullptr) &&
      returned >= sizeof penalty)
    drive.ssd = penalty.IncursSeekPenalty == FALSE;
  else if (drive.bus == "nvme")
    drive.ssd = true;  // there are no NVMe hard disks

  STORAGE_DEVICE_NUMBER number{};
  if (DeviceIoControl(handle, IOCTL_STORAGE_GET_DEVICE_NUMBER, nullptr, 0, &number, sizeof number, &returned, nullptr))
    drive.disk = number.DeviceNumber;
  CloseHandle(handle);
}

// `root` ends with a backslash. nullopt when there is no medium in the drive.
std::optional<DriveInfo> describe(const std::wstring& root) {
  const QuietErrors quiet;
  ULARGE_INTEGER available{}, total{};
  if (!GetDiskFreeSpaceExW(root.c_str(), &available, &total, nullptr)) return std::nullopt;
  DriveInfo drive;
  drive.root = files::toUtf8(std::filesystem::path(root));
  drive.freeBytes = available.QuadPart;
  drive.totalBytes = total.QuadPart;
  wchar_t label[MAX_PATH + 1] = {};
  if (GetVolumeInformationW(root.c_str(), label, MAX_PATH + 1, nullptr, nullptr, nullptr, nullptr, 0))
    drive.label = files::toUtf8(std::filesystem::path(label));
  const UINT type = GetDriveTypeW(root.c_str());
  if (type == DRIVE_REMOTE) {
    drive.bus = "network";
    return drive;
  }
  drive.external = type == DRIVE_REMOVABLE;
  askDisk(root, drive);
  return drive;
}

// "subst T: D:\folder" makes a letter that is only another name for a folder.
bool isAlias(const wchar_t* letter) {
  wchar_t target[MAX_PATH] = {};
  return QueryDosDeviceW(letter, target, MAX_PATH) != 0 && std::wstring(target).rfind(L"\\??\\", 0) == 0;
}

#endif

}  // namespace

std::vector<DriveInfo> listDrives() {
  std::vector<DriveInfo> drives;
#if defined(_WIN32)
  const DWORD present = GetLogicalDrives();
  for (int i = 0; i < 26; ++i) {
    if ((present & (1u << i)) == 0) continue;
    const std::wstring letter = {static_cast<wchar_t>(L'A' + i), L':'};
    const std::wstring root = letter + L'\\';
    const UINT type = GetDriveTypeW(root.c_str());
    if ((type != DRIVE_FIXED && type != DRIVE_REMOVABLE) || isAlias(letter.c_str())) continue;
    if (auto drive = describe(root)) drives.push_back(std::move(*drive));
  }
#else
  if (auto drive = driveOf(files::fromUtf8(environmentVariable("HOME", "/")))) drives.push_back(std::move(*drive));
#endif
  return drives;
}

std::optional<DriveInfo> driveOf(const std::filesystem::path& path) {
  const std::filesystem::path existing = existingAncestor(path);
  if (existing.empty()) return std::nullopt;
#if defined(_WIN32)
  std::wstring root(existing.native().size() + MAX_PATH, L'\0');
  if (!GetVolumePathNameW(existing.c_str(), root.data(), static_cast<DWORD>(root.size()))) return std::nullopt;
  root.resize(wcslen(root.c_str()));
  if (root.empty()) return std::nullopt;
  if (root.back() != L'\\') root += L'\\';
  return describe(root);
#else
  std::error_code ec;
  const auto space = std::filesystem::space(existing, ec);
  if (ec) return std::nullopt;
  DriveInfo drive;
  drive.root = files::toUtf8(existing.root_path());
  drive.freeBytes = space.available;
  drive.totalBytes = space.capacity;
  return drive;
#endif
}

bool sameDisk(const DriveInfo& a, const DriveInfo& b) {
  return a.root == b.root || (a.disk && b.disk && *a.disk == *b.disk);
}

const DriveInfo* recommendDrive(const std::vector<DriveInfo>& drives, const std::optional<DriveInfo>& projectDrive) {
  const auto rank = [&](const DriveInfo& drive) {
    if (drive.ssd == true) {
      const bool separate = !projectDrive || !sameDisk(drive, *projectDrive);
      return separate && drive.freeBytes >= kEnoughFreeBytes ? 3 : 2;
    }
    return !drive.ssd && drive.external ? 0 : 1;
  };
  const DriveInfo* best = nullptr;
  for (const auto& drive : drives)
    if (best == nullptr || rank(drive) > rank(*best) || (rank(drive) == rank(*best) && drive.freeBytes > best->freeBytes))
      best = &drive;
  return best;
}

void requireFreeSpace(const std::filesystem::path& directory, std::uint64_t bytes, const std::string& forWhat) {
  const std::filesystem::path existing = existingAncestor(directory);
  if (existing.empty()) return;  // whoever writes there reports the missing drive
  std::error_code ec;
  const auto space = std::filesystem::space(existing, ec);
  if (ec || space.available >= bytes + kSpareBytes) return;
  const auto mb = [](std::uint64_t n) { return text::formatNumber(static_cast<double>(n) / (1024.0 * 1024.0), 0) + " MB"; };
  throw CommandError(errc::io,
                     "Not enough space for " + forWhat + ": it needs " + mb(bytes + kSpareBytes) + " and " +
                         files::toUtf8(existing.root_path()) + " has " + mb(space.available) + " free",
                     "Free some space, or keep audio on another drive: media.info shows them, media.set chooses one.");
}

}  // namespace maxdaw
