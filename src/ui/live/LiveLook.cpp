#include "ui/live/LiveLook.h"

namespace maxdaw::look {

namespace {
constexpr float kButtonCorner = 7.0f;
}

LiveLookAndFeel::LiveLookAndFeel() {
  setColour(juce::TextButton::buttonColourId, raised);
  setColour(juce::TextButton::textColourOffId, text);
  setColour(juce::TextButton::textColourOnId, text);
  setColour(juce::Label::textColourId, text);
  setColour(juce::TextEditor::backgroundColourId, night);
  setColour(juce::TextEditor::textColourId, text);
  setColour(juce::TextEditor::highlightColourId, violet.withAlpha(0.45f));
  setColour(juce::TextEditor::outlineColourId, cardEdge);
  setColour(juce::TextEditor::focusedOutlineColourId, violet);
  setColour(juce::CaretComponent::caretColourId, cyan);
  setColour(juce::ScrollBar::thumbColourId, raised.brighter(0.15f));
  setColour(juce::Slider::backgroundColourId, raised);
  setColour(juce::Slider::trackColourId, violet);
  setColour(juce::Slider::thumbColourId, text);
  setColour(juce::PopupMenu::backgroundColourId, card);
  setColour(juce::PopupMenu::textColourId, text);
  setColour(juce::PopupMenu::highlightedBackgroundColourId, raised);
  setColour(juce::PopupMenu::highlightedTextColourId, text);
}

void LiveLookAndFeel::drawButtonBackground(juce::Graphics& g, juce::Button& button, const juce::Colour& backgroundColour, bool highlighted, bool down) {
  juce::Colour fill = button.isEnabled() ? backgroundColour : backgroundColour.withMultipliedAlpha(0.45f);
  if (down || highlighted) fill = fill.brighter(down ? 0.22f : 0.10f);
  g.setColour(fill);
  g.fillRoundedRectangle(button.getLocalBounds().toFloat().reduced(0.5f), kButtonCorner);
}

void LiveLookAndFeel::fillTextEditorBackground(juce::Graphics& g, int width, int height, juce::TextEditor& editor) {
  g.setColour(editor.findColour(juce::TextEditor::backgroundColourId));
  g.fillRoundedRectangle(juce::Rectangle<int>(width, height).toFloat().reduced(0.5f), kButtonCorner);
}

void LiveLookAndFeel::drawTextEditorOutline(juce::Graphics& g, int width, int height, juce::TextEditor& editor) {
  const bool focused = editor.hasKeyboardFocus(true) && !editor.isReadOnly();
  g.setColour(editor.findColour(focused ? juce::TextEditor::focusedOutlineColourId : juce::TextEditor::outlineColourId));
  g.drawRoundedRectangle(juce::Rectangle<int>(width, height).toFloat().reduced(0.5f), kButtonCorner, focused ? 1.5f : 1.0f);
}

}  // namespace maxdaw::look
