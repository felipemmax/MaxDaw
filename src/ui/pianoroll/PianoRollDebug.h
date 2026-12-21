#pragma once

#include <string>

#include <juce_gui_basics/juce_gui_basics.h>

#include "core/commands/CommandRegistry.h"
#include "ui/MainWindow.h"

// A way to look at the piano roll without a screen: agents cannot see the window,
// and the editor's rendering is checked by reading a PNG of it.

namespace maxdaw {

// Builds a piano roll for `clipId` off screen at the given size and returns what it
// paints, resolved comments included when `showResolved`. `comments`, when given,
// receives how many comments it drew. Message thread only. The component lives only
// for the call.
juce::Image renderPianoRollSnapshot(const UiContext& context, const std::string& clipId, int width, int height,
                                    bool showResolved = false, int* comments = nullptr);

// Adds `ui.pianoroll.snapshot {clip, file, width?, height?, showResolved?}`, which writes
// that image as a PNG. Call once, from the code that builds the UI's command context;
// everything in `context` must outlive the registry's use.
void registerPianoRollDebugCommands(CommandRegistry& registry, const UiContext& context);

}  // namespace maxdaw
