#include "core/util/FolderIdentity.h"

#if defined(_WIN32)
#include <windows.h>

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <optional>
#include <string_view>
#include <vector>

#include "core/util/Files.h"
#endif

namespace maxdaw::files {

#if defined(_WIN32)

namespace {

constexpr DWORD kShareAll = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;

struct Handle {
  HANDLE value = INVALID_HANDLE_VALUE;
  explicit Handle(HANDLE handle) : value(handle) {}
  ~Handle() {
    if (value != INVALID_HANDLE_VALUE) CloseHandle(value);
  }
  Handle(const Handle&) = delete;
  Handle& operator=(const Handle&) = delete;
  explicit operator bool() const { return value != INVALID_HANDLE_VALUE; }
};

// An empty card reader would ask for a disk in a message box.
struct QuietErrors {
  DWORD previous = 0;
  QuietErrors() { SetThreadErrorMode(SEM_FAILCRITICALERRORS, &previous); }
  ~QuietErrors() { SetThreadErrorMode(previous, nullptr); }
  QuietErrors(const QuietErrors&) = delete;
  QuietErrors& operator=(const QuietErrors&) = delete;
};

HANDLE openFolder(const std::filesystem::path& folder) {
  return CreateFileW(folder.c_str(), FILE_READ_ATTRIBUTES, kShareAll, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
}

std::optional<FILE_ID_INFO> idOf(const Handle& folder) {
  FILE_ID_INFO info{};
  DWORD flags = 0;
  // FAT makes its numbers up from where the entry is, so they change with every rename.
  if (!folder || !GetVolumeInformationByHandleW(folder.value, nullptr, 0, nullptr, nullptr, &flags, nullptr, 0) ||
      (flags & FILE_SUPPORTS_OPEN_BY_FILE_ID) == 0 || !GetFileInformationByHandleEx(folder.value, FileIdInfo, &info, sizeof info))
    return std::nullopt;
  return info;
}

std::string textOf(const FILE_ID_INFO& info) {
  char digits[24];
  std::snprintf(digits, sizeof digits, "%016llx:", static_cast<unsigned long long>(info.VolumeSerialNumber));
  std::string text = digits;
  for (const BYTE byte : info.FileId.Identifier) {
    std::snprintf(digits, sizeof digits, "%02x", static_cast<unsigned>(byte));
    text += digits;
  }
  return text;
}

// False when `digits` is anything but hexadecimal digits.
template <typename Number>
bool parseHex(std::string_view digits, Number& number) {
  const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), number, 16);
  return error == std::errc() && end == digits.data() + digits.size();
}

std::optional<FILE_ID_INFO> parse(std::string_view identity) {
  FILE_ID_INFO info{};
  constexpr std::size_t kVolumeDigits = 2 * sizeof info.VolumeSerialNumber, kBytes = sizeof info.FileId.Identifier;
  if (identity.size() != kVolumeDigits + 1 + 2 * kBytes || identity[kVolumeDigits] != ':' ||
      !parseHex(identity.substr(0, kVolumeDigits), info.VolumeSerialNumber))
    return std::nullopt;
  for (std::size_t i = 0; i < kBytes; ++i)
    if (!parseHex(identity.substr(kVolumeDigits + 1 + 2 * i, 2), info.FileId.Identifier[i])) return std::nullopt;
  return info;
}

std::filesystem::path pathOf(const Handle& folder) {
  std::wstring path(32768, L'\0');
  const DWORD size = GetFinalPathNameByHandleW(folder.value, path.data(), static_cast<DWORD>(path.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
  if (size == 0 || size >= path.size()) return {};
  path.resize(size);
  if (path.rfind(L"\\\\?\\UNC\\", 0) == 0)
    path.replace(0, 8, L"\\\\");
  else if (path.rfind(L"\\\\?\\", 0) == 0)
    path.erase(0, 4);
  return path;
}

bool isInRecycleBin(const std::filesystem::path& path) {
  return std::any_of(path.begin(), path.end(), [](const auto& part) { return nameKey(part) == "$recycle.bin"; });
}

}  // namespace

std::string folderIdentity(const std::filesystem::path& folder) {
  const auto id = idOf(Handle(openFolder(folder)));
  return id ? textOf(*id) : std::string();
}

std::filesystem::path findFolder(const std::string& identity, const std::filesystem::path& lastSeen) {
  const auto wanted = parse(identity);
  if (!wanted) return {};
  const QuietErrors quiet;
  std::vector<std::filesystem::path> drives;
  if (const std::wstring name = lastSeen.root_name().wstring(); name.size() == 2 && name[1] == L':') drives.push_back(name + L"\\");
  const DWORD present = GetLogicalDrives();
  for (int i = 0; i < 26; ++i) {
    const std::filesystem::path root = std::wstring(1, static_cast<wchar_t>(L'A' + i)) + L":\\";
    const UINT type = (present & (1u << i)) != 0 ? GetDriveTypeW(root.c_str()) : DRIVE_NO_ROOT_DIR;
    // A disconnected network drive can take half a minute to say so.
    if (type == DRIVE_FIXED || type == DRIVE_REMOVABLE) drives.push_back(root);
  }
  for (const auto& drive : drives) {
    const Handle root(openFolder(drive));
    const auto volume = idOf(root);
    if (!volume || volume->VolumeSerialNumber != wanted->VolumeSerialNumber) continue;
    FILE_ID_DESCRIPTOR id{};
    id.dwSize = sizeof id;
    id.Type = ExtendedFileIdType;
    id.ExtendedFileId = wanted->FileId;
    const Handle folder(OpenFileById(root.value, &id, FILE_READ_ATTRIBUTES, kShareAll, nullptr, FILE_FLAG_BACKUP_SEMANTICS));
    if (!folder) return {};
    const std::filesystem::path path = pathOf(folder);
    return isInRecycleBin(path) ? std::filesystem::path() : path;
  }
  return {};
}

#else

std::string folderIdentity(const std::filesystem::path&) { return {}; }
std::filesystem::path findFolder(const std::string&, const std::filesystem::path&) { return {}; }

#endif

}  // namespace maxdaw::files
