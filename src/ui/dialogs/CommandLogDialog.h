#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include "ui/util/Shell.h"

namespace maxdaw::ui {

// Help > Command log: every command the window ran, every error, and every change an
// agent made while the window was open, newest at the bottom.
class CommandLogDialog final : public juce::Component, private CommandRunner::Listener {
 public:
  explicit CommandLogDialog(Shell& shell);
  ~CommandLogDialog() override;

  void resized() override;

 private:
  void commandReported(const CommandRunner::LogEntry& entry) override;
  static juce::String format(const CommandRunner::LogEntry& entry);

  Shell& shell_;
  juce::TextEditor text_;
};

}  // namespace maxdaw::ui
