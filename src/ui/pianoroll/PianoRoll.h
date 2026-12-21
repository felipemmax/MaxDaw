#pragma once

#include <memory>
#include <string>

#include <juce_gui_basics/juce_gui_basics.h>

#include "ui/MainWindow.h"

// The MIDI clip editor. The main window shows one of these in its lower pane when a
// MIDI clip is opened (double-click in the arrange view). Owned by the piano-roll
// module (src/ui/pianoroll); the rest of the UI only knows this header.

namespace maxdaw::ui {
struct Shell;
}

namespace maxdaw {

class PianoRoll : public juce::Component {
 public:
  ~PianoRoll() override = default;

  // Shows `clipId`; an empty id (or a clip that no longer exists) shows an empty
  // state. The editor follows project changes by itself (it listens to the session)
  // and performs every edit through commands.
  virtual void setClip(const std::string& clipId) = 0;
  virtual std::string clipId() const = 0;
};

// `context` outlives the component. `shell` (optional, outlives it too) is the window
// the editor sits in: with it, the comments drawn over the notes open their thread on
// a click, new ones can be anchored to the selected notes, and the window's time
// selection and "show resolved comments" setting apply. Without it (an off-screen
// snapshot) comments are only drawn.
std::unique_ptr<PianoRoll> createPianoRoll(const UiContext& context, ui::Shell* shell = nullptr);

}  // namespace maxdaw
