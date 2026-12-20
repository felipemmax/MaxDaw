#pragma once

#include <string>
#include <vector>

namespace maxdaw::ui {

// What the window remembers between runs, in <data>/ui.json. Only conveniences live
// here (the recent-projects list); nothing a project or an agent depends on.
class UiSettings {
 public:
  UiSettings();

  const std::vector<std::string>& recentProjects() const { return recent_; }
  // Moves `directory` (UTF-8) to the top of the list and saves.
  void addRecentProject(const std::string& directory);
  void clearRecentProjects();

 private:
  void save() const;
  std::vector<std::string> recent_;
};

}  // namespace maxdaw::ui
