#include "core/util/AppSettings.h"

#include <system_error>

#include "core/commands/CommandError.h"
#include "core/util/AppPaths.h"
#include "core/util/Files.h"

namespace maxdaw {

namespace {

std::filesystem::path settingsFile() { return appDataDirectory() / "settings.json"; }

}  // namespace

json readAppSettings() {
  try {
    json settings = json::parse(files::readText(settingsFile()), nullptr, /*allow_exceptions=*/false);
    if (settings.is_object()) return settings;
  } catch (const CommandError&) {
    // No file yet: nothing has been set.
  }
  return json::object();
}

void writeAppSetting(const std::string& key, const json& value) {
  json settings = json::object();
  std::error_code ec;
  if (std::filesystem::exists(settingsFile(), ec)) {
    // Read again, strictly: writing on top of settings that could not be read just now
    // would lose them. (readText throws E_IO.)
    settings = json::parse(files::readText(settingsFile()), nullptr, /*allow_exceptions=*/false);
    if (!settings.is_object()) {
      // Damaged, or edited by hand with a typo: kept for a human to look at.
      std::filesystem::path broken = settingsFile();
      broken += ".broken";
      std::filesystem::rename(settingsFile(), broken, ec);
      settings = json::object();
    }
  }
  if (value.is_null())
    settings.erase(key);
  else
    settings[key] = value;
  files::createDirectories(appDataDirectory());
  files::writeTextAtomic(settingsFile(), settings.dump(2) + "\n", files::Flush::ToDisk);
}

}  // namespace maxdaw
