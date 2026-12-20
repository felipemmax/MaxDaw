#include "ui/dialogs/CommandLogDialog.h"

#include "ui/Theme.h"

namespace maxdaw::ui {

CommandLogDialog::CommandLogDialog(Shell& shell) : shell_(shell) {
  text_.setMultiLine(true);
  text_.setReadOnly(true);
  text_.setScrollbarsShown(true);
  text_.setFont(juce::Font(juce::FontOptions(juce::Font::getDefaultMonospacedFontName(), 12.5f, juce::Font::plain)));
  text_.setColour(juce::TextEditor::backgroundColourId, theme::background);
  addAndMakeVisible(text_);

  juce::String all;
  for (const auto& entry : shell_.runner.log()) all << format(entry) << "\n";
  text_.setText(all, juce::dontSendNotification);
  text_.moveCaretToEnd();
  shell_.runner.addListener(this);
  setSize(760, 420);
}

CommandLogDialog::~CommandLogDialog() { shell_.runner.removeListener(this); }

void CommandLogDialog::resized() { text_.setBounds(getLocalBounds()); }

juce::String CommandLogDialog::format(const CommandRunner::LogEntry& entry) {
  const char* origin = entry.agent ? "agent " : (entry.error ? "ERROR " : "gui   ");
  return entry.time.formatted("%H:%M:%S") + "  " + origin + " " + entry.text;
}

void CommandLogDialog::commandReported(const CommandRunner::LogEntry& entry) {
  text_.moveCaretToEnd();
  text_.insertTextAtCaret(format(entry) + "\n");
}

}  // namespace maxdaw::ui
