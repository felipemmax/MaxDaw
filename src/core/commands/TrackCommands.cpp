#include <algorithm>
#include <map>

#include "core/commands/CoreCommands.h"
#include "core/commands/Schema.h"
#include "core/model/ProjectJson.h"
#include "core/model/Validation.h"

namespace maxdaw {

namespace {

// Params shared by track.add and track.set. Ranges are enforced by the schema, so
// handlers can assign without re-checking.
schema::Param nameParam() { return schema::str("name", "Display name"); }
schema::Param colorParam() { return schema::str("color", "Colour as #RRGGBB"); }
schema::Param volumeParam() {
  return schema::num("volumeDb", "Fader level in dB").min(limits::minVolumeDb).max(limits::maxVolumeDb);
}
schema::Param panParam() { return schema::num("pan", "-1 = left, 0 = centre, 1 = right").min(-1).max(1); }
schema::Param muteParam() { return schema::boolean("mute", "Silence the track"); }
schema::Param soloParam() { return schema::boolean("solo", "Solo the track"); }
schema::Param armParam() { return schema::boolean("arm", "Arm for MIDI/audio recording"); }
schema::Param outputParam() {
  return schema::str("output", "Where the track's audio goes: 'master' or a track id (bus)");
}

// Applies the optional mix/identity params present in `params`; returns the ones it set.
json applyTrackParams(const Project& project, Track& track, const json& params) {
  json applied = json::object();
  if (const auto it = params.find("name"); it != params.end()) applied["name"] = track.name = it->get<std::string>();
  if (const auto it = params.find("color"); it != params.end()) applied["color"] = track.color = it->get<std::string>();
  if (const auto it = params.find("volumeDb"); it != params.end()) applied["volumeDb"] = track.volumeDb = it->get<double>();
  if (const auto it = params.find("pan"); it != params.end()) applied["pan"] = track.pan = it->get<double>();
  if (const auto it = params.find("mute"); it != params.end()) applied["mute"] = track.mute = it->get<bool>();
  if (const auto it = params.find("solo"); it != params.end()) applied["solo"] = track.solo = it->get<bool>();
  if (const auto it = params.find("arm"); it != params.end()) applied["arm"] = track.arm = it->get<bool>();
  if (const auto it = params.find("output"); it != params.end()) {
    const std::string output = it->get<std::string>();
    if (output != kMasterId) {
      project.requireTrack(output);  // E_NOT_FOUND with the list of valid ids
      if (output == track.id)
        throw CommandError(errc::invalid, "Track " + track.id + " cannot output to itself",
                           "Use 'master' or the id of another track.");
    }
    applied["output"] = track.output = output;
  }
  return applied;
}

// One line of track.list: enough to pick a track, nothing more.
json trackSummary(const Track& track) {
  json j = {{"id", track.id},        {"name", track.name}, {"volumeDb", track.volumeDb}, {"pan", track.pan},
            {"mute", track.mute},    {"solo", track.solo}, {"arm", track.arm},           {"output", track.output},
            {"fx", track.fx.size()}, {"clips", track.clips.size()}};
  j["instrument"] = track.instrument ? json(track.instrument->plugin) : json(nullptr);
  return j;
}

json trackAdd(CommandContext& context, const json& params) {
  Project& project = context.edit();
  Track track;
  track.id = project.allocId(idPrefix::track);
  track.name = "Track " + std::to_string(project.tracks.size() + 1);
  track.color = defaultTrackColor(project.tracks.size());
  applyTrackParams(project, track, params);

  const int count = static_cast<int>(project.tracks.size());
  const int index = std::clamp(params.value("index", count), 0, count);
  const json result = {{"id", track.id}, {"index", index}, {"name", track.name}};
  project.tracks.insert(project.tracks.begin() + index, std::move(track));
  return result;
}

json trackRemove(CommandContext& context, const json& params) {
  Project& project = context.edit();
  const std::string id = params.at("id").get<std::string>();
  const Track& doomed = project.requireTrack(id);
  json result = {{"removed", id}, {"clips", doomed.clips.size()}};

  project.tracks.erase(project.tracks.begin() + project.trackIndex(id));

  // Nothing may keep pointing at a track that is gone: buses fall back to master;
  // sends to it, sidechains from it and plugin outputs into it disappear.
  json rerouted = json::array();
  json droppedSends = json::array();
  json droppedSidechains = json::array();
  json droppedOutputs = json::array();
  const auto dropSidechain = [&](PluginSlot& slot) {
    if (slot.sidechain != id) return;
    slot.sidechain.clear();
    droppedSidechains.push_back(slot.id);
  };
  for (auto& slot : project.master.fx) dropSidechain(slot);
  for (auto& track : project.tracks) {
    if (track.output == id) {
      track.output = kMasterId;
      rerouted.push_back(track.id);
    }
    for (const auto& send : track.sends)
      if (send.to == id) droppedSends.push_back(send.id);
    track.sends.erase(std::remove_if(track.sends.begin(), track.sends.end(),
                                     [&](const Send& send) { return send.to == id; }),
                      track.sends.end());
    for (auto& slot : track.fx) dropSidechain(slot);
    if (!track.instrument) continue;
    auto& routes = track.instrument->outputs;
    for (const auto& route : routes)
      if (route.to == id) droppedOutputs.push_back({{"slot", track.instrument->id}, {"output", route.output}});
    routes.erase(std::remove_if(routes.begin(), routes.end(), [&](const OutputRoute& route) { return route.to == id; }),
                 routes.end());
  }
  if (!rerouted.empty()) result["reroutedToMaster"] = rerouted;
  if (!droppedSends.empty()) result["removedSends"] = droppedSends;
  if (!droppedSidechains.empty()) result["removedSidechains"] = droppedSidechains;
  if (!droppedOutputs.empty()) result["removedOutputs"] = droppedOutputs;
  return result;
}

json trackList(CommandContext& context, const json&) {
  json tracks = json::array();
  for (const auto& track : context.project().tracks) tracks.push_back(trackSummary(track));
  return json{{"tracks", tracks}};
}

// The master bus answers to "master" wherever a track id is read: it has a fader and
// effects, nothing else.
json masterJson(const Project& project) {
  json fx = json::array();
  for (const auto& slot : project.master.fx) fx.push_back(json(slotToJson(slot)));
  return json{{"id", kMasterId}, {"name", "Master"}, {"volumeDb", project.master.volumeDb}, {"fx", fx}};
}

json trackGet(CommandContext& context, const json& params) {
  const std::string id = params.at("id").get<std::string>();
  if (id == kMasterId) return masterJson(context.project());
  const Track& track = context.project().requireTrack(id);
  return json(trackToJson(track, params.value("events", false)));
}

json masterSet(CommandContext& context, const json& params) {
  for (const char* key : {"name", "color", "pan", "mute", "solo", "arm", "output"})
    if (params.contains(key))
      throw CommandError(errc::invalid, std::string("track.set: the master bus has no '") + key + "'",
                         "Only volumeDb applies to master (its effects are fx.*).");
  if (!params.contains("volumeDb"))
    throw CommandError(errc::invalid, "track.set: nothing to change", "Pass volumeDb for the master bus.");
  Project& project = context.edit();
  project.master.volumeDb = params.at("volumeDb").get<double>();
  return json{{"id", kMasterId}, {"volumeDb", project.master.volumeDb}};
}

json trackSet(CommandContext& context, const json& params) {
  if (params.at("id").get<std::string>() == kMasterId) return masterSet(context, params);
  Project& project = context.edit();
  Track& track = project.requireTrack(params.at("id").get<std::string>());
  json applied = applyTrackParams(project, track, params);
  if (applied.empty())
    throw CommandError(errc::invalid, "track.set: nothing to change",
                       "Pass at least one of: name, color, volumeDb, pan, mute, solo, arm, output.");
  applied["id"] = track.id;
  return applied;
}

json trackMove(CommandContext& context, const json& params) {
  Project& project = context.edit();
  const std::string id = params.at("id").get<std::string>();
  project.requireTrack(id);
  const int from = project.trackIndex(id);
  const int to = std::clamp(params.at("index").get<int>(), 0, static_cast<int>(project.tracks.size()) - 1);

  Track moving = std::move(project.tracks[static_cast<std::size_t>(from)]);
  project.tracks.erase(project.tracks.begin() + from);
  project.tracks.insert(project.tracks.begin() + to, std::move(moving));
  return json{{"id", id}, {"index", to}, {"order", project.trackIds()}};
}

json trackDuplicate(CommandContext& context, const json& params) {
  Project& project = context.edit();
  const std::string sourceId = params.at("id").get<std::string>();
  Track copy = project.requireTrack(sourceId);  // deep copy; `project.tracks` may reallocate below

  copy.id = project.allocId(idPrefix::track);
  copy.name = params.value("name", copy.name + " copy");
  // Every id inside the copy must be new. A copied plugin slot keeps pointing at
  // the source's state file until the next save writes its own.
  std::map<std::string, std::string> newSlotId;
  const auto renewSlot = [&](PluginSlot& slot) {
    std::string fresh = project.allocId(idPrefix::pluginSlot);
    newSlotId[slot.id] = fresh;
    slot.id = std::move(fresh);
  };
  if (copy.instrument) renewSlot(*copy.instrument);
  for (auto& slot : copy.fx) renewSlot(slot);
  for (auto& send : copy.sends) send.id = project.allocId(idPrefix::send);
  for (auto& lane : copy.automation) {
    lane.id = project.allocId(idPrefix::automation);
    // "<slotId>:<param>" must follow the slot to its copy, or the lane on the
    // duplicate would keep driving the original track's plugin.
    const auto colon = lane.target.find(':');
    if (colon == std::string::npos) continue;
    if (const auto renamed = newSlotId.find(lane.target.substr(0, colon)); renamed != newSlotId.end())
      lane.target = renamed->second + lane.target.substr(colon);
  }
  json clipIds = json::array();
  for (auto& clip : copy.clips) {
    clip.id = project.allocId(idPrefix::clip);
    clipIds.push_back(clip.id);
  }

  const int index = project.trackIndex(sourceId) + 1;
  const json result = {{"id", copy.id}, {"index", index}, {"name", copy.name}, {"clips", clipIds}};
  project.tracks.insert(project.tracks.begin() + index, std::move(copy));
  return result;
}

}  // namespace

void registerTrackCommands(CommandRegistry& registry) {
  const auto idParam = [] { return schema::str("id", "Track id, e.g. t1").required(); };

  {
    CommandSpec spec;
    spec.name = "track.add";
    spec.summary = "Add a track (any track can hold MIDI and audio clips, or act as a bus)";
    spec.params = schema::object({nameParam(), colorParam(), volumeParam(), panParam(), muteParam(), soloParam(),
                                  armParam(), outputParam(),
                                  schema::integer("index", "Position in the track list (default: at the end)").min(0)});
    spec.mutates = true;
    spec.examples = {"maxdaw track.add --name Piano", "maxdaw track.add --name \"Drum bus\" --volumeDb -3 --index 0"};
    registry.add(std::move(spec), trackAdd);
  }
  {
    CommandSpec spec;
    spec.name = "track.remove";
    spec.summary = "Remove a track with its clips; tracks routed to it fall back to master";
    spec.params = schema::object({idParam()});
    spec.mutates = true;
    spec.examples = {"maxdaw track.remove --id t3"};
    registry.add(std::move(spec), trackRemove);
  }
  {
    CommandSpec spec;
    spec.name = "track.list";
    spec.summary = "List tracks: id, name, instrument, mix settings, clip count";
    spec.params = schema::none();
    spec.examples = {"maxdaw track.list"};
    registry.add(std::move(spec), trackList);
  }
  {
    CommandSpec spec;
    spec.name = "track.get";
    spec.summary = "Everything about one track (clips summarised unless --events)";
    spec.details = "id 'master' gives the master bus: {id, name, volumeDb, fx}.";
    spec.params = schema::object(
        {schema::str("id", "Track id, e.g. t1, or 'master'").required(),
         schema::boolean("events", "Include the notes/cc/bend arrays of MIDI clips").def(false)});
    spec.examples = {"maxdaw track.get --id t1", "maxdaw track.get --track t1 --events", "maxdaw track.get --id master"};
    registry.add(std::move(spec), trackGet);
  }
  {
    CommandSpec spec;
    spec.name = "track.set";
    spec.summary = "Change a track's name, colour, volume, pan, mute/solo/arm or output";
    spec.details =
        "Only the params you pass are changed. The result echoes the new values. id 'master' sets the master "
        "fader (volumeDb only).";
    spec.params = schema::object({schema::str("id", "Track id, e.g. t1, or 'master'").required(), nameParam(),
                                  colorParam(), volumeParam(), panParam(), muteParam(), soloParam(), armParam(),
                                  outputParam()});
    spec.mutates = true;
    spec.examples = {"maxdaw track.set --id t1 --volumeDb -6 --pan 0.2", "maxdaw track.set --track t2 --mute",
                     "maxdaw track.set --id t2 --no-mute --output t5", "maxdaw track.set --id master --volumeDb -2"};
    registry.add(std::move(spec), trackSet);
  }
  {
    CommandSpec spec;
    spec.name = "track.move";
    spec.summary = "Move a track to a new position in the track list";
    spec.params =
        schema::object({idParam(), schema::integer("index", "New 0-based position").required().min(0)});
    spec.mutates = true;
    spec.examples = {"maxdaw track.move --id t3 --index 0"};
    registry.add(std::move(spec), trackMove);
  }
  {
    CommandSpec spec;
    spec.name = "track.duplicate";
    spec.summary = "Copy a track with its clips, plugins, sends and automation";
    spec.details = "The copy is inserted right after the original and gets new ids throughout.";
    spec.params = schema::object({idParam(), schema::str("name", "Name of the copy (default: '<name> copy')")});
    spec.mutates = true;
    spec.examples = {"maxdaw track.duplicate --id t1 --name \"Piano 2\""};
    registry.add(std::move(spec), trackDuplicate);
  }
}

}  // namespace maxdaw
