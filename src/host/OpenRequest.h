#pragma once

#include <filesystem>
#include <memory>
#include <string>

#include <juce_core/juce_core.h>

namespace maxdaw {

// Which host shows a project to a human who opened it from outside a MaxDaw window: a
// double-click on "Open in MaxDaw.exe" or MaxDaw-App.exe, a folder dropped on it, or
// `maxdaw open`. Two rules decide everything: nobody's open work is replaced, and a project
// is never open twice. In this order:
//
//   1. a host of this data directory has the project open: its window comes to the front;
//   2. the instance asked for ("default") is not running: this process becomes it;
//   3. it is running but nobody has used it (never saved, no change, no track): it opens the
//      project;
//   4. otherwise this process becomes a new instance named after the project
//      (instanceNameForProject).
//
// Hosts that are starting, or busy loading the project, are waited for, and only one process
// at a time looks for the host of one project (projectLockName): double-clicks in a row end in
// one window, however long the project takes to load.
struct OpenTarget {
  std::string instance;
  // The host that now shows the project; 0 when this process is to become `instance`...
  long long pid = 0;
  // ...and then this is the instance's lock, taken.
  std::unique_ptr<juce::InterProcessLock> lock;
  // Also then: the project's lock, null without a project. To be kept until others can see
  // that this process opens it (instanceOpeningProject), and released on this thread.
  std::unique_ptr<juce::InterProcessLock> projectLock;
};

// `project` is a directory with a project.json, or empty: just MaxDaw, whatever it has open
// (steps 1, 3 and 4 do not apply). Blocks until the window is up; throws CommandError.
OpenTarget openForHuman(const std::filesystem::path& project, const std::string& preferredInstance);

// The lock a host holds for the life of its process; null when another one has it.
std::unique_ptr<juce::InterProcessLock> takeInstance(const std::string& instance);

}  // namespace maxdaw
