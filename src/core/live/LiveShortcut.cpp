#include "core/live/LiveShortcut.h"

#include <functional>
#include <system_error>

#if defined(_WIN32)
#include <windows.h>
// after windows.h
#include <propsys.h>
#include <shlobj.h>
#include <wrl/client.h>
// last: with initguid.h, propkey.h defines what it names
#include <initguid.h>
#include <propkey.h>
#endif

#include <juce_core/juce_core.h>

#include "core/commands/CommandError.h"
#include "core/live/Language.h"
#include "core/live/LiveFolder.h"
#include "core/session/ProjectFolder.h"
#include "core/util/AppPaths.h"
#include "core/util/Files.h"

namespace maxdaw::live {

namespace {

#if defined(_WIN32)

using Microsoft::WRL::ComPtr;

// COM on the thread that asks: the message thread has it already, a worker does not.
class Com {
 public:
  Com() : begun_(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))) {}
  ~Com() {
    if (begun_) CoUninitialize();
  }
  Com(const Com&) = delete;
  Com& operator=(const Com&) = delete;

 private:
  bool begun_;
};

std::wstring nativePath(std::filesystem::path path) { return path.make_preferred().wstring(); }

std::string utf8(const wchar_t* text) { return juce::String(text).toStdString(); }

HRESULT save(const std::filesystem::path& file, const std::filesystem::path& opener) {
  ComPtr<IShellLinkW> link;
  if (const HRESULT made = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link)); FAILED(made)) return made;
  const std::wstring target = nativePath(opener);
  if (const HRESULT set = link->SetPath(target.c_str()); FAILED(set)) return set;
  link->SetArguments(juce::String(kOpenerArgument).toWideCharPointer());
  link->SetWorkingDirectory(nativePath(opener.parent_path()).c_str());
  link->SetIconLocation(target.c_str(), 0);
  link->SetDescription(juce::String::fromUTF8(say("Follow the agents while they make music", "Acompanhar os agentes enquanto fazem a música").c_str()).toWideCharPointer());
  ComPtr<IPropertyStore> properties;
  if (SUCCEEDED(link.As(&properties))) {
    PROPVARIANT id{};
    id.vt = VT_LPWSTR;
    std::wstring text = juce::String(taskbarId()).toWideCharPointer();
    id.pwszVal = text.data();  // copied by SetValue
    if (SUCCEEDED(properties->SetValue(PKEY_AppUserModel_ID, id))) properties->Commit();
  }
  ComPtr<IPersistFile> persist;
  if (const HRESULT got = link.As(&persist); FAILED(got)) return got;
  return persist->Save(nativePath(file).c_str(), TRUE);
}

#endif

}  // namespace

std::string taskbarId() {
  const std::string id = "MaxDaw.Live";
  return isUsersDirectory() ? id : id + "." + std::to_string(std::hash<std::string>{}(folderKey(directory())));
}

std::filesystem::path openerFile() { return directory() / kOpenerFileName; }

void installOpener() {
  files::createDirectories(directory());
  copyLauncher(openerFile());
  std::error_code ec;
  for (const char* name : {"maxdaw-host.exe", "MaxDaw-App.exe"}) {
    const std::filesystem::path host = executableDirectory() / name;
    if (!std::filesystem::is_regular_file(host, ec)) continue;
    // It reads the list of MAXDAW_DATA_DIR where the human has set that, else the one in their
    // home folder: this process may have an agent's.
    rememberApp(host, /*openedByHuman=*/false);
    if (isUsersDirectory()) rememberApp(host, /*openedByHuman=*/false, userDataDirectory());
    return;
  }
}

std::filesystem::path shortcutFile() {
  if (!isUsersDirectory()) return {};
  return files::fromUtf8(juce::File::getSpecialLocation(juce::File::userDesktopDirectory).getChildFile("MaxDaw Live.lnk").getFullPathName().toStdString());
}

std::optional<Shortcut> readShortcut(const std::filesystem::path& file) {
#if defined(_WIN32)
  std::error_code ec;
  if (!std::filesystem::is_regular_file(file, ec)) return std::nullopt;
  const Com com;
  ComPtr<IShellLinkW> link;
  ComPtr<IPersistFile> persist;
  if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) || FAILED(link.As(&persist)) ||
      FAILED(persist->Load(nativePath(file).c_str(), STGM_READ)))
    return std::nullopt;
  wchar_t program[INFOTIPSIZE] = {};
  wchar_t arguments[INFOTIPSIZE] = {};
  if (FAILED(link->GetPath(program, INFOTIPSIZE, nullptr, SLGP_RAWPATH)) || FAILED(link->GetArguments(arguments, INFOTIPSIZE))) return std::nullopt;
  if (utf8(arguments) != kOpenerArgument) return std::nullopt;
  Shortcut found{std::filesystem::path(program), {}};
  ComPtr<IPropertyStore> properties;
  PROPVARIANT id{};
  if (SUCCEEDED(link.As(&properties)) && SUCCEEDED(properties->GetValue(PKEY_AppUserModel_ID, &id))) {
    if (id.vt == VT_LPWSTR) found.taskbarId = utf8(id.pwszVal);
    PropVariantClear(&id);
  }
  return found;
#else
  juce::ignoreUnused(file);
  return std::nullopt;
#endif
}

void writeShortcut(const std::filesystem::path& file, const std::filesystem::path& opener) {
#if defined(_WIN32)
  const Com com;
  if (const HRESULT saved = save(file, opener); FAILED(saved))
    throw CommandError(errc::io, "The icon could not be put on the desktop: " + files::toUtf8(file) + " (" + juce::String::toHexString(static_cast<int>(saved)).toStdString() + ")",
                       "Close what has the file open and try again, or open the window with live.show.");
#else
  juce::ignoreUnused(file, opener);
  throw CommandError(errc::unsupported, "MaxDaw puts icons on the desktop of Windows only", "Open the window with live.show.");
#endif
}

bool removeShortcut(const std::filesystem::path& file) {
  if (!readShortcut(file)) return false;
  std::error_code ec;
  std::filesystem::remove(file, ec);
  if (ec) throw CommandError(errc::io, "The icon could not be taken from the desktop: " + files::toUtf8(file), "Close what has the file open and try again, or delete it there.");
  return true;
}

}  // namespace maxdaw::live
