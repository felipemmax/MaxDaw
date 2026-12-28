#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "core/live/ActivityLog.h"
#include "core/model/Project.h"
#include "core/session/ChangeSet.h"

// What commands and edits are called for somebody who makes music and has never seen a command:
// "Violas: 48 notes in bars 1-8", not "clip.write". In the language of Language.h.

namespace maxdaw::live {

// What an edit did. nullopt when there is nothing to tell (only the loop region moved).
std::optional<ActivityEvent> describeEdit(const Project& before, const Project& after, const ChangeSet& changes);

// What is being done while a command runs: "recording", "loading Kontakt 8". Empty for a
// command nobody needs to hear of (it reads, or it waits for the human).
std::string workText(std::string_view command, const json& params);

// Whether describeResult() knows the command.
bool tellsOfResult(std::string_view command);
// What a command that is not an edit did, once it has ended: a recording with its length, a
// measurement, a saved version. `project` finds the names of tracks. nullopt: nothing to tell.
std::optional<ActivityEvent> describeResult(std::string_view command, const json& params, const json& result, const Project& project);

// "Kontakt 8" for "vst3:Kontakt 8", "synth" for "builtin:synth".
std::string pluginName(std::string_view pluginId);
// Whether a name tells the human something: the agents' scripts often call everything "k".
bool saysSomething(const std::string& name);
// "Violas", "Violas and Cellos", "Violas, Cellos and 3 more".
std::string nameList(const std::vector<std::string>& names);
// "bars 1-8": every bar the stretch touches.
std::string barsText(const Project& project, double start, double end);
// "0:45", "12:03"
std::string clockText(double seconds);

}  // namespace maxdaw::live
