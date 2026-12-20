#include <algorithm>

#include "core/commands/CoreCommands.h"
#include "core/commands/Schema.h"
#include "core/model/TempoMap.h"
#include "core/util/Text.h"

// marker.* and loop.set: named positions/regions on the timeline and the loop region.

namespace maxdaw {

namespace {

json markerJson(const Project& project, const Marker& marker) {
  json j = {{"id", marker.id},
            {"beat", marker.beat},
            {"name", marker.name},
            {"bar", beatToBarPosition(project, marker.beat).bar}};
  if (marker.length > 0) j["length"] = marker.length;
  return j;
}

json markerAdd(CommandContext& context, const json& params) {
  Project& project = context.edit();
  Marker marker;
  marker.id = project.allocId(idPrefix::marker);
  marker.beat = params.at("beat").get<double>();
  marker.name = params.at("name").get<std::string>();
  marker.length = params.value("length", 0.0);
  const json result = markerJson(project, marker);
  // Kept sorted by position so listings read like the timeline.
  const auto at = std::find_if(project.markers.begin(), project.markers.end(),
                               [&](const Marker& other) { return other.beat > marker.beat; });
  project.markers.insert(at, std::move(marker));
  return result;
}

json markerSet(CommandContext& context, const json& params) {
  Project& project = context.edit();
  Marker& marker = project.requireMarker(params.at("marker").get<std::string>());
  bool any = false;
  if (const auto it = params.find("beat"); it != params.end()) {
    marker.beat = it->get<double>();
    any = true;
  }
  if (const auto it = params.find("name"); it != params.end()) {
    marker.name = it->get<std::string>();
    any = true;
  }
  if (const auto it = params.find("length"); it != params.end()) {
    marker.length = it->get<double>();
    any = true;
  }
  if (!any)
    throw CommandError(errc::invalid, "marker.set: nothing to change", "Pass at least one of: beat, name, length.");
  const json result = markerJson(project, marker);
  // `marker` is not used past the sort, which moves it.
  std::stable_sort(project.markers.begin(), project.markers.end(),
                   [](const Marker& a, const Marker& b) { return a.beat < b.beat; });
  return result;
}

json markerRemove(CommandContext& context, const json& params) {
  Project& project = context.edit();
  const std::string id = params.at("marker").get<std::string>();
  project.requireMarker(id);
  project.markers.erase(std::remove_if(project.markers.begin(), project.markers.end(),
                                       [&](const Marker& marker) { return marker.id == id; }),
                        project.markers.end());
  return json{{"removed", id}};
}

json markerList(CommandContext& context, const json&) {
  const Project& project = context.project();
  json markers = json::array();
  for (const auto& marker : project.markers) markers.push_back(markerJson(project, marker));
  return json{{"markers", markers}};
}

json loopSet(CommandContext& context, const json& params) {
  Project& project = context.edit();
  LoopRegion& loop = project.loop;
  bool any = false;
  if (const auto it = params.find("start"); it != params.end()) {
    loop.start = it->get<double>();
    any = true;
  }
  if (const auto it = params.find("end"); it != params.end()) {
    loop.end = it->get<double>();
    any = true;
  }
  if (const auto it = params.find("enabled"); it != params.end()) {
    loop.enabled = it->get<bool>();
    any = true;
  }
  if (!any)
    throw CommandError(errc::invalid, "loop.set: nothing to change", "Pass at least one of: start, end, enabled.");
  if (!(loop.end > loop.start))
    throw CommandError(errc::invalid,
                       "loop.set: the loop would be empty (start " + text::formatNumber(loop.start) + ", end " +
                           text::formatNumber(loop.end) + ")",
                       "Pass start and end together, in project beats, with start < end.");
  return json{{"start", loop.start}, {"end", loop.end}, {"enabled", loop.enabled}};
}

}  // namespace

void registerMarkerCommands(CommandRegistry& registry) {
  const auto markerParam = [] { return schema::str("marker", "Marker id, e.g. m1").required(); };
  {
    CommandSpec spec;
    spec.name = "marker.add";
    spec.summary = "Add a marker, or a named region when 'length' is given";
    spec.params = schema::object({
        schema::num("beat", "Project beat of the marker").required().min(0),
        schema::str("name", "Label, e.g. Verse 1").required(),
        schema::num("length", "Region length in beats (0 = a point marker)").min(0),
    });
    spec.mutates = true;
    spec.examples = {"maxdaw marker.add --beat 0 --name Intro --length 16",
                     "maxdaw marker.add --beat 16 --name Verse"};
    registry.add(std::move(spec), markerAdd);
  }
  {
    CommandSpec spec;
    spec.name = "marker.set";
    spec.summary = "Move, rename or resize a marker";
    spec.params = schema::object({markerParam(), schema::num("beat", "New project beat").min(0),
                                  schema::str("name", "New label"),
                                  schema::num("length", "New region length in beats (0 = a point marker)").min(0)});
    spec.mutates = true;
    spec.examples = {"maxdaw marker.set --marker m1 --name Chorus --beat 32"};
    registry.add(std::move(spec), markerSet);
  }
  {
    CommandSpec spec;
    spec.name = "marker.remove";
    spec.summary = "Remove a marker";
    spec.params = schema::object({markerParam()});
    spec.mutates = true;
    spec.examples = {"maxdaw marker.remove --marker m1"};
    registry.add(std::move(spec), markerRemove);
  }
  {
    CommandSpec spec;
    spec.name = "marker.list";
    spec.summary = "List markers in timeline order: id, beat, bar, name, length";
    spec.params = schema::none();
    spec.examples = {"maxdaw marker.list"};
    registry.add(std::move(spec), markerList);
  }
  {
    CommandSpec spec;
    spec.name = "loop.set";
    spec.summary = "Set the loop region and switch looping on or off";
    spec.details = "Only the params you pass are changed. The transport loops between start and end while enabled.";
    spec.params = schema::object({
        schema::num("start", "Loop start in project beats").min(0),
        schema::num("end", "Loop end in project beats").moreThan(0),
        schema::boolean("enabled", "Loop playback on/off"),
    });
    spec.mutates = true;
    spec.examples = {"maxdaw loop.set --start 0 --end 16 --enabled", "maxdaw loop.set --no-enabled"};
    registry.add(std::move(spec), loopSet);
  }
}

}  // namespace maxdaw
