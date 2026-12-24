#include "ui/util/PluginRoutes.h"

#include <algorithm>

#include "ui/util/UiText.h"

namespace maxdaw::ui {

namespace {

// More unrouted outputs than this are routed one by one: a sampler may have 64.
constexpr int kMaxOutputsAtOnce = 16;

juce::String trackLabel(const Project& project, const std::string& id) {
  const Track* track = project.findTrack(id);
  return track != nullptr ? toJuce(track->name) : toJuce(id);
}

}  // namespace

juce::String incomingOutputsText(const Project& project, const std::string& trackId) {
  juce::StringArray sources;
  for (const auto& track : project.tracks) {
    if (!track.instrument) continue;
    juce::StringArray numbers;
    for (const auto& route : track.instrument->outputs)
      if (route.to == trackId) numbers.add(juce::String(route.output));
    if (!numbers.isEmpty()) sources.add(toJuce(track.name) + " out " + numbers.joinIntoString(", "));
  }
  return sources.joinIntoString("; ");
}

bool playsInto(const Project& project, const std::string& from, const std::string& to) {
  const Track* track = project.findTrack(from);
  if (track == nullptr || !track->instrument) return false;
  const auto& routes = track->instrument->outputs;
  return std::any_of(routes.begin(), routes.end(), [&](const OutputRoute& route) { return route.to == to; });
}

juce::String sidechainSourceName(const Project& project, const PluginSlot& slot) {
  return slot.sidechain.empty() ? juce::String() : trackLabel(project, slot.sidechain);
}

json queryBuses(Shell& shell, const std::string& slotId) {
  return shell.runner.query("plugin.buses", json{{"slot", slotId}}).value_or(json());
}

bool offersSidechain(Shell& shell, const PluginSlot& slot) {
  if (!slot.sidechain.empty()) return true;
  const json buses = queryBuses(shell, slot.id);
  return buses.is_object() && buses.contains("sidechain") && buses["sidechain"].is_object();
}

void addSidechainItems(Shell& shell, juce::PopupMenu& menu, const std::string& slotId) {
  const Project& project = shell.project();
  const auto ref = project.findSlot(slotId);
  if (!ref) return;
  Shell* s = &shell;
  const std::string current = ref.slot->sidechain;
  menu.addItem("None", true, current.empty(), [s, slotId, current] {
    if (!current.empty()) s->runner.run("fx.setSidechain", json{{"slot", slotId}, {"none", true}});
  });
  menu.addSeparator();
  for (const auto& track : project.tracks) {
    if (ref.track != nullptr && track.id == ref.track->id) continue;
    const std::string from = track.id;
    menu.addItem(toJuce(track.name), true, from == current,
                 [s, slotId, from] { s->runner.run("fx.setSidechain", json{{"slot", slotId}, {"from", from}}); });
  }
}

void addOutputItems(Shell& shell, juce::PopupMenu& menu, const std::string& slotId, int output) {
  const Project& project = shell.project();
  const auto ref = project.findSlot(slotId);
  if (!ref || ref.track == nullptr) return;
  Shell* s = &shell;
  std::string current;
  for (const auto& route : ref.slot->outputs)
    if (route.output == output) current = route.to;
  const auto routeTo = [s, slotId, output](const std::string& to) {
    s->runner.run("plugin.setOutput", json{{"slot", slotId}, {"output", output}, {"to", to}});
  };
  menu.addItem("Not routed", true, current.empty(), [s, slotId, output, current] {
    if (!current.empty()) s->runner.run("plugin.setOutput", json{{"slot", slotId}, {"output", output}, {"none", true}});
  });
  menu.addItem("New track", [routeTo] { routeTo("new"); });
  menu.addSeparator();
  for (const auto& track : project.tracks) {
    if (track.id == ref.track->id) continue;
    const std::string to = track.id;
    menu.addItem(toJuce(track.name), true, to == current, [routeTo, to] { routeTo(to); });
  }
}

void addBusesSubMenu(Shell& shell, juce::PopupMenu& menu, const std::string& slotId) {
  const Project& project = shell.project();
  const auto ref = project.findSlot(slotId);
  if (!ref) return;
  if (!ref.isInstrument) {
    if (!offersSidechain(shell, *ref.slot)) return;
    juce::PopupMenu sources;
    addSidechainItems(shell, sources, slotId);
    const juce::String source = sidechainSourceName(project, *ref.slot);
    menu.addSubMenu(source.isEmpty() ? juce::String("Sidechain from") : "Sidechain from: " + source, sources);
    return;
  }

  const json buses = queryBuses(shell, slotId);
  const json outputs = buses.is_object() ? arrayIn(buses, {"outputs"}) : json::array();
  if (outputs.size() < 2) return;
  juce::PopupMenu list;
  json separate = json::array();
  for (const auto& row : outputs) {
    const int output = static_cast<int>(numberOf(row, "output"));
    if (output < 2) continue;
    const std::string to = toStd(textOf(row, "to"));
    if (to.empty()) separate.push_back({{"cmd", "plugin.setOutput"}, {"params", {{"slot", slotId}, {"output", output}, {"to", "new"}}}});
    juce::PopupMenu choices;
    addOutputItems(shell, choices, slotId, output);
    juce::String text = juce::String(output) + "  " + textOf(row, "name");
    if (!to.empty()) text += juce::String::fromUTF8("  \xe2\x86\x92 ") + trackLabel(project, to);
    list.addSubMenu(text, choices, true, nullptr, !to.empty());
  }
  if (!separate.empty() && separate.size() <= kMaxOutputsAtOnce) {
    Shell* s = &shell;
    list.addSeparator();
    list.addItem("Route the rest to new tracks",
                 [s, separate] { s->runner.runBatch(separate, "separate instrument outputs"); });
  }
  menu.addSubMenu("Outputs", list);
}

}  // namespace maxdaw::ui
