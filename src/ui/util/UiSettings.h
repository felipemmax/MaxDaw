#pragma once

#include <string>
#include <vector>

namespace maxdaw::ui {

// What the window remembers between runs, in <data>/ui.json. Only conveniences live
// here (the recent-projects list, the name comments are signed with); nothing a
// project or an agent depends on.
class UiSettings {
 public:
  UiSettings();

  const std::vector<std::string>& recentProjects() const { return recent_; }
  // Moves `directory` (UTF-8) to the top of the list and saves.
  void addRecentProject(const std::string& directory);
  void clearRecentProjects();

  // "Your name": who the window's comments and edits are attributed to. Defaults to
  // the OS user's full name (its logon name when that is empty). UTF-8.
  const std::string& userName() const { return userName_; }
  // An empty name restores the default. Saves.
  void setUserName(const std::string& name);
  static std::string defaultUserName();

  // Whether the export dialog comes up with "Keep the previous version" ticked: as it was
  // left. Setting it saves.
  bool keepsPreviousExport() const { return keepPreviousExport_; }
  void setKeepsPreviousExport(bool keep);

 private:
  void save() const;
  std::vector<std::string> recent_;
  std::string userName_;
  bool userNameSet_ = false;  // false: userName_ is the OS default and is not written
  bool keepPreviousExport_ = false;
};

}  // namespace maxdaw::ui
