#pragma once

#include <functional>
#include <string>
#include <vector>

#include <juce_gui_basics/juce_gui_basics.h>

#include "ui/MainWindow.h"
#include "ui/util/CommandRunner.h"

namespace maxdaw::ui {

struct PluginEntry {
  std::string id;
  juce::String name;
  juce::String vendor;
  juce::String kind;    // "instrument" | "effect"
  juce::String format;  // "builtin" | "vst3" | ...
};

struct InstrumentPreset {
  std::string name;
  juce::String plugin;
  juce::String tags;
  juce::String description;
};

// What can be put on a track, asked from the engine every time (the catalogue
// changes when an agent or the human rescans). plugin.list is the source; when it
// is not available the PluginService is asked directly.
class PluginCatalog {
 public:
  PluginCatalog(const UiContext& context, CommandRunner& runner);

  std::vector<PluginEntry> plugins(const juce::String& kind, const juce::String& query = {}) const;
  std::vector<InstrumentPreset> instrumentPresets(const juce::String& query = {}) const;

  // Adds "Built-in" entries and one submenu per vendor. `choose` gets the plugin id.
  void addPluginsToMenu(juce::PopupMenu& menu, const juce::String& kind,
                        const std::function<void(const std::string&)>& choose) const;

 private:
  UiContext context_;
  CommandRunner& runner_;
};

}  // namespace maxdaw::ui
