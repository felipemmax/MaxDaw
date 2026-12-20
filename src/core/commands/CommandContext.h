#pragma once

#include "core/commands/CommandError.h"
#include "core/commands/Services.h"
#include "core/session/Session.h"

namespace maxdaw {

class CommandRegistry;

// What a handler can reach: the session, the registry it was called through, and
// the engine when the process has one. Cheap to construct; holds references only.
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

 private:
  Session& session_;
  const CommandRegistry& registry_;
  EngineServices* engine_;
};

}  // namespace maxdaw
