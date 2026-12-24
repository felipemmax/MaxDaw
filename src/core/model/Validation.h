#pragma once

#include <optional>
#include <string>
#include <vector>

#include "core/model/Project.h"

// Invariants every Project must satisfy before it becomes the session's project.
// Session::transact runs this after every edit and rolls the edit back when it
// fails, so commands may rely on these holding and need not re-check them.

namespace maxdaw {

namespace limits {
inline constexpr double minBpm = 10;
inline constexpr double maxBpm = 999;
inline constexpr double minVolumeDb = -150;  // treated as silence
inline constexpr double maxVolumeDb = 24;
inline constexpr double minSampleRate = 8000;
inline constexpr double maxSampleRate = 384000;
inline constexpr int maxTimeSigNum = 64;
inline constexpr int maxTimeSigDen = 64;
inline constexpr int maxPluginOutputs = 256;
}  // namespace limits

// One sentence per problem, e.g. "track t2: pan 1.5 is outside -1..1". Empty = valid.
// Checks: id syntax/uniqueness/nextId, tempo and time-signature maps, value ranges,
// clip and event ranges, routing targets exist and routing (outputs, sends, sidechain
// sources and extra plugin outputs) is acyclic.
std::vector<std::string> validateProject(const Project&);

// Throws CommandError E_INVALID naming the problems when validateProject finds any.
void requireValidProject(const Project&);

// Track ids ordered so that every track comes before the tracks it feeds (through
// `output`, a send, the sidechain of one of their effects, or an extra output of its
// instrument). nullopt when routing contains a cycle.
std::optional<std::vector<std::string>> routingOrder(const Project&);

// True when `id` is "<prefix><positive integer>".
bool isWellFormedId(std::string_view id, char prefix);

}  // namespace maxdaw
