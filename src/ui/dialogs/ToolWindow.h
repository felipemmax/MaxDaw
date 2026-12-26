#pragma once

#include <functional>
#include <memory>

#include <juce_gui_basics/juce_gui_basics.h>

namespace maxdaw::ui {

// The content of a dialog that has to ask a slow command for what it shows.
class ToolContent : public juce::Component {
 public:
  // Asks again: the dialog was opened when it was open already.
  virtual void refresh() = 0;
  // It does not show the answer yet. ui.showDialog waits, so that a picture taken next is
  // not one of an empty dialog.
  virtual bool isLoading() const = 0;
  // The smallest size at which everything in it can be read.
  virtual juce::Point<int> minimumSize() const = 0;
};

// A non-modal window for a dialog (device settings, plugin browser, render...). The
// main window stays usable, and agents keep editing, while one is open. The owner
// shows it, and deletes it when onClose fires (close button or Escape).
class ToolWindow final : public juce::DocumentWindow {
 public:
  ToolWindow(const juce::String& title, std::unique_ptr<juce::Component> content, juce::Component* centreAround,
             bool resizable);

  std::function<void()> onClose;

  void closeButtonPressed() override;
  bool keyPressed(const juce::KeyPress& key) override;
};

// Shared look of the dialogs' captions and fields.
void styleDialogCaption(juce::Label& label, const juce::String& text);
void styleDialogStatus(juce::Label& label);

}  // namespace maxdaw::ui
