#include "ui/util/Shell.h"

#include "ui/Theme.h"
#include "ui/comments/CommentModel.h"
#include "ui/util/PluginRoutes.h"
#include "ui/util/UiText.h"

namespace maxdaw::ui::actions {

void seek(Shell& shell, double beat) {
  beat = std::max(0.0, beat);
  shell.state.fallbackCursor = beat;
  if (shell.runner.has("transport.seek")) {
    shell.runner.query("transport.seek", json{{"beat", beat}});
  } else if (TransportService* transport = shell.context.engine.transport()) {
    try {
      transport->setPositionBeats(beat);
    } catch (const std::exception&) {
      // The cursor stays where the UI put it.
    }
  }
  shell.monitor.refreshNow();
}

void openEditor(Shell& shell, const std::string& slotId) { shell.runner.run("plugin.showEditor", json{{"slot", slotId}}); }

void setInstrument(Shell& shell, const std::string& trackId, const std::string& pluginId) {
  shell.runner.run("track.setInstrument", json{{"track", trackId}, {"plugin", pluginId}});
}

void setInstrumentPreset(Shell& shell, const std::string& trackId, const std::string& presetName) {
  shell.runner.run("track.setInstrument", json{{"track", trackId}, {"instrument", presetName}});
}

void clearInstrument(Shell& shell, const std::string& trackId) {
  shell.runner.run("track.setInstrument", json{{"track", trackId}, {"none", true}});
}

void addFx(Shell& shell, const std::string& owner, const std::string& pluginId) {
  shell.runner.run("fx.add", json{{"track", owner}, {"plugin", pluginId}});
}

void showInstrumentMenu(Shell& shell, const std::string& trackId, juce::Component* target) {
  const Track* track = shell.project().findTrack(trackId);
  if (track == nullptr) return;
  Shell* s = &shell;
  juce::PopupMenu menu;
  if (track->instrument) {
    const std::string slotId = track->instrument->id;
    menu.addItem("Open editor", [s, slotId] { openEditor(*s, slotId); });
    menu.addItem("Save to instrument library...", [s, slotId] {
      if (s->saveInstrumentAs) s->saveInstrumentAs(slotId);
    });
    addBusesSubMenu(shell, menu, slotId);
    menu.addItem("Remove instrument", [s, trackId] { clearInstrument(*s, trackId); });
    CommentDraft draft;
    draft.anchor.track = trackId;
    draft.anchor.slot = slotId;
    menu.addItem("Comment on this instrument...", [s, draft] { newComment(*s, draft); });
    menu.addSeparator();
  }

  const auto presets = shell.catalog.instrumentPresets();
  if (!presets.empty()) {
    juce::PopupMenu library;
    for (const auto& preset : presets) {
      const std::string name = preset.name;
      juce::String text = toJuce(name);
      if (preset.tags.isNotEmpty()) text += "   [" + preset.tags + "]";
      library.addItem(text, [s, trackId, name] { setInstrumentPreset(*s, trackId, name); });
    }
    menu.addSubMenu("Instrument library", library);
  }
  shell.catalog.addPluginsToMenu(menu, "instrument", [s, trackId](const std::string& id) { setInstrument(*s, trackId, id); });
  menu.addSeparator();
  menu.addItem("Plugin browser...", [s, trackId] {
    if (s->browsePlugins) s->browsePlugins(trackId);
  });
  menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(target));
}

void showAddFxMenu(Shell& shell, const std::string& owner, juce::Component* target) {
  Shell* s = &shell;
  juce::PopupMenu menu;
  shell.catalog.addPluginsToMenu(menu, "effect", [s, owner](const std::string& id) { addFx(*s, owner, id); });
  menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(target));
}

void showColourMenu(Shell& shell, const std::string& trackId, juce::Component* target) {
  Shell* s = &shell;
  juce::PopupMenu menu;
  menu.addSectionHeader("Track colour");
  for (std::size_t i = 0; i < 12; ++i) {
    const std::string hex = defaultTrackColor(i);
    juce::PopupMenu::Item item;
    item.itemID = static_cast<int>(i) + 1;
    item.text = toJuce(hex);
    item.colour = theme::trackColour(toJuce(hex));
    item.action = [s, trackId, hex] { s->runner.run("track.set", json{{"id", trackId}, {"color", hex}}); };
    menu.addItem(item);
  }
  menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(target));
}

}  // namespace maxdaw::ui::actions
