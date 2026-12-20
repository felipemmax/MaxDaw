#include "core/util/AppPaths.h"

#include <juce_core/juce_core.h>

#include "core/util/Files.h"

namespace maxdaw {

std::string environmentVariable(const std::string& name, const std::string& fallback) {
  const juce::String value = juce::SystemStats::getEnvironmentVariable(juce::String(name), {});
  return value.isEmpty() ? fallback : value.toStdString();
}

std::filesystem::path appDataDirectory() {
  const std::string overridden = environmentVariable("MAXDAW_DATA_DIR");
  if (!overridden.empty()) return files::fromUtf8(overridden);
  // The home directory, not %APPDATA%: Windows redirects AppData per packaged
  // (MSIX) application, so a client started from such an app and a host started
  // from a normal shell would each see their own instances/ and never meet.
  const juce::File home = juce::File::getSpecialLocation(juce::File::userHomeDirectory);
  return files::fromUtf8(home.getChildFile(".maxdaw").getFullPathName().toStdString());
}

}  // namespace maxdaw
