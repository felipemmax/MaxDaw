#pragma once

#include <functional>

#include <juce_gui_basics/juce_gui_basics.h>

#include "core/commands/CommandRegistry.h"

// Commands that belong to the window. Core and engine cannot depend on the UI, so
// these are not found by file name like the other families: the host calls
// registerUiCommands once, after registerCoreCommands and Engine::registerCommands.

namespace maxdaw {

struct UiCommandHooks {
  // The main window, created (hidden) on demand so a headless host can still be
  // looked at. May return nullptr when a window cannot be created.
  std::function<juce::DocumentWindow*()> window;
};

// Adds:
//   ui.screenshot {file, target?, clip?, width?, height?}   PNG of the window or one of its panes
//   ui.showComment {id, thread?}                            jump to a comment, open its thread
//   ui.showDialog {dialog, close?}                          open (or close) one of the dialogs
//   ui.timeSelection {bars?|start,end, tracks?, compose?, clear?}   highlight a range in the window
//   master.set {volumeDb}                                   only if no other module registered it
void registerUiCommands(CommandRegistry& registry, UiCommandHooks hooks);

}  // namespace maxdaw
