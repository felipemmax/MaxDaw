#include <string>

#include "core/commands/CommandRegistry.h"
#include "core/commands/Schema.h"
#include "engine/Engine.h"
#include "engine/plugins/PluginHost.h"

// track.setInstrument and the instrument library (instrument.*).
//
// The library is how an agent chooses a sound in a sample player: a human (or an
// agent looking at plugin.screenshot) loads the sound in the plugin's editor once,
// instrument.save stores the plugin state with a description, and from then on
// track.setInstrument --instrument <name> recreates it on any track.

namespace maxdaw {

namespace {

json trackSetInstrument(PluginHost& host, CommandContext& context, const json& params) {
  Project& project = context.edit();
  Track& track = project.requireTrack(params.at("track").get<std::string>());
  const bool none = params.value("none", false);
  const int given = (params.contains("plugin") ? 1 : 0) + (params.contains("instrument") ? 1 : 0) + (none ? 1 : 0);
  if (given != 1)
    throw CommandError(errc::invalid, "track.setInstrument needs exactly one of plugin, instrument and none",
                       "plugin: an id from plugin.list; instrument: a name from instrument.list; none: remove the instrument.");

  json result = {{"track", track.id}};
  if (track.instrument) result["replaced"] = track.instrument->id;
  // Extra outputs belong to the plugin: another sound of the same one keeps them.
  const auto dropOutputs = [&] {
    if (!track.instrument || track.instrument->outputs.empty()) return;
    json dropped = json::array();
    for (const auto& route : track.instrument->outputs) dropped.push_back({{"output", route.output}, {"to", route.to}});
    result["removedOutputs"] = std::move(dropped);
  };
  if (none) {
    if (!track.instrument) throw CommandError(errc::state, "Track " + track.id + " has no instrument");
    dropOutputs();
    track.instrument.reset();
    result["slot"] = nullptr;
    return result;
  }

  PluginSlot slot;
  std::vector<std::uint8_t> state;
  bool hasState = false;
  PluginInfo info;
  if (const auto name = params.find("instrument"); name != params.end()) {
    const InstrumentPreset preset = host.instruments().load(name->get<std::string>());
    const std::string plugin = preset.meta.value("plugin", std::string());
    try {
      info = host.requirePlugin(plugin);
    } catch (const CommandError& e) {
      throw CommandError(errc::plugin, "Instrument '" + preset.meta.value("name", std::string()) + "' needs " + plugin +
                                           ", which is not available on this machine",
                         e.hint);
    }
    slot.preset = preset.meta.value("name", std::string());
    state = preset.state;
    hasState = !state.empty();
  } else {
    info = host.requirePlugin(params.at("plugin").get<std::string>());
    if (!info.instrument)
      throw CommandError(errc::invalid, info.id + " is an effect, not an instrument",
                         "Add it to the track's effect chain with fx.add, or pick one from plugin.list --kind instrument.");
  }
  slot.id = project.allocId(idPrefix::pluginSlot);
  slot.plugin = info.id;
  // Loaded now, so a plugin that cannot start fails this command and nothing changes.
  host.preload(slot, hasState ? &state : nullptr);
  if (track.instrument && track.instrument->plugin == slot.plugin)
    slot.outputs = track.instrument->outputs;
  else
    dropOutputs();
  track.instrument = slot;

  result["slot"] = slot.id;
  result["plugin"] = info.id;
  if (!slot.preset.empty()) result["instrument"] = slot.preset;
  return result;
}

json instrumentSave(PluginHost& host, CommandContext& context, const json& params) {
  const std::string slotId = params.at("slot").get<std::string>();
  const ConstSlotRef ref = context.project().requireSlot(slotId);
  const PluginInfo info = host.requirePlugin(ref.slot->plugin);
  const std::vector<std::uint8_t> state = host.stateOf(slotId);

  json meta = {{"name", params.at("name").get<std::string>()}, {"plugin", info.id}};
  for (const char* key : {"category", "tags", "description", "range", "articulations", "drumMap", "notes", "settleSec"})
    if (const auto it = params.find(key); it != params.end()) meta[key] = *it;
  json stored = host.instruments().save(std::move(meta), state, params.at("overwrite").get<bool>());
  return json{{"saved", stored.at("name")}, {"plugin", info.id}, {"stateBytes", state.size()}};
}

}  // namespace

void registerInstrumentCommands(CommandRegistry& registry, Engine& engine) {
  if (engine.plugins() == nullptr) return;
  PluginHost& host = pluginHost(engine);

  {
    CommandSpec spec;
    spec.name = "track.setInstrument";
    spec.summary = "Give a track an instrument: a plugin, a library instrument, or none";
    spec.details =
        "plugin: an instrument id from plugin.list (builtin:synth, \"vst3:Kontakt 8\"), loaded in its default state. "
        "instrument: a name from instrument.list, i.e. a plugin together with a saved sound; this is how a specific "
        "sample library or patch is selected. none: remove the instrument. The previous instrument is replaced; undo "
        "restores it with its settings.\n"
        "Orchestral sample libraries (BBC Symphony Orchestra, most Spitfire and many Kontakt libraries) take the "
        "loudness of sustained notes from CC1 (mod wheel) and CC11 (expression), which start at 0: notes without them "
        "can be silent. Write them with clip.cc, e.g. --events '[[0,1,100],[0,11,127]]'.\n"
        "Sample players load one patch (an instrument and articulation) and play only its range: BBC Symphony "
        "Orchestra starts with a default patch and lists no programs, so plugin.presets cannot change it. Pick the "
        "patch in the plugin's editor (plugin.showEditor; plugin.screenshot shows which one is loaded) and save it "
        "with instrument.save so later tracks can load it by name. Notes outside the patch's range are not played: "
        "render and analyze warn about notes that made no sound, with their pitches and first bar.";
    spec.params = schema::object({
        schema::str("track", "Track id, e.g. t1").required(),
        schema::str("plugin", "Plugin id (or bare name) of an instrument"),
        schema::str("instrument", "Name of a library instrument (instrument.list)"),
        schema::boolean("none", "Remove the track's instrument"),
    });
    spec.mutates = true;
    spec.examples = {"maxdaw track.setInstrument --track t1 --instrument \"Warm Pad\"",
                     "maxdaw track.setInstrument --track t2 --plugin \"vst3:Kontakt 8\"",
                     "maxdaw track.setInstrument --track t2 --none"};
    registry.add(std::move(spec),
                 [&host](CommandContext& context, const json& params) { return trackSetInstrument(host, context, params); });
  }
  {
    CommandSpec spec;
    spec.name = "instrument.list";
    spec.summary = "Library instruments: name, plugin, tags, description, range";
    spec.details =
        "Ready-to-play sounds for track.setInstrument --instrument. Built-in synth programs and drum kits are always "
        "there; sounds of third-party plugins appear once saved with instrument.save.";
    spec.params = schema::object({
        schema::str("query", "Words that must appear in the name, plugin, category, tags or description"),
        schema::str("tag", "Only instruments with this tag or category, e.g. bass, drums, strings"),
    });
    spec.examples = {"maxdaw instrument.list", "maxdaw instrument.list --tag bass", "maxdaw instrument.list --query \"legato violin\""};
    registry.add(std::move(spec), [&host](CommandContext&, const json& params) {
      return json{{"instruments", host.instruments().list(params.value("query", std::string()), params.value("tag", std::string()))}};
    });
  }
  {
    CommandSpec spec;
    spec.name = "instrument.get";
    spec.summary = "Everything the library knows about one instrument";
    spec.details = "Includes articulations/keyswitches, the drum map and usage notes when the entry has them.";
    spec.params = schema::object({schema::str("name", "Instrument name (case-insensitive)").required()});
    spec.examples = {"maxdaw instrument.get --name \"Standard Kit\""};
    registry.add(std::move(spec),
                 [&host](CommandContext&, const json& params) { return host.instruments().get(params.at("name").get<std::string>()); });
  }
  {
    CommandSpec spec;
    spec.name = "instrument.save";
    spec.summary = "Save a slot's plugin and current sound to the library under a name";
    spec.details =
        "Captures the plugin id and its complete state (for a sample player: the loaded library and patch). Describe "
        "the sound for whoever chooses it later: what it is, how it is played, its range, keyswitches, the drum map. "
        "Example articulations: [{\"name\":\"Legato\",\"keyswitch\":\"C0\"},{\"name\":\"Staccato\",\"keyswitch\":\"D0\"}]; "
        "drumMap: {\"36\":\"Kick\",\"38\":\"Snare\"}; range: {\"low\":\"E1\",\"high\":\"G4\"}.\n"
        "Sample players (Kontakt, Komplete Kontrol, BBC Symphony Orchestra) cannot be told through the plugin API to load "
        "a library or patch, so a sound is set up once by hand: (1) track.setInstrument --track t1 --plugin \"vst3:Kontakt 8\"; "
        "(2) plugin.showEditor --slot <slot> and load the library/patch in the plugin's window (plugin.screenshot shows "
        "an agent what it displays); (3) instrument.save --slot <slot> --name ... with a description; (4) from then on "
        "track.setInstrument --instrument <name> recreates exactly that sound on any track (the plugin reloads its "
        "samples, which can take a few seconds). Saving the project keeps each slot's sound as well.";
    spec.params = schema::object({
        schema::str("slot", "Plugin slot whose sound to save").required(),
        schema::str("name", "Library name, e.g. \"Studio Drummer - Session Kit\"").required().nonEmpty(),
        schema::str("category", "One word: drums, bass, keys, strings, brass, woodwinds, guitar, synth, vocal, fx, ..."),
        schema::array("tags", "Search tags, e.g. [\"piano\",\"upright\",\"soft\"]").items({{"type", "string"}}),
        schema::str("description", "What it sounds like and what it suits, in a sentence or two"),
        schema::object("range", "Playable range, {\"low\": \"E1\", \"high\": \"C6\"} (note names or MIDI numbers)"),
        schema::array("articulations", "Keyswitches and articulations: [{\"name\", \"keyswitch\"?, \"cc\"?, \"notes\"?}]")
            .items({{"type", "object"}}),
        schema::object("drumMap", "For kits: MIDI note number -> piece, {\"36\": \"Kick\"}"),
        schema::str("notes", "Anything else a player must know (CC assignments, velocity layers, tempo-synced loops)"),
        schema::num("settleSec",
                    "Seconds a freshly loaded instance needs before it plays every note (sample streaming); an offline "
                    "render waits until the slot has been loaded this long. Default: 12 for third-party instruments")
            .min(0)
            .max(60),
        schema::boolean("overwrite", "Replace an existing entry of the same name").def(false),
    });
    spec.examples = {"maxdaw instrument.save --slot p1 --name \"Phoenix Rhodes\" --category keys --tags '[\"rhodes\",\"electric piano\"]'"};
    registry.add(std::move(spec),
                 [&host](CommandContext& context, const json& params) { return instrumentSave(host, context, params); });
  }
  {
    CommandSpec spec;
    spec.name = "instrument.remove";
    spec.summary = "Delete an instrument from the library (tracks already using it keep their sound)";
    spec.params = schema::object({schema::str("name", "Instrument name").required()});
    spec.examples = {"maxdaw instrument.remove --name \"Phoenix Rhodes\""};
    registry.add(std::move(spec), [&host](CommandContext&, const json& params) {
      const std::string name = params.at("name").get<std::string>();
      host.instruments().remove(name);
      return json{{"removed", name}};
    });
  }
}

}  // namespace maxdaw
