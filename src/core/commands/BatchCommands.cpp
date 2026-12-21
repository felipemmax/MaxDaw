#include "core/commands/CoreCommands.h"
#include "core/commands/Schema.h"

namespace maxdaw {

// "batch" is the registry's runBatch exposed as a command, so every front-end
// (CLI, MCP, RPC, GUI macros) gets it without special-casing.
void registerBatchCommands(CommandRegistry& registry) {
  CommandSpec spec;
  spec.name = "batch";
  spec.summary = "Run several commands as one undo step (atomic by default)";
  spec.details =
      "commands is [{\"cmd\": \"track.add\", \"params\": {...}}, ...]. Returns the array of results in "
      "order. atomic=true (default): the first failure rolls back the whole batch and is returned as "
      "the error. atomic=false: failing commands are skipped and their result is {\"error\": {...}}. "
      "Commands whose help shows \"batch\": false (project.new/open/save/undo/redo, host.quit, batch, "
      "long-running worker commands) are refused before anything runs.\n"
      "CLI: `maxdaw batch` reads stdin, or --file, one command per line; each line is either a CLI command "
      "line (track.add --name Bass) or a JSON object ({\"cmd\": \"track.add\", \"params\": {\"name\": \"Bass\"}}); "
      "blank lines and lines starting with # are skipped. --no-atomic sets atomic=false.";
  spec.params = schema::object({
      schema::array("commands", "Commands to run in order").required().items(schema::object({
          schema::str("cmd", "Command name").required(),
          schema::object("params", "Params of that command"),
      })),
      schema::boolean("atomic", "Roll everything back when one command fails").def(true),
  });
  spec.allowInBatch = false;
  spec.examples = {"maxdaw batch --file cmds.jsonl", "echo track.add --name Bass | maxdaw batch",
                   "echo '{\"cmd\":\"marker.add\",\"params\":{\"beat\":0,\"name\":\"Intro\"}}' | maxdaw batch"};
  // Not `mutates`: runBatch opens the transaction itself (and labels the undo step).
  registry.add(std::move(spec), [](CommandContext& context, const json& params) {
    return context.registry().runBatch(context, params.at("commands"), params.at("atomic").get<bool>());
  });
}

}  // namespace maxdaw
