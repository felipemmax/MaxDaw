#include "ui/dialogs/ToolWindow.h"

#include "ui/Theme.h"

namespace maxdaw::ui {

ToolWindow::ToolWindow(const juce::String& title, std::unique_ptr<juce::Component> content, juce::Component* centreAround,
                       bool resizable)
    : juce::DocumentWindow(title, theme::panel, juce::DocumentWindow::closeButton) {
  setUsingNativeTitleBar(true);
  setResizable(resizable, false);
  const int width = content->getWidth();
  const int height = content->getHeight();
  const auto* loading = dynamic_cast<const ToolContent*>(content.get());
  const juce::Point<int> smallest = loading != nullptr ? loading->minimumSize() : juce::Point<int>(420, 300);
  setContentOwned(content.release(), true);
  if (resizable) setResizeLimits(std::min(width, smallest.x), std::min(height, smallest.y), 4000, 3000);
  centreAroundComponent(centreAround, getWidth(), getHeight());
}

void ToolWindow::closeButtonPressed() {
  if (onClose) onClose();
}

bool ToolWindow::keyPressed(const juce::KeyPress& key) {
  if (key == juce::KeyPress::escapeKey) {
    closeButtonPressed();
    return true;
  }
  return juce::DocumentWindow::keyPressed(key);
}

void styleDialogCaption(juce::Label& label, const juce::String& text) {
  label.setText(text, juce::dontSendNotification);
  label.setFont(theme::font(13.0f));
  label.setColour(juce::Label::textColourId, theme::textDim);
  label.setJustificationType(juce::Justification::centredLeft);
}

void styleDialogStatus(juce::Label& label) {
  label.setFont(theme::font(12.0f));
  label.setColour(juce::Label::textColourId, theme::textDim);
  label.setJustificationType(juce::Justification::centredLeft);
  label.setMinimumHorizontalScale(1.0f);
}

}  // namespace maxdaw::ui
