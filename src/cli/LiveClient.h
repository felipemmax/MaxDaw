#pragma once

#include <functional>
#include <string>

#include "cli/HostConnection.h"
#include "core/Json.h"

// MaxDaw Live as the clients of a host use it (docs/ARCHITECTURE.md section 12).

namespace maxdaw {

// The live.* commands work in the live folder, not in a host: this process runs them itself.
// So an agent can speak to the human, and hear them, while its host is busy or it has none.
bool isLiveCommand(const std::string& command);
// Relative paths are resolved against the current directory. Throws like CommandRegistry::run.
// One that waits (live.messages) asks `wanted` whether anybody still wants to know.
json runLiveCommand(const std::string& command, const json& params, const HostOptions& options, std::function<bool()> wanted = {});
// The params schema of one; {} for a command that does not exist.
json liveCommandSchema(const std::string& command);

// What the human told the agent, as RpcClient::onHumanMessage gets it, in words.
std::string humanMessageText(const json& notice);

}  // namespace maxdaw
