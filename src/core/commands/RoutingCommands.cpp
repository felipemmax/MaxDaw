#include <algorithm>

#include "core/commands/CoreCommands.h"
#include "core/commands/Schema.h"
#include "core/model/Validation.h"
#include "core/util/Text.h"

// send.*: aux sends from a track to another track (a bus). Output routing itself is
// track.set --output.

namespace maxdaw {

namespace {

struct SendRef {
  Track* track = nullptr;
  Send* send = nullptr;
};

SendRef requireSend(Project& project, const std::string& id) {
  std::vector<std::string> ids;
  for (auto& track : project.tracks)
    for (auto& send : track.sends) {
      if (send.id == id) return {&track, &send};
      ids.push_back(send.id);
    }
  throw CommandError(errc::notFound, "No send with id '" + id + "'",
                     ids.empty() ? "The project has no sends; create one with send.add."
                                 : "Sends: " + text::join(ids, ", ") + " (send.list shows where they go).");
}

// A send that closes a loop would feed a track its own output.
void requireAcyclic(const Project& project, const std::string& from, const std::string& to) {
  if (routingOrder(project)) return;
  throw CommandError(errc::invalid, "A send from " + from + " to " + to + " would create a feedback loop",
                     to + " already feeds " + from + " (output, send, sidechain or plugin output); pick another destination.");
}

void requireDestination(const Project& project, const Track& source, const std::string& to) {
  project.requireTrack(to);
  if (to == source.id)
    throw CommandError(errc::invalid, "Track " + source.id + " cannot send to itself",
                       "Send to another track (a bus).");
}

json sendJson(const Track& track, const Send& send) {
  return json{{"id", send.id}, {"track", track.id}, {"to", send.to}, {"gainDb", send.gainDb}, {"pre", send.pre}};
}

json sendAdd(CommandContext& context, const json& params) {
  Project& project = context.edit();
  Track& track = project.requireTrack(params.at("track").get<std::string>());
  Send send;
  send.to = params.at("to").get<std::string>();
  requireDestination(project, track, send.to);
  send.gainDb = params.at("gainDb").get<double>();
  send.pre = params.at("pre").get<bool>();
  send.id = project.allocId(idPrefix::send);
  track.sends.push_back(send);
  requireAcyclic(project, track.id, send.to);
  return sendJson(track, send);
}

json sendSet(CommandContext& context, const json& params) {
  Project& project = context.edit();
  const SendRef ref = requireSend(project, params.at("send").get<std::string>());
  bool any = false;
  if (const auto it = params.find("to"); it != params.end()) {
    requireDestination(project, *ref.track, it->get<std::string>());
    ref.send->to = it->get<std::string>();
    any = true;
  }
  if (const auto it = params.find("gainDb"); it != params.end()) {
    ref.send->gainDb = it->get<double>();
    any = true;
  }
  if (const auto it = params.find("pre"); it != params.end()) {
    ref.send->pre = it->get<bool>();
    any = true;
  }
  if (!any)
    throw CommandError(errc::invalid, "send.set: nothing to change", "Pass at least one of: to, gainDb, pre.");
  requireAcyclic(project, ref.track->id, ref.send->to);
  return sendJson(*ref.track, *ref.send);
}

json sendRemove(CommandContext& context, const json& params) {
  Project& project = context.edit();
  const std::string id = params.at("send").get<std::string>();
  const SendRef ref = requireSend(project, id);
  const json result = {{"removed", id}, {"track", ref.track->id}};
  auto& sends = ref.track->sends;
  sends.erase(sends.begin() + (ref.send - sends.data()));
  return result;
}

json sendList(CommandContext& context, const json& params) {
  const Project& project = context.project();
  json sends = json::array();
  const auto addTrack = [&](const Track& track) {
    for (const auto& send : track.sends) sends.push_back(sendJson(track, send));
  };
  if (params.contains("track")) {
    addTrack(project.requireTrack(params.at("track").get<std::string>()));
  } else {
    for (const auto& track : project.tracks) addTrack(track);
  }
  return json{{"sends", sends}};
}

}  // namespace

void registerRoutingCommands(CommandRegistry& registry) {
  const auto gainParam = [] {
    return schema::num("gainDb", "Send level in dB").min(limits::minVolumeDb).max(limits::maxVolumeDb);
  };
  {
    CommandSpec spec;
    spec.name = "send.add";
    spec.summary = "Send a copy of a track's signal to another track (a bus), e.g. a reverb";
    spec.details = "Any track can be the destination: put the effect on it with fx.add. A post-fader send "
                   "(default) follows the track's fader; 'pre' taps the signal before it. Routing must not "
                   "form a loop.";
    spec.params = schema::object({
        schema::str("track", "Source track id").required(),
        schema::str("to", "Destination track id").required(),
        gainParam().def(0),
        schema::boolean("pre", "Pre-fader send").def(false),
    });
    spec.mutates = true;
    spec.examples = {"maxdaw send.add --track t1 --to t5 --gainDb -12"};
    registry.add(std::move(spec), sendAdd);
  }
  {
    CommandSpec spec;
    spec.name = "send.set";
    spec.summary = "Change a send's level, destination or pre/post-fader mode";
    spec.params = schema::object({schema::str("send", "Send id, e.g. s1").required(),
                                  schema::str("to", "New destination track id"), gainParam(),
                                  schema::boolean("pre", "Pre-fader send")});
    spec.mutates = true;
    spec.examples = {"maxdaw send.set --send s1 --gainDb -6", "maxdaw send.set --send s1 --pre"};
    registry.add(std::move(spec), sendSet);
  }
  {
    CommandSpec spec;
    spec.name = "send.remove";
    spec.summary = "Remove a send";
    spec.params = schema::object({schema::str("send", "Send id, e.g. s1").required()});
    spec.mutates = true;
    spec.examples = {"maxdaw send.remove --send s1"};
    registry.add(std::move(spec), sendRemove);
  }
  {
    CommandSpec spec;
    spec.name = "send.list";
    spec.summary = "List sends (all, or of one track): id, track, to, gainDb, pre";
    spec.params = schema::object({schema::str("track", "Only the sends of this track")});
    spec.examples = {"maxdaw send.list"};
    registry.add(std::move(spec), sendList);
  }
}

}  // namespace maxdaw
