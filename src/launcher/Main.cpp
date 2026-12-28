// maxdaw-open.exe, copied into every project folder as "Open in MaxDaw.exe": starts the
// MaxDaw of this computer with the folder it is in. Which window shows the project is the
// host's business (src/host/OpenRequest.h).
//
// With the argument --live it opens MaxDaw Live instead, and needs no project: that is what the
// icon on the desktop runs, from a copy in the live folder (core/live/LiveShortcut.h). That copy
// does it without the argument too: somebody may find it there.
//
// Where MaxDaw is, first one that exists:
//   1. <data directory>/apps.txt, every MaxDaw that ran with that data directory, the one
//      the human opened last first; the directory is MAXDAW_DATA_DIR, or `data` in the
//      project's .maxdaw/open.ini
//   2. %USERPROFILE%\.maxdaw\apps.txt, unless MAXDAW_DATA_DIR says to use another one
//   3. for a project, `app` in .maxdaw/open.ini, the MaxDaw that saved it last. Not earlier:
//      after an update it is the old one, and every save there would make it so again.
//
// The project folder is untrusted: it may be a clone of somebody's repository. open.ini is
// believed only with a seal this Windows user made on this computer (core/session/OpenInfo.h);
// apps.txt is outside the project, in directories only MaxDaw writes to. On top of that a
// program is started only under one of MaxDaw's own names and from a full path outside the
// project folder, and DLLs are never loaded from it (see CMakeLists.txt and wWinMain).

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <windows.h>

#include "core/live/LiveShortcut.h"
#include "core/session/OpenInfo.h"
#include "core/session/ProjectFolder.h"

namespace {

constexpr const wchar_t* kHostNames[] = {L"maxdaw-host.exe", L"MaxDaw-App.exe"};
constexpr const wchar_t* kDataVariable = L"MAXDAW_DATA_DIR";
constexpr DWORD kMaxFileSize = 64 * 1024;  // both files are a few hundred bytes

std::wstring wide(std::string_view utf8) {
  std::wstring text(static_cast<std::size_t>(MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0)), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), text.data(), static_cast<int>(text.size()));
  return text;
}

std::wstring environment(const wchar_t* name) {
  std::wstring value(GetEnvironmentVariableW(name, nullptr, 0), L'\0');
  value.resize(GetEnvironmentVariableW(name, value.data(), static_cast<DWORD>(value.size())));
  return value;
}

std::wstring programPath() {
  std::wstring path(MAX_PATH, L'\0');
  for (;;) {
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (length < path.size()) {
      path.resize(length);
      return path;
    }
    path.resize(path.size() * 2);
  }
}

std::wstring parentOf(const std::wstring& path) {
  const auto separator = path.find_last_of(L'\\');
  if (separator == std::wstring::npos) return {};
  // "C:\project.json": the root keeps its backslash.
  return path.substr(0, separator == 2 && path[1] == L':' ? 3 : separator);
}

std::wstring childOf(const std::wstring& directory, const std::wstring& name) {
  return directory + (!directory.empty() && directory.back() == L'\\' ? L"" : L"\\") + name;
}

// "C:/a/../b" -> "C:\b": the only form longForm() understands.
std::wstring fullPath(const std::wstring& given) {
  std::wstring path(GetFullPathNameW(given.c_str(), 0, nullptr, nullptr), L'\0');
  path.resize(GetFullPathNameW(given.c_str(), static_cast<DWORD>(path.size()), path.data(), nullptr));
  return path;
}

// The same, but empty for anything that is not a full path on a drive: network shares and
// device paths do not name a MaxDaw installed here.
std::wstring localPath(const std::wstring& given) {
  if (given.size() < 3 || given[1] != L':' || (given[2] != L'/' && given[2] != L'\\')) return {};
  return fullPath(given);
}

// The form of a full path that is not limited to MAX_PATH characters.
std::wstring longForm(const std::wstring& path) {
  if (path.rfind(L"\\\\?\\", 0) == 0) return path;
  if (path.rfind(L"\\\\", 0) == 0) return L"\\\\?\\UNC\\" + path.substr(2);
  return L"\\\\?\\" + path;
}

bool isFile(const std::wstring& path) {
  const DWORD attributes = GetFileAttributesW(longForm(path).c_str());
  return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool isDirectory(const std::wstring& path) {
  const DWORD attributes = GetFileAttributesW(longForm(path).c_str());
  return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

std::string readFile(const std::wstring& path) {
  const HANDLE file = CreateFileW(longForm(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return {};
  std::string content(kMaxFileSize, '\0');
  DWORD size = 0;
  if (ReadFile(file, content.data(), kMaxFileSize, &size, nullptr) == 0) size = 0;
  CloseHandle(file);
  content.resize(size);
  return content;
}

std::vector<std::string> linesOf(const std::string& text) {
  std::vector<std::string> lines;
  std::string line;
  for (const char c : text) {
    if (c == '\r') continue;
    if (c == '\n')
      lines.push_back(std::exchange(line, {}));
    else
      line += c;
  }
  if (!line.empty()) lines.push_back(line);
  return lines;
}

// `given`, when it is a program this launcher may start; whether it exists is asked later.
std::wstring acceptedApp(const std::wstring& given, const std::wstring& project) {
  const std::wstring path = localPath(given);
  const std::wstring name = path.substr(path.find_last_of(L'\\') + 1);
  bool ours = false;
  for (const wchar_t* expected : kHostNames) ours = ours || CompareStringOrdinal(name.c_str(), -1, expected, -1, TRUE) == CSTR_EQUAL;
  if (!ours) return {};
  const std::wstring inside = childOf(project, L"");
  if (CompareStringOrdinal(path.substr(0, inside.size()).c_str(), -1, inside.c_str(), -1, TRUE) == CSTR_EQUAL) return {};
  return path;
}

int fail(const std::wstring& message) {
  SetProcessDPIAware();  // sharp text on a scaled screen
  MessageBoxW(nullptr, message.c_str(), L"MaxDaw", MB_OK | MB_ICONWARNING | MB_SETFOREGROUND);
  return 1;
}

std::wstring lastErrorText() {
  wchar_t* text = nullptr;
  FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
                 GetLastError(), 0, reinterpret_cast<wchar_t*>(&text), 0, nullptr);
  const std::wstring message = text != nullptr ? text : L"unknown error";
  LocalFree(text);
  return message;
}

struct DataDirectory {
  std::wstring path;   // empty: the usual one
  bool given = false;  // by MAXDAW_DATA_DIR
};

DataDirectory chosenData() {
  const std::wstring data = environment(kDataVariable);
  return data.empty() ? DataDirectory{} : DataDirectory{fullPath(data), true};
}

// The MaxDaw to start, by the rules above; else says that there is none and is empty.
std::wstring findHost(const DataDirectory& data, const std::wstring& savedBy) {
  const std::wstring here = parentOf(programPath());
  std::vector<std::wstring> lists;
  if (!data.path.empty()) lists.push_back(data.path);
  const std::wstring home = environment(L"USERPROFILE");
  if (!data.given && !home.empty()) lists.push_back(childOf(home, L".maxdaw"));
  std::vector<std::wstring> apps;
  for (const std::wstring& directory : lists)
    for (const std::string& line : linesOf(readFile(childOf(directory, wide(maxdaw::kAppListFileName))))) apps.push_back(wide(line));
  apps.push_back(savedBy);

  std::wstring gone;
  for (const std::wstring& given : apps) {
    const std::wstring app = acceptedApp(given, here);
    if (app.empty()) continue;
    if (isFile(app)) return app;
    if (gone.empty()) gone = app;
  }
  fail(L"MaxDaw was not found on this computer." + (gone.empty() ? std::wstring() : L" It used to be here:\n\n" + gone) +
       L"\n\nOpen MaxDaw once (MaxDaw-App.exe, in the folder where you unpacked it) and try again: it remembers where it "
       L"is.\n\nTo get MaxDaw: https://github.com/felipemmax/MaxDaw/releases");
  return {};
}

// `argument` as it stands on a command line.
int start(const std::wstring& host, const std::wstring& argument) {
  // The human's click gives this process the right to put a window in front; pass it on.
  AllowSetForegroundWindow(ASFW_ANY);
  std::wstring commandLine = L"\"" + host + L"\" " + argument;
  STARTUPINFOW startup{};
  startup.cb = sizeof startup;
  PROCESS_INFORMATION process{};
  if (CreateProcessW(host.c_str(), commandLine.data(), nullptr, nullptr, FALSE, CREATE_NEW_PROCESS_GROUP, nullptr,
                     parentOf(host).c_str(), &startup, &process) == 0)
    return fail(L"MaxDaw could not be started:\n\n" + host + L"\n\n" + lastErrorText());
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  return 0;
}

bool isForLive(std::wstring_view arguments) {
  while (!arguments.empty() && arguments.back() == L' ') arguments.remove_suffix(1);
  if (!arguments.empty()) return arguments == wide(maxdaw::live::kOpenerArgument);
  const std::wstring program = programPath();
  const std::wstring name = program.substr(program.find_last_of(L'\\') + 1);
  return CompareStringOrdinal(name.c_str(), -1, wide(maxdaw::live::kOpenerFileName).c_str(), -1, TRUE) == CSTR_EQUAL;
}

int openLive() {
  // The window is that of the live folder this is in, which has the window's program too. A
  // button on the taskbar comes without the MAXDAW_LIVE_DIR of whoever opened it first.
  const std::wstring here = parentOf(programPath());
  if (isDirectory(childOf(here, L"app"))) SetEnvironmentVariableW(L"MAXDAW_LIVE_DIR", here.c_str());
  const std::wstring host = findHost(chosenData(), {});
  return host.empty() ? 1 : start(host, L"--live");
}

int openProject() {
  const std::wstring project = parentOf(programPath());
  if (!isFile(childOf(project, L"project.json")))
    return fail(L"There is no MaxDaw project in this folder:\n\n" + project +
                L"\n\nThis program opens the project it is next to (the file project.json). If you are looking inside a "
                L"zip file, extract the whole folder first.");

  std::wstring savedBy;
  DataDirectory data = chosenData();
  const std::string info = readFile(childOf(childOf(project, wide(maxdaw::kLocalDir)), wide(maxdaw::kOpenInfoFileName)));
  for (const std::string& line : linesOf(maxdaw::openinfo::verified(info))) {
    if (line.rfind("app=", 0) == 0) savedBy = wide(std::string_view(line).substr(4));
    if (line.rfind("data=", 0) == 0 && !data.given) {
      const std::wstring directory = localPath(wide(std::string_view(line).substr(5)));
      if (!directory.empty() && isDirectory(directory)) {
        data.path = directory;
        SetEnvironmentVariableW(kDataVariable, directory.c_str());
      }
    }
  }
  const std::wstring host = findHost(data, savedBy);
  if (host.empty()) return 1;
  // A trailing backslash (a project at the root of a drive) would escape the closing quote.
  return start(host, L"\"" + project + (project.back() == L'\\' ? L"\\" : L"") + L"\"");
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR arguments, int) {
  // What Windows loads later (themes, input methods for the message box) from System32 only.
  SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
  return isForLive(arguments) ? openLive() : openProject();
}
