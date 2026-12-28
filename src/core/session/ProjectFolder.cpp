#include "core/session/ProjectFolder.h"

#include <algorithm>
#include <sstream>
#include <system_error>

#if defined(_WIN32)
#include <windows.h>
#endif

#include "core/commands/CommandError.h"
#include "core/session/OpenInfo.h"
#include "core/util/AppPaths.h"
#include "core/util/Files.h"

namespace maxdaw {

namespace {

constexpr std::size_t kMaxApps = 8;

#if defined(_WIN32)
constexpr const char* kHostExecutable = "maxdaw-host.exe";
#else
constexpr const char* kHostExecutable = "maxdaw-host";
#endif

constexpr const char* kGitIgnore =
    "# Written once by MaxDaw; edit it as you like.\n"
    "# Git keeps the project: project.json, plugin-state/ and your own notes. Audio is too\n"
    "# big for it and stays in the media folder ('maxdaw media.info' shows where).\n"
    "/audio/\n"
    "/renders/\n"
    "/history/\n"
    "*.wav\n"
    "*.flac\n"
    "*.aif\n"
    "*.aiff\n"
    "*.mp3\n"
    "*.ogg\n"
    "*.m4a\n"
    "*.part\n"
    "\n"
    "# Of this computer only; MaxDaw writes them again when the project is saved.\n"
    "/Open in MaxDaw.exe\n"
    "/.maxdaw/\n";

constexpr const char* kGitAttributes =
    "# Written once by MaxDaw; edit it as you like.\n"
    "project.json text eol=lf\n"
    "/plugin-state/** binary\n";

// Runs one step and notes its outcome under `name`.
template <typename Step>
void attempt(PreparedFolder& result, const std::string& name, Step&& step) {
  try {
    if (step()) result.written.push_back(name);
  } catch (const std::exception& e) {
    result.problems.push_back(name + ": " + e.what());
  }
}

bool writeIfMissing(const std::filesystem::path& file, const char* content) {
  std::error_code ec;
  if (std::filesystem::exists(file, ec)) return false;
  files::writeTextAtomic(file, content);
  return true;
}

bool writeIfDifferent(const std::filesystem::path& file, const std::string& content) {
  std::error_code ec;
  if (std::filesystem::is_regular_file(file, ec) && files::readText(file) == content) return false;
  files::writeTextAtomic(file, content);
  return true;
}

void hide(const std::filesystem::path& directory) {
#if defined(_WIN32)
  const DWORD attributes = GetFileAttributesW(directory.c_str());
  if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_HIDDEN) == 0)
    SetFileAttributesW(directory.c_str(), attributes | FILE_ATTRIBUTE_HIDDEN);
#else
  (void)directory;  // the leading dot does it
#endif
}

}  // namespace

bool copyLauncher(const std::filesystem::path& target) {
  const std::filesystem::path source = executableDirectory() / kLauncherSourceName;
  std::error_code ec;
  if (!std::filesystem::is_regular_file(source, ec)) {
#if defined(_WIN32)
    throw CommandError(errc::io, std::string(kLauncherSourceName) + " is not next to " + kHostExecutable +
                                     "; copy it there from the MaxDaw download");
#else
    return false;  // there is none for this platform
#endif
  }
  if (std::filesystem::is_regular_file(target, ec) &&
      std::filesystem::file_size(source, ec) == std::filesystem::file_size(target, ec) &&
      files::readBytes(source) == files::readBytes(target))
    return false;
  files::writeBytesAtomic(target, files::readBytes(source));
  return true;
}

PreparedFolder prepareProjectFolder(const std::filesystem::path& projectDirectory) {
  PreparedFolder result;
  attempt(result, ".gitignore", [&] { return writeIfMissing(projectDirectory / ".gitignore", kGitIgnore); });
  attempt(result, ".gitattributes", [&] { return writeIfMissing(projectDirectory / ".gitattributes", kGitAttributes); });
  attempt(result, kLauncherFileName, [&] { return copyLauncher(projectDirectory / kLauncherFileName); });
  attempt(result, std::string(kLocalDir) + "/" + kOpenInfoFileName, [&] {
    const std::filesystem::path host = executableDirectory() / kHostExecutable;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(host, ec)) return false;
    std::string info = "app=" + files::toUtf8(host) + "\n";
    if (!environmentVariable("MAXDAW_DATA_DIR").empty()) info += "data=" + files::toUtf8(appDataDirectory()) + "\n";
    const std::filesystem::path directory = projectDirectory / kLocalDir;
    files::createDirectories(directory);
    hide(directory);
    // Sealing the same lines twice gives two different texts: compare what they say.
    const std::filesystem::path file = directory / kOpenInfoFileName;
    if (std::filesystem::is_regular_file(file, ec) && openinfo::verified(files::readText(file)) == info) return false;
    return writeIfDifferent(file, openinfo::sealed(info));
  });
  return result;
}

void rememberApp(const std::filesystem::path& hostExecutable, bool openedByHuman, const std::filesystem::path& data) {
  try {
    const std::filesystem::path directory = data.empty() ? appDataDirectory() : data;
    const std::filesystem::path file = directory / kAppListFileName;
    const std::string host = files::toUtf8(hostExecutable);
    std::vector<std::string> apps;
    if (openedByHuman) apps.push_back(host);
    std::error_code ec;
    if (std::filesystem::is_regular_file(file, ec)) {
      std::istringstream lines(files::readText(file));
      for (std::string line; std::getline(lines, line) && apps.size() < kMaxApps;) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.empty() || std::find(apps.begin(), apps.end(), line) != apps.end()) continue;
        if (std::filesystem::is_regular_file(files::fromUtf8(line), ec)) apps.push_back(line);
      }
    }
    if (apps.size() < kMaxApps && std::find(apps.begin(), apps.end(), host) == apps.end()) apps.push_back(host);
    std::string text;
    for (const auto& app : apps) text += app + "\n";
    files::createDirectories(directory);
    writeIfDifferent(file, text);
  } catch (const std::exception&) {
    // Only a convenience for launchers.
  }
}

}  // namespace maxdaw
