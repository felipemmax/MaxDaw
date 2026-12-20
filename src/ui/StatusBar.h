#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include "ui/util/Shell.h"

namespace maxdaw::ui {

// Bottom line of the window. Left: the last command the window ran, or its error.
// Right: the agent activity indicator, which flashes with the label of every change
// that came from outside the window (CLI / MCP), so the human sees what the agent does.
class StatusBar final : public juce::Component, private CommandRunner::Listener, private juce::Timer {
 public:
  explicit StatusBar(Shell& shell);
  ~StatusBar() override;

  void paint(juce::Graphics&) override;
  void mouseDown(const juce::MouseEvent&) override;

  // Opens the command log (the status bar only shows the last line).
  std::function<void()> onClicked;

 private:
  void commandReported(const CommandRunner::LogEntry& entry) override;
  void timerCallback() override;

  Shell& shell_;
  juce::String message_ = "Ready";
  bool messageIsError_ = false;
  juce::String agentLabel_;
  int agentCount_ = 0;
  float agentGlow_ = 0.0f;
};

}  // namespace maxdaw::ui
