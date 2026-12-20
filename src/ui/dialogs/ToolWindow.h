#pragma once

#include <functional>
#include <memory>

#include <juce_gui_basics/juce_gui_basics.h>

namespace maxdaw::ui {

// A non-modal window for a dialog (device settings, plugin browser, render...). The
// main window stays usable, and agents keep editing, while one is open. The owner
// deletes it when onClose fires (close button or Escape).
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
