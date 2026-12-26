#pragma once

#include <optional>
#include <string>

#include "core/rpc/InstanceDiscovery.h"
#include "core/rpc/RpcClient.h"

namespace maxdaw {

// Connects and authenticates `client` to the host that is already running as `instance`.
// Returns nullopt when there is none; that includes a discovery file nothing answers for
// (left by a crash, its pid since reused by another program), which is cleaned up on the
// way so the next start is not blocked by it. Throws CommandError E_CONNECTION when the
// host is alive but does not answer.
std::optional<InstanceInfo> connectToRunningHost(RpcClient& client, const std::string& instance);

}  // namespace maxdaw
