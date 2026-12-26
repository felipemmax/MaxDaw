#include "core/util/AppPaths.h"

#include <cstdlib>
#include <system_error>

#include <juce_core/juce_core.h>

#include "core/util/Files.h"

namespace maxdaw {

std::string environmentVariable(const std::string& name, const std::string& fallback) {
  const juce::String value = juce::SystemStats::getEnvironmentVariable(juce::String(name), {});
  return value.isEmpty() ? fallback : value.toStdString();
}

std::filesystem::path appDataDirectory() {
  const std::string overridden = environmentVariable("MAXDAW_DATA_DIR");
  if (!overridden.empty()) {
    const std::filesystem::path path = files::fromUtf8(overridden);
    std::error_code ec;
    const std::filesystem::path absolute = std::filesystem::absolute(path, ec);
    return ec ? path : absolute.lexically_normal();
  }
  // The home directory, not %APPDATA%: Windows redirects AppData per packaged
  // (MSIX) application, so a client started from such an app and a host started
  // from a normal shell would each see their own instances/ and never meet.
  const juce::File home = juce::File::getSpecialLocation(juce::File::userHomeDirectory);
  return files::fromUtf8(home.getChildFile(".maxdaw").getFullPathName().toStdString());
}

std::filesystem::path executableDirectory() {
  const juce::File exe = juce::File::getSpecialLocation(juce::File::currentExecutableFile);
  return files::fromUtf8(exe.getParentDirectory().getFullPathName().toStdString());
}

void exportAbsoluteDataDirectory() {
  const std::string overridden = environmentVariable("MAXDAW_DATA_DIR");
  if (overridden.empty() || files::fromUtf8(overridden).is_absolute()) return;
  const std::filesystem::path absolute = appDataDirectory();
#if defined(_WIN32)
  _wputenv_s(L"MAXDAW_DATA_DIR", absolute.wstring().c_str());
#else
  setenv("MAXDAW_DATA_DIR", absolute.c_str(), 1);
#endif
}

}  // namespace maxdaw
