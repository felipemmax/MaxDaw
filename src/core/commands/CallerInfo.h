#pragma once

#include <string>

namespace maxdaw {

// Who issued a command. The GUI's context is the human at the keyboard; every RPC
// connection (CLI, MCP) carries the identity its client sent with "auth". Comments
// record it as their author, undo steps as "by", and comment.wait uses it to wake
// only on other people's changes.
struct CallerInfo {
  std::string kind = "agent";  // "human" | "agent"
  std::string name = "agent";  // display name: "Felipe", "claude-code", "cli"
  bool isHuman() const { return kind == "human"; }
  bool operator==(const CallerInfo&) const = default;
};

}  // namespace maxdaw
