#pragma once

#include "core/commands/CommandRegistry.h"

// Commands that need only the project model (no engine). One family per file:
//
//   BatchCommands.cpp    batch
//   HelpCommands.cpp     help, version
//   ProjectCommands.cpp  project.*
//   TrackCommands.cpp    track.*
//
// To add a family, create src/core/commands/<Family>Commands.cpp that defines
//
//   namespace maxdaw { void register<Family>Commands(CommandRegistry& registry) { ... } }
//
// and nothing else is needed: src/core/CMakeLists.txt finds every *Commands.cpp in
// this directory and generates registerCoreCommands (CoreCommandList.cpp in the
// build tree), which declares and calls each register function. There is no list to
// edit, so two people adding families never touch the same file.
//
// TrackCommands.cpp is the reference for style: schema via schema::object, terse
// results (ids + what changed), errors with a code and an actionable hint.

namespace maxdaw {

// Registers every core family. Call once per registry.
void registerCoreCommands(CommandRegistry& registry);

}  // namespace maxdaw
