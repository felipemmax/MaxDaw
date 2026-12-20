#include "core/commands/Schema.h"
#include "engine/Engine.h"

namespace maxdaw {

void registerStatusCommands(CommandRegistry& registry, Engine& engine) {
  CommandSpec spec;
  spec.name = "engine.status";
  spec.summary = "Which parts of the audio engine this host has (plugins, devices, ...)";
  spec.details = "A part that is false is not built into this host; its commands are missing from 'help'.";
  spec.params = schema::none();
  spec.examples = {"maxdaw engine.status"};
  registry.add(std::move(spec), [&engine](CommandContext&, const json&) {
    return json{{"plugins", engine.plugins() != nullptr},
                {"devices", engine.devices() != nullptr},
                {"transport", engine.transport() != nullptr},
                {"render", engine.renderer() != nullptr}};
  });
}

}  // namespace maxdaw
