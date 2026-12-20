#pragma once

#include <functional>
#include <memory>

#include <juce_gui_basics/juce_gui_basics.h>

#include "core/commands/CommandRegistry.h"
#include "engine/Engine.h"

namespace maxdaw {

// Everything the UI may touch. The UI holds no project state of its own: it reads
// `session`, listens to it for changes, and performs every edit by running a
// command through `registry` with `commands` (so it is undoable and reproducible).
struct UiContext {
  Session& session;
  const CommandRegistry& registry;
  CommandContext& commands;
  Engine& engine;
  // What the window's close button does. The host decides: quit, or just hide the
  // window when it was opened on a host that an agent started headless.
  std::function<void()> requestClose;
};

// The one entry point the host calls to create the application window: at startup
// unless --headless, or later on demand (host.showWindow). The window must be
// created on the message thread and stays hidden until the host shows it; its close
// button calls context.requestClose. Everything in `context` outlives the window.
std::unique_ptr<juce::DocumentWindow> createMainWindow(const UiContext& context);

}  // namespace maxdaw
