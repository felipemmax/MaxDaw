#include "ui/util/UiSettings.h"

#include <algorithm>
#include <utility>

#include <juce_core/juce_core.h>

#include "core/Json.h"
#include "core/util/AppPaths.h"
#include "core/util/Files.h"

namespace maxdaw::ui {

namespace {
constexpr std::size_t kMaxRecent = 10;
std::filesystem::path settingsFile() { return appDataDirectory() / "ui.json"; }
}  // namespace

std::string UiSettings::defaultUserName() {
  juce::String name = juce::SystemStats::getFullUserName().trim();
  if (name.isEmpty()) name = juce::SystemStats::getLogonName().trim();
  if (name.isEmpty()) name = "human";
  return name.toStdString();
}

UiSettings::UiSettings() : userName_(defaultUserName()) {
  try {
    const json stored = json::parse(files::readText(settingsFile()));
    if (const auto it = stored.find("recentProjects"); it != stored.end() && it->is_array())
      for (const auto& entry : *it)
        if (entry.is_string() && recent_.size() < kMaxRecent) recent_.push_back(entry.get<std::string>());
    if (const auto it = stored.find("userName"); it != stored.end() && it->is_string() && !it->get<std::string>().empty()) {
      userName_ = it->get<std::string>();
      userNameSet_ = true;
    }
    if (const auto it = stored.find("keepPreviousExport"); it != stored.end() && it->is_boolean()) keepPreviousExport_ = it->get<bool>();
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

void UiSettings::setUserName(const std::string& name) {
  const std::string trimmed = juce::String::fromUTF8(name.c_str()).trim().toStdString();
  userNameSet_ = !trimmed.empty();
  userName_ = userNameSet_ ? trimmed : defaultUserName();
  save();
}

void UiSettings::setKeepsPreviousExport(bool keep) {
  if (std::exchange(keepPreviousExport_, keep) != keep) save();
}

void UiSettings::save() const {
  try {
    files::createDirectories(appDataDirectory());
    json stored = {{"recentProjects", recent_}};
    if (userNameSet_) stored["userName"] = userName_;
    if (keepPreviousExport_) stored["keepPreviousExport"] = true;
    files::writeTextAtomic(settingsFile(), stored.dump(2) + "\n");
  } catch (const std::exception&) {
    // Losing these conveniences is not worth interrupting the user for.
  }
}

}  // namespace maxdaw::ui
