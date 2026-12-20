#include <algorithm>
#include <cmath>

#include "core/commands/CoreCommands.h"
#include "core/commands/Schema.h"
#include "core/model/Validation.h"
#include "core/music/CommandSupport.h"
#include "core/util/Text.h"

// automation.*: per-track lanes of [beat, value] points. Targets: "volume" (dB),
// "pan" (-1..1) and "<slotId>:<param>" (a plugin parameter, normalised 0..1).

namespace maxdaw {

namespace {

using text::formatNumber;

struct ValueRange {
  double lo, hi;
  const char* unit;
};

// Checks the target and says which values it takes.
ValueRange requireTarget(const Track& track, const std::string& target, const char* command) {
  if (target == "volume") return {limits::minVolumeDb, limits::maxVolumeDb, "dB"};
  if (target == "pan") return {-1, 1, "-1 = left .. 1 = right"};
  const auto colon = target.find(':');
  const std::string slotId = target.substr(0, colon);
  const bool onTrack =
      (track.instrument && track.instrument->id == slotId) ||
      std::any_of(track.fx.begin(), track.fx.end(), [&](const PluginSlot& slot) { return slot.id == slotId; });
  if (colon == std::string::npos || colon + 1 >= target.size() || !onTrack) {
    std::vector<std::string> slots;
    if (track.instrument) slots.push_back(track.instrument->id);
    for (const auto& slot : track.fx) slots.push_back(slot.id);
    throw CommandError(
        errc::invalid,
        std::string(command) + ": unknown automation target '" + target + "' on track " + track.id,
        "Targets are 'volume', 'pan' or '<slotId>:<param>' for a plugin on this track" +
            (slots.empty() ? std::string(" (it has none)")
                           : " (slots: " + text::join(slots, ", ") + "; plugin.params lists the params)") +
            ".");
  }
  return {0, 1, "normalised 0..1"};
}

std::vector<AutomationPoint> pointsFrom(const json& params, const std::string& target, const ValueRange& range,
                                        const char* command) {
  const auto rows = cmdsupport::numberRows(params.at("points"), 2, 2, command, "points", "[beat, value]");
  std::vector<AutomationPoint> points;
  for (const auto& row : rows) {
    if (row[0] < 0 || row[1] < range.lo || row[1] > range.hi)
      throw CommandError(errc::invalid,
                         std::string(command) + ": point [" + formatNumber(row[0]) + ", " + formatNumber(row[1]) +
                             "] is out of range for '" + target + "'",
                         "Beats are project beats >= 0; values for this target are " + formatNumber(range.lo) +
                             ".." + formatNumber(range.hi) + " (" + range.unit + ").");
    points.push_back(AutomationPoint{row[0], row[1]});
  }
  std::stable_sort(points.begin(), points.end(),
                   [](const AutomationPoint& a, const AutomationPoint& b) { return a.beat < b.beat; });
  return points;
}

AutomationLane* findLane(Track& track, const std::string& target) {
  for (auto& lane : track.automation)
    if (lane.target == target) return &lane;
  return nullptr;
}

json laneJson(const AutomationLane& lane) {
  json points = json::array();
  for (const auto& point : lane.points) points.push_back(json::array({point.beat, point.value}));
  return json{{"id", lane.id}, {"target", lane.target}, {"points", points}};
}

json automationWrite(CommandContext& context, const json& params, bool replace) {
  const char* command = replace ? "automation.set" : "automation.add";
  Project& project = context.edit();
  Track& track = project.requireTrack(params.at("track").get<std::string>());
  const std::string target = params.at("target").get<std::string>();
  const ValueRange range = requireTarget(track, target, command);
  const auto incoming = pointsFrom(params, target, range, command);

  AutomationLane* lane = findLane(track, target);
  if (lane == nullptr) {
    AutomationLane fresh;
    fresh.id = project.allocId(idPrefix::automation);
    fresh.target = target;
    track.automation.push_back(std::move(fresh));
    lane = &track.automation.back();
  }
  if (replace) {
    lane->points = incoming;
  } else {
    // A new point takes the place of one at the same beat.
    auto& points = lane->points;
    points.erase(std::remove_if(points.begin(), points.end(),
                                [&](const AutomationPoint& old) {
                                  return std::any_of(incoming.begin(), incoming.end(),
                                                     [&](const AutomationPoint& p) {
                                                       return std::fabs(p.beat - old.beat) < 1e-9;
                                                     });
                                }),
                 points.end());
    points.insert(points.end(), incoming.begin(), incoming.end());
    std::stable_sort(points.begin(), points.end(),
                     [](const AutomationPoint& a, const AutomationPoint& b) { return a.beat < b.beat; });
  }
  return json{{"id", lane->id}, {"track", track.id}, {"target", target}, {"points", lane->points.size()}};
}

json automationClear(CommandContext& context, const json& params) {
  Project& project = context.edit();
  Track& track = project.requireTrack(params.at("track").get<std::string>());
  const std::string target = params.value("target", std::string());
  if (!target.empty() && findLane(track, target) == nullptr) {
    std::vector<std::string> targets;
    for (const auto& lane : track.automation) targets.push_back(lane.target);
    throw CommandError(errc::notFound,
                       "automation.clear: track " + track.id + " has no automation for '" + target + "'",
                       targets.empty() ? "The track has no automation."
                                       : "Its lanes: " + text::join(targets, ", ") + ".");
  }
  json removed = json::array();
  auto& lanes = track.automation;
  for (const auto& lane : lanes)
    if (target.empty() || lane.target == target) removed.push_back(lane.id);
  lanes.erase(std::remove_if(lanes.begin(), lanes.end(),
                             [&](const AutomationLane& lane) { return target.empty() || lane.target == target; }),
              lanes.end());
  return json{{"track", track.id}, {"removed", removed}};
}

json automationList(CommandContext& context, const json& params) {
  const Track& track = context.project().requireTrack(params.at("track").get<std::string>());
  json lanes = json::array();
  for (const auto& lane : track.automation) lanes.push_back(laneJson(lane));
  return json{{"track", track.id}, {"lanes", lanes}};
}

}  // namespace

void registerAutomationCommands(CommandRegistry& registry) {
  const auto trackParam = [] { return schema::str("track", "Track id, e.g. t1").required(); };
  const auto targetParam = [] {
    return schema::str("target", "'volume' (dB), 'pan' (-1..1) or '<slotId>:<param>' (plugin parameter, 0..1)");
  };
  const auto pointsParam = [] { return schema::array("points", "[[beat, value], ...] in project beats").required(); };
  const char* const details =
      "One lane per target and track. Values are interpolated linearly between points and held before the "
      "first and after the last; two points at the same beat make a jump. Targets: 'volume' in dB, 'pan' "
      "-1..1, and '<slotId>:<param>' for a parameter of a plugin on this track, with normalised values 0..1 "
      "(plugin.params lists them).";
  {
    CommandSpec spec;
    spec.name = "automation.set";
    spec.summary = "Replace a track's automation lane for a target with the given points";
    spec.details = details;
    spec.params = schema::object({trackParam(), targetParam().required(), pointsParam()});
    spec.mutates = true;
    spec.examples = {"maxdaw automation.set --track t1 --target volume --points '[[0,-60],[8,0]]'"};
    registry.add(std::move(spec),
                 [](CommandContext& context, const json& params) { return automationWrite(context, params, true); });
  }
  {
    CommandSpec spec;
    spec.name = "automation.add";
    spec.summary = "Add points to an automation lane (a point at the same beat is replaced)";
    spec.details = details;
    spec.params = schema::object({trackParam(), targetParam().required(), pointsParam().nonEmpty()});
    spec.mutates = true;
    spec.examples = {"maxdaw automation.add --track t1 --target pan --points '[[16,-0.5],[32,0.5]]'"};
    registry.add(std::move(spec),
                 [](CommandContext& context, const json& params) { return automationWrite(context, params, false); });
  }
  {
    CommandSpec spec;
    spec.name = "automation.clear";
    spec.summary = "Remove a track's automation lane for a target, or all of its lanes";
    spec.params = schema::object({trackParam(), targetParam()});
    spec.mutates = true;
    spec.examples = {"maxdaw automation.clear --track t1 --target volume", "maxdaw automation.clear --track t1"};
    registry.add(std::move(spec), automationClear);
  }
  {
    CommandSpec spec;
    spec.name = "automation.list";
    spec.summary = "List a track's automation lanes with their points";
    spec.params = schema::object({trackParam()});
    spec.examples = {"maxdaw automation.list --track t1"};
    registry.add(std::move(spec), automationList);
  }
}

}  // namespace maxdaw
