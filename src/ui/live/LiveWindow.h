#pragma once

#include <functional>
#include <memory>

#include <juce_gui_basics/juce_gui_basics.h>

namespace maxdaw {

// MaxDaw Live (docs/ARCHITECTURE.md section 12): the window of `maxdaw-host --live`, a process
// of its own with neither project nor engine. nullptr when it runs already for this user; that
// one has been asked to show itself then, unless this start was `automatic`: nobody asked for
// it. `program` renders the version of now, `done` ends the process: the human has closed the
// window. Message thread.
std::unique_ptr<juce::DocumentWindow> createLiveWindow(const juce::File& program, bool automatic, std::function<void()> done);

}  // namespace maxdaw
