#include <algorithm>
#include <string>

#include "core/commands/CommandRegistry.h"
#include "core/commands/Schema.h"
#include "core/model/Validation.h"
#include "core/util/Text.h"
#include "engine/Engine.h"
#include "engine/plugins/PluginBuses.h"
#include "engine/plugins/PluginHost.h"

// Audio between tracks that goes through a plugin's own buses: the sidechain input of an
// effect (fx.setSidechain) and the extra outputs of an instrument (plugin.setOutput).
// The routes are project data; ProcessorPreparer opens the buses they need before the
// next graph is compiled.

namespace maxdaw {

namespace {

// The processor in a slot as the graph runs it. Throws like PluginHost::requireProcessor.
const juce::AudioProcessor& processorOf(const PluginHost& host, const std::string& slotId) {
  host.requireProcessor(slotId);
  return *host.processorFor(slotId);
}

std::string ownerOf(const Track* track) { return track != nullptr ? track->id : std::string(kMasterId); }

// A route that closes a loop would feed a track its own output.
void requireAcyclic(const Project& project, const std::string& from, const std::string& to) {
  if (routingOrder(project)) return;
  throw CommandError(errc::invalid, "Audio from " + from + " into " + to + " would create a feedback loop",
                     to + " already feeds " + from + " (output, send, sidechain or plugin output); pick another track.");
}

json setSidechain(PluginHost& host, CommandContext& context, const json& params) {
  Project& project = context.edit();
  const std::string slotId = params.at("slot").get<std::string>();
  const bool none = params.value("none", false);
  if (none == params.contains("from"))
    throw CommandError(errc::invalid, "fx.setSidechain needs exactly one of from and none",
                       "from: the track that drives the effect; none: disconnect it.");
  const SlotRef ref = project.requireSlot(slotId);
  if (ref.isInstrument)
    throw CommandError(errc::invalid, "Slot " + slotId + " is an instrument; a sidechain drives an effect");
  const std::string owner = ownerOf(ref.track);
  if (none) {
    ref.slot->sidechain.clear();
    return json{{"slot", slotId}, {"track", owner}, {"sidechain", nullptr}};
  }

  const std::string from = params.at("from").get<std::string>();
  project.requireTrack(from);
  if (from == owner)
    throw CommandError(errc::invalid, "Slot " + slotId + " is on track " + from + " already; a sidechain comes from another track");
  if (!hasSidechainInput(processorOf(host, slotId)))
    throw CommandError(errc::invalid, ref.slot->plugin + " has no sidechain input",
                       "builtin:compressor has one, as do most third-party compressors and gates (VST3 rather than VST2).");
  ref.slot->sidechain = from;
  requireAcyclic(project, from, owner);
  return json{{"slot", slotId}, {"track", owner}, {"sidechain", from}};
}

// "Drums Kick": the track an output gets when it is routed to a new one.
Track newTrackFor(Project& project, const Track& source, const PluginOutput& output) {
  Track track;
  track.id = project.allocId(idPrefix::track);
  track.name = source.name + " " + (output.name.empty() ? std::to_string(output.number) : output.name);
  track.color = source.color.empty() ? defaultTrackColor(project.tracks.size()) : source.color;
  track.output = source.output;
  return track;
}

// Below the instrument's track and the tracks its other outputs already play into.
int indexForNewTrack(const Project& project, const Track& source) {
  int index = project.trackIndex(source.id) + 1;
  const auto isFed = [&](const std::string& id) {
    return std::any_of(source.instrument->outputs.begin(), source.instrument->outputs.end(),
                       [&](const OutputRoute& route) { return route.to == id; });
  };
  while (index < static_cast<int>(project.tracks.size()) && isFed(project.tracks[static_cast<std::size_t>(index)].id)) ++index;
  return index;
}

json setOutput(PluginHost& host, CommandContext& context, const json& params) {
  Project& project = context.edit();
  const std::string slotId = params.at("slot").get<std::string>();
  const int number = params.at("output").get<int>();
  const bool none = params.value("none", false);
  if (none == params.contains("to"))
    throw CommandError(errc::invalid, "plugin.setOutput needs exactly one of to and none",
                       "to: a track id, or 'new' for a new track; none: stop routing the output.");
  const SlotRef ref = project.requireSlot(slotId);
  if (!ref.isInstrument)
    throw CommandError(errc::invalid, "Slot " + slotId + " is an effect; extra outputs belong to instruments");
  auto& routes = ref.slot->outputs;
  const auto existing = std::find_if(routes.begin(), routes.end(), [&](const OutputRoute& route) { return route.output == number; });
  json result = {{"slot", slotId}, {"output", number}};
  if (none) {
    if (existing == routes.end())
      throw CommandError(errc::state, "Output " + std::to_string(number) + " of slot " + slotId + " is not routed",
                         "plugin.buses --slot " + slotId + " lists the outputs and where they go.");
    routes.erase(existing);
    result["to"] = nullptr;
    return result;
  }

  const std::vector<PluginOutput> outputs = pluginOutputs(processorOf(host, slotId));
  const auto output = std::find_if(outputs.begin(), outputs.end(), [&](const PluginOutput& o) { return o.number == number; });
  if (output == outputs.end())
    throw CommandError(errc::invalid, ref.slot->plugin + " has " + std::to_string(outputs.size()) +
                                          (outputs.size() == 1 ? " output" : " outputs") + "; there is no output " + std::to_string(number),
                       outputs.size() == 1 ? "Use one track per sound instead; builtin:drums and many samplers have several outputs."
                                           : "plugin.buses --slot " + slotId + " lists them.");
  result["name"] = output->name;

  std::string to = params.at("to").get<std::string>();
  const std::string sourceId = ref.track->id;
  if (to == "new") {
    Track track = newTrackFor(project, *ref.track, *output);
    const int index = indexForNewTrack(project, *ref.track);
    to = track.id;
    result["created"] = json{{"id", track.id}, {"name", track.name}, {"index", index}};
    project.tracks.insert(project.tracks.begin() + index, std::move(track));  // `ref` is no longer valid
  } else {
    project.requireTrack(to);
    if (to == sourceId)
      throw CommandError(errc::invalid, "Track " + to + " is the instrument's own track; it plays output 1",
                         "Use none=true (--none) to stop routing output " + std::to_string(number) + ", or pick another track.");
  }

  auto& updated = project.requireSlot(slotId).slot->outputs;
  const auto route = std::lower_bound(updated.begin(), updated.end(), number,
                                      [](const OutputRoute& a, int wanted) { return a.output < wanted; });
  if (route != updated.end() && route->output == number)
    route->to = to;
  else
    updated.insert(route, OutputRoute{number, to});
  requireAcyclic(project, sourceId, to);
  result["to"] = to;
  return result;
}

json listBuses(const PluginHost& host, const CommandContext& context, const json& params) {
  const std::string slotId = params.at("slot").get<std::string>();
  const ConstSlotRef ref = context.project().requireSlot(slotId);
  const juce::AudioProcessor& processor = processorOf(host, slotId);
  json result = {{"slot", slotId}, {"plugin", ref.slot->plugin}, {"track", ownerOf(ref.track)}};
  // Something routed to a bus the plugin would not open is worth a look.
  const auto markClosed = [](json& row, const BusSpan& span) {
    if (span.count == 0) row["open"] = false;
  };
  if (!ref.isInstrument) {
    result["sidechain"] = nullptr;
    if (hasSidechainInput(processor)) {
      json row = {{"name", processor.getBus(true, 1)->getName().toStdString()}, {"from", nullptr}};
      if (!ref.slot->sidechain.empty()) {
        row["from"] = ref.slot->sidechain;
        markClosed(row, sidechainSpan(processor));
      }
      result["sidechain"] = std::move(row);
    }
    return result;
  }
  json rows = json::array();
  for (const auto& output : pluginOutputs(processor)) {
    json row = {{"output", output.number}, {"name", output.name}, {"channels", output.channels}, {"to", nullptr}};
    if (output.number == 1) row["to"] = ref.track->id;
    for (const auto& route : ref.slot->outputs) {
      if (route.output != output.number) continue;
      row["to"] = route.to;
      markClosed(row, outputSpan(processor, output.number));
    }
    rows.push_back(std::move(row));
  }
  result["outputs"] = std::move(rows);
  return result;
}

}  // namespace

void registerPluginRoutingCommands(CommandRegistry& registry, Engine& engine) {
  if (engine.plugins() == nullptr) return;
  PluginHost& host = pluginHost(engine);

  {
    CommandSpec spec;
    spec.name = "fx.setSidechain";
    spec.summary = "Drive an effect's sidechain input from another track (ducking)";
    spec.details =
        "The classic use: a compressor on the pad or bass listens to the kick, so every kick pushes the pad down. The "
        "source is taken after its effects and before its fader, pan, mute and solo: a muted 'ghost' kick track still "
        "ducks. Its own sound is not added to the effect's track. builtin:compressor listens to the sidechain as soon "
        "as one is connected; a third-party plugin usually also has a switch for it (External / Side Chain) among its "
        "parameters. plugin.buses shows whether a loaded plugin has a sidechain input.";
    spec.params = schema::object({
        schema::str("slot", "Effect slot id, e.g. p4 (on a track or on the master)").required(),
        schema::str("from", "Id of the track that drives it, e.g. the kick's"),
        schema::boolean("none", "Disconnect the sidechain"),
    });
    spec.mutates = true;
    spec.examples = {"maxdaw fx.setSidechain --slot p4 --from t1", "maxdaw fx.setSidechain --slot p4 --none"};
    registry.add(std::move(spec),
                 [&host](CommandContext& context, const json& params) { return setSidechain(host, context, params); });
  }
  {
    CommandSpec spec;
    spec.name = "plugin.setOutput";
    spec.summary = "Send an extra output of an instrument to its own track";
    spec.details =
        "Lets one instrument be mixed as several tracks: the kick, snare and hats of a drum kit, or the parts of a "
        "multitimbral sampler. The output arrives on the track like a bus input, before the track's effects, and no "
        "longer passes the instrument's own track (its fader, effects and mute do not touch it). 'new' creates the "
        "track below the instrument's, named after the output. builtin:drums has an output per group of pieces; what "
        "is routed leaves its main output. In a third-party sampler, assign the sounds to its outputs in the plugin "
        "itself (plugin.showEditor).";
    spec.params = schema::object({
        schema::str("slot", "Instrument slot id, e.g. p1").required(),
        schema::integer("output", "Output number from plugin.buses (1 is the main output)").min(2).max(limits::maxPluginOutputs).required(),
        schema::str("to", "Track id, or 'new' to create a track for it"),
        schema::boolean("none", "Stop routing this output"),
    });
    spec.mutates = true;
    spec.examples = {"maxdaw plugin.setOutput --slot p1 --output 2 --to new", "maxdaw plugin.setOutput --slot p1 --output 3 --to t5",
                     "maxdaw plugin.setOutput --slot p1 --output 2 --none"};
    registry.add(std::move(spec),
                 [&host](CommandContext& context, const json& params) { return setOutput(host, context, params); });
  }
  {
    CommandSpec spec;
    spec.name = "plugin.buses";
    spec.summary = "A plugin's sidechain input or outputs, and the tracks they are routed to";
    spec.details =
        "Effect: sidechain {name, from}, or null when the plugin has none. Instrument: outputs [{output, name, channels, "
        "to}], where to is the track it plays into (null: not routed, so not heard). open: false marks a routed bus "
        "the plugin refused to open.";
    spec.params = schema::object({schema::str("slot", "Plugin slot id, e.g. p3 (see plugin.slots)").required()});
    spec.examples = {"maxdaw plugin.buses --slot p1"};
    registry.add(std::move(spec),
                 [&host](CommandContext& context, const json& params) { return listBuses(host, context, params); });
  }
}

}  // namespace maxdaw
