#pragma once

#include <memory>
#include <string>

#include <juce_gui_basics/juce_gui_basics.h>

#include "ui/MainWindow.h"

// The MIDI clip editor. The main window shows one of these in its lower pane when a
// MIDI clip is opened (double-click in the arrange view). Owned by the piano-roll
// module (src/ui/pianoroll); the rest of the UI only knows this header.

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

// `context` outlives the component.
std::unique_ptr<PianoRoll> createPianoRoll(const UiContext& context);

}  // namespace maxdaw
