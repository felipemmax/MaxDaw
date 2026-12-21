#pragma once

#include <optional>
#include <string>

#include "core/rpc/InstanceDiscovery.h"
#include "core/rpc/RpcClient.h"

// Finding, starting and connecting to maxdaw-host. Shared by the CLI commands and
// the MCP server (src/cli/mcp).

namespace maxdaw {

struct HostOptions {
  std::string instance = kDefaultInstanceName;
  bool autoStart = true;       // start a headless host when none is running
  bool gui = false;            // when starting: show the window
  std::string projectDir;      // when starting: open this project
  int startTimeoutMs = 30000;  // how long to wait for a started host to come up
  // Who we are to the host (sent with "auth"): comments and undo steps are
  // attributed to this name. Empty = not given explicitly (--author / MAXDAW_AUTHOR);
  // each front-end then picks its own default ("cli", or the MCP client's name).
  std::string clientName;
  std::string clientKind = "agent";  // "agent" | "human" (--as / MAXDAW_AUTHOR_KIND)
};

// The host this instance's discovery file describes, if its process is alive. The
// file can still be stale in rare cases; connectToRunningHost is the real test.
std::optional<InstanceInfo> findHost(const std::string& instance);

// Connects and authenticates `client` to the host that is already running. Returns
// nullopt when there is none; that includes a discovery file nothing answers for
// (left by a crash, its pid since reused by another program), which is cleaned up
// on the way so the next start is not blocked by it.
std::optional<InstanceInfo> connectToRunningHost(RpcClient& client, const std::string& instance);

// Spawns maxdaw-host (it sits next to this executable) and waits until it has
// published its discovery file. Throws CommandError E_CONNECTION with the host's
// own startup error when it fails to come up. When another host already holds the
// instance (two clients started it at once) it waits for that one instead.
InstanceInfo startHost(const HostOptions& options);

// Connects and authenticates `client`, starting a host first when allowed.
// Returns the instance it connected to. Throws CommandError E_CONNECTION.
InstanceInfo connectToHost(RpcClient& client, const HostOptions& options);

// Waits until the process is gone; false on timeout.
bool waitForExit(long long pid, int timeoutMs);

}  // namespace maxdaw
