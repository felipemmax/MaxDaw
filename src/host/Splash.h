#pragma once

#include <memory>

#include <juce_core/juce_core.h>

namespace maxdaw {

// The small "Opening Song..." window between a double-click and the main window. It is on
// screen when the constructor returns and gone when the destructor does. It lives on a thread
// of its own: loading a project and its plugins occupies the message thread, sometimes for
// a minute, and a window that stops answering looks like a crash. Create and destroy it on
// the message thread. Does nothing on platforms other than Windows.
class Splash {
 public:
  Splash(const juce::String& title, const juce::String& detail);
  ~Splash();
  // Makes `nativeWindow` the active window when this one is, before it goes. Only the thread
  // of the active window can do that for sure; without it Windows may pick the window of
  // another program when the splash closes.
  void activateAfterwards(void* nativeWindow);
  Splash(const Splash&) = delete;
  Splash& operator=(const Splash&) = delete;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace maxdaw
