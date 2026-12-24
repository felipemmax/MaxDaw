#pragma once

#include <string>

#include <juce_gui_basics/juce_gui_basics.h>

#include "core/model/Project.h"
#include "ui/util/Shell.h"

// How the window shows and edits the audio between tracks that goes through a plugin:
// an effect's sidechain input and an instrument's extra outputs (docs/ARCHITECTURE.md
// section 6). The menus run fx.setSidechain and plugin.setOutput.

namespace maxdaw::ui {

// "Kit out 2, 3" for a track that extra outputs of instruments play into; empty for others.
juce::String incomingOutputsText(const Project& project, const std::string& trackId);
// True when an extra output of `from`'s instrument plays into `to`.
bool playsInto(const Project& project, const std::string& from, const std::string& to);
// The track an effect's sidechain listens to, by name; empty when it has none.
juce::String sidechainSourceName(const Project& project, const PluginSlot& slot);

// What plugin.buses says about a slot; null when the plugin is not loaded.
json queryBuses(Shell& shell, const std::string& slotId);
// True when the slot is an effect with a sidechain input, or with one connected.
bool offersSidechain(Shell& shell, const PluginSlot& slot);

// The choice of a sidechain source, as items of `menu`.
void addSidechainItems(Shell& shell, juce::PopupMenu& menu, const std::string& slotId);
// The choice of where one extra output plays, as items of `menu`.
void addOutputItems(Shell& shell, juce::PopupMenu& menu, const std::string& slotId, int output);
// A "Sidechain" or "Outputs" submenu when the plugin in the slot has such buses.
void addBusesSubMenu(Shell& shell, juce::PopupMenu& menu, const std::string& slotId);

}  // namespace maxdaw::ui
