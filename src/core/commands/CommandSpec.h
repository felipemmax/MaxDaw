#pragma once

#include <functional>
#include <string>
#include <vector>

#include "core/Json.h"

namespace maxdaw {

class CommandContext;

enum class CommandThread {
  Main,    // runs on the message thread (the default; may touch the Session directly)
  Worker,  // long-running; over RPC it runs on the connection's thread, off the message
           // thread, so the UI stays live. See "Worker commands" below.
};

// Worker commands
//   * read the model only through Session::snapshotOnMainThread() (a consistent copy);
//   * can never be `mutates` (the registry refuses the spec): to change the project a
//     worker finishes its slow part and then runs a separate Main command, e.g.
//       session.callOnMainThread([&] { result = registry.run(context, "clip.addAudio", params); });
//   * cannot run inside `batch` (E_STATE): a batch is one transaction on the message thread;
//   * run on the CALLER's thread when invoked through CommandRegistry::run directly, so
//     the GUI must start them from a background thread, never from a mouse handler.

// Everything a front-end needs to know about a command. The CLI derives its flags
// from `params`, MCP its tool schema, `help` its text.
struct CommandSpec {
  std::string name;     // "track.add" — lowerCamel segments separated by dots
  std::string summary;  // one line, <= 80 chars, shown in listings
  std::string details;  // optional longer help
  json params;          // JSON Schema (type: object); build it with schema::object(...)
  bool mutates = false; // edits the project: runs inside one Session transaction = one undo step
  CommandThread thread = CommandThread::Main;
  // False for commands that replace the project, walk its history or end the host
  // (project.new/open/save/undo/redo, host.quit, batch itself): `batch` refuses them
  // before running anything.
  bool allowInBatch = true;
  // Refused (E_STATE) while an export runs (RenderService::exportStatus): the program is
  // locked then, for the human and for agents alike, so the file is the project everybody
  // sees and no plugin changes under it. Always true for `mutates`; set it on every other
  // command that changes the project, what a plugin does, or the devices, that replaces the
  // project or ends the host. Reading, comments and saving stay possible.
  bool lockedByExport = false;
  std::vector<std::string> examples;  // CLI lines, e.g. "maxdaw track.add --name Piano"
};

// Handlers receive params that already passed schema validation (required keys
// present, types right, defaults filled in) and return a terse JSON result.
// They report failure by throwing CommandError.
using CommandFn = std::function<json(CommandContext&, const json& params)>;

// {"name", "summary", "details"?, "mutates", "thread"?, "batch"?, "params", "examples"?} in
// that order; "thread": "worker" and "batch": false appear only when they apply.
ordered_json specToJson(const CommandSpec& spec);

}  // namespace maxdaw
