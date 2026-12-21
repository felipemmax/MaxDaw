#include <algorithm>
#include <cmath>

#include "core/commands/CoreCommands.h"
#include "core/commands/Schema.h"
#include "core/model/TempoMap.h"
#include "core/model/Validation.h"
#include "core/util/Text.h"

// tempo.* and timesig.*: the tempo map and the time-signature map.

namespace maxdaw {

namespace {

using text::formatNumber;
constexpr double kEps = 1e-9;

json tempoPoints(const Project& project) {
  json points = json::array();
  for (const auto& point : project.tempo)
    points.push_back({{"beat", point.beat},
                      {"bpm", point.bpm},
                      {"bar", beatToBarPosition(project, point.beat).bar},
                      {"seconds", std::round(beatsToSeconds(project, point.beat) * 1000.0) / 1000.0}});
  return points;
}

json timeSigPoints(const Project& project) {
  json points = json::array();
  for (const auto& point : project.timeSig)
    points.push_back({{"bar", beatToBarPosition(project, point.beat).bar},
                      {"beat", point.beat},
                      {"num", point.num},
                      {"den", point.den}});
  return points;
}

json tempoSet(CommandContext& context, const json& params) {
  Project& project = context.edit();
  const double beat = params.at("beat").get<double>();
  const double bpm = params.at("bpm").get<double>();
  auto it = std::find_if(project.tempo.begin(), project.tempo.end(),
                         [&](const TempoPoint& point) { return std::fabs(point.beat - beat) < kEps; });
  if (it != project.tempo.end()) {
    it->bpm = bpm;
  } else {
    it = std::find_if(project.tempo.begin(), project.tempo.end(),
                      [&](const TempoPoint& point) { return point.beat > beat; });
    project.tempo.insert(it, TempoPoint{beat, bpm});
  }
  return json{{"beat", beat}, {"bpm", bpm}, {"points", project.tempo.size()}};
}

json tempoRemove(CommandContext& context, const json& params) {
  Project& project = context.edit();
  const double beat = params.at("beat").get<double>();
  if (std::fabs(beat) < kEps)
    throw CommandError(errc::invalid, "tempo.remove: the tempo at beat 0 cannot be removed",
                       "Change it instead: tempo.set --bpm <bpm>.");
  const auto it = std::find_if(project.tempo.begin(), project.tempo.end(),
                               [&](const TempoPoint& point) { return std::fabs(point.beat - beat) < 1e-6; });
  if (it == project.tempo.end()) {
    std::vector<std::string> beats;
    for (const auto& point : project.tempo) beats.push_back(formatNumber(point.beat));
    throw CommandError(errc::notFound, "tempo.remove: no tempo change at beat " + formatNumber(beat),
                       "Tempo changes are at beats: " + text::join(beats, ", ") + ".");
  }
  project.tempo.erase(it);
  return json{{"removed", beat}, {"points", project.tempo.size()}};
}

json tempoList(CommandContext& context, const json&) { return json{{"tempo", tempoPoints(context.project())}}; }

json timesigSet(CommandContext& context, const json& params) {
  Project& project = context.edit();
  const int num = params.at("num").get<int>();
  const int den = params.at("den").get<int>();
  const int bar = params.at("bar").get<int>();
  if (den <= 0 || (den & (den - 1)) != 0)
    throw CommandError(errc::invalid, "timesig.set: den " + std::to_string(den) + " is not a note value",
                       "den must be 1, 2, 4, 8, 16, 32 or 64 (4 = quarter-note beats, 8 = eighths).");
  const double beat = barToBeat(project, bar);
  auto it = std::find_if(project.timeSig.begin(), project.timeSig.end(),
                         [&](const TimeSigPoint& point) { return std::fabs(point.beat - beat) < kEps; });
  if (it != project.timeSig.end()) {
    it->num = num;
    it->den = den;
  } else {
    it = std::find_if(project.timeSig.begin(), project.timeSig.end(),
                      [&](const TimeSigPoint& point) { return point.beat > beat; });
    project.timeSig.insert(it, TimeSigPoint{beat, num, den});
  }
  return json{{"bar", bar}, {"beat", beat}, {"num", num}, {"den", den}, {"points", project.timeSig.size()}};
}

json timesigRemove(CommandContext& context, const json& params) {
  Project& project = context.edit();
  const int bar = params.at("bar").get<int>();
  if (bar == 1)
    throw CommandError(errc::invalid, "timesig.remove: the time signature of bar 1 cannot be removed",
                       "Change it instead: timesig.set --num 4 --den 4.");
  const auto it = std::find_if(project.timeSig.begin(), project.timeSig.end(), [&](const TimeSigPoint& point) {
    return point.beat > 0 && beatToBarPosition(project, point.beat).bar == bar;
  });
  if (it == project.timeSig.end()) {
    std::vector<std::string> bars;
    for (const auto& point : project.timeSig)
      bars.push_back(std::to_string(beatToBarPosition(project, point.beat).bar));
    throw CommandError(errc::notFound, "timesig.remove: no time-signature change at bar " + std::to_string(bar),
                       "Changes are at bars: " + text::join(bars, ", ") + ".");
  }
  project.timeSig.erase(it);
  return json{{"removed", bar}, {"points", project.timeSig.size()}};
}

json timesigList(CommandContext& context, const json&) {
  return json{{"timeSig", timeSigPoints(context.project())}};
}

}  // namespace

void registerTempoCommands(CommandRegistry& registry) {
  {
    CommandSpec spec;
    spec.name = "tempo.set";
    spec.summary = "Set the tempo, or add/change a tempo change at a beat";
    spec.details = "Tempo is constant from each point to the next. Without 'beat' this sets the tempo at the "
                   "start of the project.";
    spec.params = schema::object({
        schema::num("bpm", "Quarter notes per minute").required().min(limits::minBpm).max(limits::maxBpm),
        schema::num("beat", "Project beat where this tempo starts").min(0).def(0),
    });
    spec.mutates = true;
    spec.examples = {"maxdaw tempo.set --bpm 96", "maxdaw tempo.set --bpm 140 --beat 64"};
    registry.add(std::move(spec), tempoSet);
  }
  {
    CommandSpec spec;
    spec.name = "tempo.remove";
    spec.summary = "Remove the tempo change at a beat";
    spec.params =
        schema::object({schema::num("beat", "Beat of the tempo change to remove (not 0)").required().min(0)});
    spec.mutates = true;
    spec.examples = {"maxdaw tempo.remove --beat 64"};
    registry.add(std::move(spec), tempoRemove);
  }
  {
    CommandSpec spec;
    spec.name = "tempo.list";
    spec.summary = "List tempo points: beat, bpm, bar and time in seconds";
    spec.params = schema::none();
    spec.examples = {"maxdaw tempo.list"};
    registry.add(std::move(spec), tempoList);
  }
  {
    CommandSpec spec;
    spec.name = "timesig.set";
    spec.summary = "Set the time signature, from bar 1 or from a later bar on";
    spec.details = "A signature holds until the next change. Existing clips and notes keep their beats; only "
                   "the bar lines move. Changing an earlier signature shifts the bar numbers of later changes, "
                   "which stay at their beats.";
    spec.params = schema::object({
        schema::integer("num", "Beats per bar (the upper number)").required().min(1).max(limits::maxTimeSigNum),
        schema::integer("den", "Note value of a beat (the lower number): 2, 4, 8, 16")
            .required()
            .min(1)
            .max(limits::maxTimeSigDen),
        schema::integer("bar", "First bar with this signature (1-based)").min(1).max(100000).def(1),
    });
    spec.mutates = true;
    spec.examples = {"maxdaw timesig.set --num 3 --den 4", "maxdaw timesig.set --num 6 --den 8 --bar 17"};
    registry.add(std::move(spec), timesigSet);
  }
  {
    CommandSpec spec;
    spec.name = "timesig.remove";
    spec.summary = "Remove the time-signature change at a bar";
    spec.params =
        schema::object({schema::integer("bar", "Bar of the change to remove (not 1)").required().min(1).max(100000)});
    spec.mutates = true;
    spec.examples = {"maxdaw timesig.remove --bar 17"};
    registry.add(std::move(spec), timesigRemove);
  }
  {
    CommandSpec spec;
    spec.name = "timesig.list";
    spec.summary = "List time signatures: bar, beat, num, den";
    spec.params = schema::none();
    spec.examples = {"maxdaw timesig.list"};
    registry.add(std::move(spec), timesigList);
  }
}

}  // namespace maxdaw
