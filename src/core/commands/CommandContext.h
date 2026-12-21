#pragma once

#include <string>
#include <utility>

#include "core/commands/CommandError.h"
#include "core/commands/Services.h"
#include "core/session/Session.h"

namespace maxdaw {

class CommandRegistry;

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

// What a handler can reach: the session, the registry it was called through, the
// engine when the process has one, and the caller. Cheap to construct and to copy;
// holds references only (plus the caller).
class CommandContext {
 public:
  CommandContext(Session& session, const CommandRegistry& registry, EngineServices* engine = nullptr)
      : session_(session), registry_(registry), engine_(engine) {}

  Session& session() const { return session_; }
  const Project& project() const { return session_.project(); }

  // The project being edited. Valid in handlers of commands registered with
  // `mutates = true` (the registry opens the transaction); throws otherwise.
  Project& edit() const { return session_.edit(); }

  const CommandRegistry& registry() const { return registry_; }

  // nullptr when there is no engine (pure-core tests).
  EngineServices* engine() const { return engine_; }
  // Throws CommandError E_UNSUPPORTED when there is no engine.
  EngineServices& requireEngine() const {
    if (engine_ == nullptr)
      throw CommandError(errc::unsupported, "This command needs the audio engine, which is not available here",
                         "Run it through maxdaw-host (the CLI starts one automatically).");
    return *engine_;
  }

  // Default {agent, "agent"}. The host sets {human, <the UI's "Your name">} on the
  // GUI's context; RPC calls run on a copy carrying the connection's identity.
  const CallerInfo& caller() const { return caller_; }
  void setCaller(CallerInfo caller) { caller_ = std::move(caller); }

 private:
  Session& session_;
  const CommandRegistry& registry_;
  EngineServices* engine_;
  CallerInfo caller_;
};

}  // namespace maxdaw
