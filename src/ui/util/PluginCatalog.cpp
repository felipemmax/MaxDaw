#include "ui/util/PluginCatalog.h"

#include <algorithm>
#include <map>

#include "ui/util/UiText.h"

namespace maxdaw::ui {

namespace {

juce::String formatOf(const std::string& id) {
  const auto colon = id.find(':');
  return colon == std::string::npos ? juce::String() : toJuce(id.substr(0, colon));
}

PluginEntry entryFromJson(const json& item) {
  PluginEntry entry;
  if (item.is_string()) {
    entry.id = item.get<std::string>();
  } else if (item.is_object()) {
    const auto id = item.find("id");
    if (id != item.end() && id->is_string()) entry.id = id->get<std::string>();
    entry.name = textOf(item, "name");
    entry.vendor = textOf(item, "vendor");
    entry.kind = textOf(item, "kind");
    entry.format = textOf(item, "format");
  }
  if (entry.format.isEmpty()) entry.format = formatOf(entry.id);
  if (entry.name.isEmpty()) {
    const auto colon = entry.id.find(':');
    entry.name = toJuce(colon == std::string::npos ? entry.id : entry.id.substr(colon + 1));
  }
  return entry;
}

juce::String tagsText(const json& item) {
  const auto it = item.find("tags");
  if (it == item.end()) return {};
  if (it->is_string()) return toJuce(it->get<std::string>());
  juce::StringArray tags;
  if (it->is_array())
    for (const auto& tag : *it)
      if (tag.is_string()) tags.add(toJuce(tag.get<std::string>()));
  return tags.joinIntoString(", ");
}

}  // namespace

PluginCatalog::PluginCatalog(const UiContext& context, CommandRunner& runner) : context_(context), runner_(runner) {}

std::vector<PluginEntry> PluginCatalog::plugins(const juce::String& kind, const juce::String& query) const {
  std::vector<PluginEntry> entries;
  json params = json::object();
  if (kind.isNotEmpty()) params["kind"] = toStd(kind);
  if (query.isNotEmpty()) params["query"] = toStd(query);

  if (const auto result = runner_.query("plugin.list", params)) {
    for (const auto& item : arrayIn(*result, {"plugins", "items"})) {
      PluginEntry entry = entryFromJson(item);
      if (!entry.id.empty()) entries.push_back(std::move(entry));
    }
  } else if (PluginService* service = context_.engine.plugins()) {
    try {
      for (const auto& id : service->knownPluginIds()) {
        json description = json::object();
        try {
          description = service->describePlugin(id);
        } catch (const std::exception&) {
          // Listed but not describable: show it by id.
        }
        if (!description.is_object()) description = json::object();
        description["id"] = id;
        PluginEntry entry = entryFromJson(description);
        if (kind.isNotEmpty() && entry.kind.isNotEmpty() && entry.kind != kind) continue;
        if (query.isNotEmpty() && !entry.name.containsIgnoreCase(query) && !entry.vendor.containsIgnoreCase(query))
          continue;
        entries.push_back(std::move(entry));
      }
    } catch (const std::exception&) {
      entries.clear();
    }
  }
  std::sort(entries.begin(), entries.end(),
            [](const PluginEntry& a, const PluginEntry& b) { return a.name.compareIgnoreCase(b.name) < 0; });
  return entries;
}

std::vector<InstrumentPreset> PluginCatalog::instrumentPresets(const juce::String& query) const {
  std::vector<InstrumentPreset> presets;
  json params = json::object();
  if (query.isNotEmpty()) params["query"] = toStd(query);
  const auto result = runner_.query("instrument.list", params);
  if (!result) return presets;
  for (const auto& item : arrayIn(*result, {"instruments", "presets", "items"})) {
    InstrumentPreset preset;
    if (item.is_string()) {
      preset.name = item.get<std::string>();
    } else if (item.is_object()) {
      preset.name = toStd(textOf(item, "name"));
      preset.plugin = textOf(item, "plugin");
      preset.description = textOf(item, "description");
      preset.tags = tagsText(item);
    }
    if (!preset.name.empty()) presets.push_back(std::move(preset));
  }
  return presets;
}

void PluginCatalog::addPluginsToMenu(juce::PopupMenu& menu, const juce::String& kind,
                                     const std::function<void(const std::string&)>& choose) const {
  const auto entries = plugins(kind);
  std::map<juce::String, juce::PopupMenu> byVendor;
  bool anyBuiltin = false;
  for (const auto& entry : entries) {
    const std::string id = entry.id;
    if (entry.format == "builtin") {
      if (!anyBuiltin) menu.addSectionHeader("Built-in");
      anyBuiltin = true;
      menu.addItem(entry.name, [choose, id] { choose(id); });
    } else {
      const juce::String vendor = entry.vendor.isNotEmpty() ? entry.vendor : juce::String("Other");
      byVendor[vendor].addItem(entry.name + "  (" + entry.format.toUpperCase() + ")", [choose, id] { choose(id); });
    }
  }
  if (!byVendor.empty()) {
    menu.addSectionHeader("Plugins");
    for (auto& [vendor, submenu] : byVendor) menu.addSubMenu(vendor, submenu);
  }
  if (entries.empty()) menu.addItem("(no plugins found - run a plugin scan)", false, false, [] {});
}

}  // namespace maxdaw::ui
