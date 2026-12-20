#include <algorithm>

#include "core/commands/CommandRegistry.h"
#include "core/commands/Schema.h"
#include "engine/Engine.h"
#include "engine/plugins/PluginHost.h"

// fx.*: the effect chains of tracks and of the master. The chain is project data
// (undoable); the plugin instances follow it through PluginHost::sync.

namespace maxdaw {

namespace {

// The chain a slot lives in, or nullptr when the slot is a track's instrument.
std::vector<PluginSlot>* chainOf(Project& project, const SlotRef& ref) {
  if (ref.isInstrument) return nullptr;
  return ref.track != nullptr ? &ref.track->fx : &project.master.fx;
}

int indexIn(const std::vector<PluginSlot>& chain, const std::string& slotId) {
  for (std::size_t i = 0; i < chain.size(); ++i)
    if (chain[i].id == slotId) return static_cast<int>(i);
  return -1;
}

json chainIds(const std::vector<PluginSlot>& chain) {
  json ids = json::array();
  for (const auto& slot : chain) ids.push_back(slot.id);
  return ids;
}

}  // namespace

void registerFxCommands(CommandRegistry& registry, Engine& engine) {
  if (engine.plugins() == nullptr) return;
  PluginHost& host = pluginHost(engine);

  {
    CommandSpec spec;
    spec.name = "fx.add";
    spec.summary = "Insert an effect plugin on a track or on the master";
    spec.details =
        "The plugin is loaded before the edit is committed: one that cannot be loaded fails the command and "
        "changes nothing. Audio flows through the chain in order; index 0 is first.";
    spec.params = schema::object({
        schema::str("track", "Track id, or 'master'").required(),
        schema::str("plugin", "Plugin id from plugin.list, e.g. builtin:reverb or \"vst3:Solid EQ\"").required(),
        schema::integer("index", "Position in the chain (default: at the end)").min(0),
        schema::boolean("bypass", "Insert it bypassed").def(false),
    });
    spec.mutates = true;
    spec.examples = {"maxdaw fx.add --track t1 --plugin builtin:reverb", "maxdaw fx.add --track master --plugin builtin:limiter"};
    registry.add(std::move(spec), [&host](CommandContext& context, const json& params) {
      Project& project = context.edit();
      const std::string owner = params.at("track").get<std::string>();
      std::vector<PluginSlot>& chain = owner == kMasterId ? project.master.fx : project.requireTrack(owner).fx;
      const PluginInfo info = host.requirePlugin(params.at("plugin").get<std::string>());

      PluginSlot slot;
      slot.id = project.allocId(idPrefix::pluginSlot);
      slot.plugin = info.id;
      slot.bypass = params.at("bypass").get<bool>();
      host.preload(slot);

      const int count = static_cast<int>(chain.size());
      const int index = std::clamp(params.value("index", count), 0, count);
      chain.insert(chain.begin() + index, slot);
      json result = {{"slot", slot.id}, {"track", owner}, {"plugin", info.id}, {"index", index}};
      if (info.instrument) result["note"] = info.id + " is an instrument; in an effect chain it only processes what it is fed";
      return result;
    });
  }
  {
    CommandSpec spec;
    spec.name = "fx.remove";
    spec.summary = "Remove an effect from its chain (undo brings it back with its settings)";
    spec.params = schema::object({schema::str("slot", "Effect slot id, e.g. p4").required()});
    spec.mutates = true;
    spec.examples = {"maxdaw fx.remove --slot p4"};
    registry.add(std::move(spec), [](CommandContext& context, const json& params) {
      Project& project = context.edit();
      const std::string slotId = params.at("slot").get<std::string>();
      const SlotRef ref = project.requireSlot(slotId);
      std::vector<PluginSlot>* chain = chainOf(project, ref);
      if (chain == nullptr)
        throw CommandError(errc::invalid, "Slot " + slotId + " is the instrument of track " + ref.track->id + ", not an effect",
                           "Remove it with track.setInstrument --track " + ref.track->id + " --none.");
      const std::string owner = ref.track != nullptr ? ref.track->id : std::string(kMasterId);
      chain->erase(chain->begin() + indexIn(*chain, slotId));
      return json{{"removed", slotId}, {"track", owner}, {"chain", chainIds(*chain)}};
    });
  }
  {
    CommandSpec spec;
    spec.name = "fx.move";
    spec.summary = "Move an effect to another position in its chain";
    spec.params = schema::object({
        schema::str("slot", "Effect slot id").required(),
        schema::integer("index", "New position in the chain (0 = first)").min(0).required(),
    });
    spec.mutates = true;
    spec.examples = {"maxdaw fx.move --slot p4 --index 0"};
    registry.add(std::move(spec), [](CommandContext& context, const json& params) {
      Project& project = context.edit();
      const std::string slotId = params.at("slot").get<std::string>();
      const SlotRef ref = project.requireSlot(slotId);
      std::vector<PluginSlot>* chain = chainOf(project, ref);
      if (chain == nullptr)
        throw CommandError(errc::invalid, "Slot " + slotId + " is an instrument; only effects have a position in a chain");
      const int from = indexIn(*chain, slotId);
      const int to = std::clamp(params.at("index").get<int>(), 0, static_cast<int>(chain->size()) - 1);
      PluginSlot moving = std::move((*chain)[static_cast<std::size_t>(from)]);
      chain->erase(chain->begin() + from);
      chain->insert(chain->begin() + to, std::move(moving));
      return json{{"slot", slotId}, {"index", to}, {"chain", chainIds(*chain)}};
    });
  }
  {
    CommandSpec spec;
    spec.name = "fx.set";
    spec.summary = "Bypass or re-enable a plugin slot (effect or instrument)";
    spec.params = schema::object({
        schema::str("slot", "Plugin slot id").required(),
        schema::boolean("bypass", "true = audio passes through unprocessed").required(),
    });
    spec.mutates = true;
    spec.examples = {"maxdaw fx.set --slot p4 --bypass", "maxdaw fx.set --slot p4 --no-bypass"};
    registry.add(std::move(spec), [](CommandContext& context, const json& params) {
      Project& project = context.edit();
      const std::string slotId = params.at("slot").get<std::string>();
      const SlotRef ref = project.requireSlot(slotId);
      ref.slot->bypass = params.at("bypass").get<bool>();
      return json{{"slot", slotId}, {"bypass", ref.slot->bypass}};
    });
  }
}

}  // namespace maxdaw
