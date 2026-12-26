#pragma once

#include <functional>
#include <memory>
#include <string_view>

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
  // Optional. True while a command that arrived over RPC (CLI / MCP) is executing on
  // the message thread: this is how the window tells an agent's edit from its own and
  // flashes the agent-activity indicator. Unset: every change the window did not
  // start through its own command runner is attributed to an agent.
  std::function<bool()> remoteCommandRunning;
  // Optional. Called on the message thread for every command of the window's that succeeded,
  // also a background one, which reaches the session the way an agent's does.
  std::function<void(std::string_view command)> commandDone;
  // False when requestClose only hides the window (host started headless by an
  // agent). Closing asks about unsaved changes all the same: nobody sees the project
  // any more afterwards, and it is gone when that host ends.
  bool closeEndsHost = true;
};

// The one entry point the host calls to create the application window: at startup
// unless --headless, or later on demand (host.showWindow). The window must be
// created on the message thread and stays hidden until the host shows it; its close
// button calls context.requestClose. Everything in `context` outlives the window.
std::unique_ptr<juce::DocumentWindow> createMainWindow(const UiContext& context);

// The system wants MaxDaw to end (log off, shut down). True when that has to wait: a
// human was shown this window at some time, even if it is hidden now, and the project has
// unsaved changes or an export of theirs runs or waits. The window then comes to the front:
// with the export's card, or with the question about the changes (once, however often the
// system tries), whose answer ends the host through the command host.quit. False: nobody
// has anything to lose here, the host can end. `window` is what createMainWindow returned.
bool deferQuit(juce::DocumentWindow& window);

// An agent saved or reloaded the project: what `result` says is wrong with it (problems,
// warnings) goes to the status line. The human's own are shown in a message.
void showAgentResult(juce::DocumentWindow& window, const json& result);

}  // namespace maxdaw
