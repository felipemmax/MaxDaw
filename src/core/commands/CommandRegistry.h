#pragma once

#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "core/commands/CommandContext.h"
#include "core/commands/CommandSpec.h"

namespace maxdaw {

// The single table of commands shared by the CLI, MCP and the GUI.
// Filled once at startup (add), then only read; reading is thread-safe.
class CommandRegistry {
 public:
  // Throws std::logic_error for a malformed spec, a duplicate name, a param with a
  // reserved name (schema::kReservedParamNames) or a spec that is both Worker and
  // mutates: those are programming errors that must fail at startup, not at call time.
  void add(CommandSpec spec, CommandFn fn);

  const CommandSpec* find(std::string_view name) const;
  // Specs whose name starts with `prefix`, sorted by name. Empty prefix = all.
  std::vector<const CommandSpec*> list(std::string_view prefix = {}) const;
  std::vector<std::string> names() const;

  // Validates `params` against the schema (required keys, types, enums, ranges,
  // unknown keys rejected with a "did you mean" hint; null params = {}), fills in
  // defaults, wraps a mutating command in one Session transaction and calls the
  // handler. Always throws CommandError: unknown command -> E_NOT_FOUND, bad params
  // -> E_INVALID, any other exception escaping the handler -> E_INTERNAL.
  //
  // Every command also accepts the reserved param `gesture` (a string): consecutive
  // outermost calls carrying the same key share ONE undo step, so a fader or note
  // drag that issues a command per mouse move is undone with a single Ctrl+Z. It is
  // removed before validation and never reaches the handler.
  json run(CommandContext& context, std::string_view name, const json& params) const;

  // Runs `commands` = [{"cmd": "track.add", "params": {...}}, ...] as ONE undo
  // step and returns the array of results in order. Worker commands and commands
  // with allowInBatch = false are refused with E_STATE before anything runs.
  //   atomic:     the first failure rolls back every command of the batch and is
  //               rethrown, prefixed with the failing command's position.
  //   non-atomic: a failing command is rolled back on its own, its slot in the
  //               result holds {"error": {code, message, hint}}, the rest proceed.
  json runBatch(CommandContext& context, const json& commands, bool atomic) const;

 private:
  struct Entry {
    CommandSpec spec;
    CommandFn fn;
  };
  std::map<std::string, Entry, std::less<>> entries_;
};

}  // namespace maxdaw
