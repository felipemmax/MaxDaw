#include "ui/util/UiSettings.h"

#include <algorithm>

#include "core/Json.h"
#include "core/util/AppPaths.h"
#include "core/util/Files.h"

namespace maxdaw::ui {

namespace {
constexpr std::size_t kMaxRecent = 10;
std::filesystem::path settingsFile() { return appDataDirectory() / "ui.json"; }
}  // namespace

UiSettings::UiSettings() {
  try {
    const json stored = json::parse(files::readText(settingsFile()));
    if (const auto it = stored.find("recentProjects"); it != stored.end() && it->is_array())
      for (const auto& entry : *it)
        if (entry.is_string() && recent_.size() < kMaxRecent) recent_.push_back(entry.get<std::string>());
  } catch (const std::exception&) {
    // No settings yet, or an unreadable file: start with defaults.
  }
}

void UiSettings::addRecentProject(const std::string& directory) {
  if (directory.empty()) return;
  if (!recent_.empty() && recent_.front() == directory) return;
  recent_.erase(std::remove(recent_.begin(), recent_.end(), directory), recent_.end());
  recent_.insert(recent_.begin(), directory);
  if (recent_.size() > kMaxRecent) recent_.resize(kMaxRecent);
  save();
}

void UiSettings::clearRecentProjects() {
  recent_.clear();
  save();
}

void UiSettings::save() const {
  try {
    files::createDirectories(appDataDirectory());
    files::writeTextAtomic(settingsFile(), json{{"recentProjects", recent_}}.dump(2) + "\n");
  } catch (const std::exception&) {
    // Losing the recent list is not worth interrupting the user for.
  }
}

}  // namespace maxdaw::ui
