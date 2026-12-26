#pragma once

#include <string>
#include <string_view>

#if defined(_WIN32)
#include <windows.h>
#include <dpapi.h>
#pragma comment(lib, "crypt32.lib")
#endif

// The content of <project>/.maxdaw/open.ini (ProjectFolder.h), and why the launcher can
// believe it. Header-only and without JUCE: src/launcher includes it and links nothing else
// of MaxDaw.
//
//   app=C:/MaxDaw/maxdaw-host.exe      the program to start
//   data=D:/MaxDaw data                MAXDAW_DATA_DIR, when the project was saved with one
//   seal=01000000d08c9ddf...           the lines above, encrypted for this Windows user
//
// A project folder can come from anybody: a cloned repository could carry an open.ini that
// names a program of its own, or a data directory whose plugin cache does. A name or a
// location proves nothing (the file could point to a network share), and asking "is this
// path in apps.txt?" cannot vouch for `data`, where that very list is. So MaxDaw seals the
// lines with the user's own Windows key (DPAPI): only a program running as this user on this
// computer can have written a seal that opens here. Without one, or when it does not match
// the lines, the launcher acts as if there were no open.ini.

namespace maxdaw::openinfo {

inline constexpr const char* kSealKey = "seal=";

#if defined(_WIN32)

// Mixed into the key, so that no other program's DPAPI data can pass for a seal.
inline DATA_BLOB sealPurpose() {
  static char purpose[] = "MaxDaw open.ini 1";
  return {sizeof purpose, reinterpret_cast<BYTE*>(purpose)};
}

// `lines` followed by their seal line; `lines` alone when Windows will not encrypt.
inline std::string sealed(const std::string& lines) {
  DATA_BLOB input{static_cast<DWORD>(lines.size()), reinterpret_cast<BYTE*>(const_cast<char*>(lines.data()))};
  DATA_BLOB purpose = sealPurpose();
  DATA_BLOB output{};
  if (!CryptProtectData(&input, nullptr, &purpose, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output)) return lines;
  std::string text = lines + kSealKey;
  for (DWORD i = 0; i < output.cbData; ++i) {
    text += "0123456789abcdef"[output.pbData[i] >> 4];
    text += "0123456789abcdef"[output.pbData[i] & 15];
  }
  LocalFree(output.pbData);
  return text + "\n";
}

// The lines of an open.ini written by this user on this computer; "" for any other.
inline std::string verified(std::string_view file) {
  const auto at = file.find(kSealKey);
  if (at == std::string_view::npos || (at > 0 && file[at - 1] != '\n')) return {};
  const std::string_view lines = file.substr(0, at);
  std::string bytes;
  int high = -1;
  for (const char c : file.substr(at + std::string_view(kSealKey).size())) {
    const int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
    if (digit < 0) break;
    if (high < 0) {
      high = digit;
    } else {
      bytes += static_cast<char>(high * 16 + digit);
      high = -1;
    }
  }
  DATA_BLOB input{static_cast<DWORD>(bytes.size()), reinterpret_cast<BYTE*>(bytes.data())};
  DATA_BLOB purpose = sealPurpose();
  DATA_BLOB output{};
  if (!CryptUnprotectData(&input, nullptr, &purpose, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output)) return {};
  const std::string original(reinterpret_cast<const char*>(output.pbData), output.cbData);
  LocalFree(output.pbData);
  return original == lines ? original : std::string();
}

#else

// There is no launcher here, so nobody asks.
inline std::string sealed(const std::string& lines) { return lines; }
inline std::string verified(std::string_view) { return {}; }

#endif

}  // namespace maxdaw::openinfo
