#pragma once

#include <memory>

#include <juce_gui_basics/juce_gui_basics.h>

namespace maxdaw::ui {

// The progress bar inside a window's taskbar button, for a job the human waits for while
// looking at something else. Does nothing where the platform has none, or while the window
// is not on the desktop.
class TaskbarProgress {
 public:
  enum class State { None, Running, Failed };

  TaskbarProgress();
  ~TaskbarProgress();

  // `inside`: any component in the window. Cheap to call at any rate.
  void show(juce::Component& inside, State state, double fraction = 0);
  // Asks for attention when the human is in another program: the button flashes until
  // the window comes to the front.
  static void callAttention(juce::Component& inside);

 private:
  struct Native;
  std::unique_ptr<Native> native_;
};

}  // namespace maxdaw::ui
