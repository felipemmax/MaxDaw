#pragma once

#include "cli/HostConnection.h"

namespace maxdaw {

// `maxdaw mcp`: stdio MCP server (ARCHITECTURE.md section 9). Reads newline-delimited
// JSON-RPC 2.0 from stdin, writes responses to stdout (nothing else ever goes
// there), and forwards tool calls to the host reached through `options`, until one of them
// names another instance (maxdaw_run's `instance`). The host is contacted (and started when
// needed) on the first tool call, not at startup, so merely having the server configured in
// an agent costs nothing.
// Requests are answered in order, one at a time, but a long one does not hold up a ping,
// render.status, render.cancel or the cancellation of a request; cancelling a render stops
// that export.
// Returns the process exit code: 0 when stdin ends.
int runMcpServer(const HostOptions& options);

}  // namespace maxdaw
