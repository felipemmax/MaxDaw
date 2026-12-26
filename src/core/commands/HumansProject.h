#pragma once

#include <string>

#include "core/commands/CommandContext.h"
#include "core/util/Files.h"

// What commands say and refuse while the open project is the human's
// (docs/ARCHITECTURE.md section 2, "Whose project is open").

namespace maxdaw {

// How an agent gets to another MaxDaw, for hints.
inline constexpr const char* kOwnMaxDaw =
    "a MaxDaw of your own (--instance <name>; over MCP the `instance` of maxdaw_run)";

// Whether the human is working on the open project (Session::heldByHuman) and the caller is not
// them: it works in the project, but does not put another one in its place or close its window.
// On the message thread, as all of these.
inline bool isHeldFrom(const CommandContext& context) {
  return context.session().heldByHuman() && !context.caller().isHuman();
}

// "The human has C:/Music/Song open in this MaxDaw"
inline std::string humanHasItOpen(const Session& session) {
  return "The human has " +
         (session.hasDirectory() ? files::toUtf8(session.directory()) : std::string("a project")) +
         " open in this MaxDaw";
}

// The hint of a command that needs the project to have a folder: which one is the human's
// decision when the project is theirs.
inline std::string saveFirstHint(const CommandContext& context) {
  return isHeldFrom(context) ? "Ask the human where to keep it, or let them save it (File > Save "
                               "project); then project.save --dir <that folder>."
                             : "Save it first: project.save --dir <directory>.";
}

}  // namespace maxdaw
