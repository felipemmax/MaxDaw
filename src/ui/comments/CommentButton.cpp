#include "ui/comments/CommentButton.h"

#include "ui/Theme.h"
#include "ui/comments/CommentModel.h"

namespace maxdaw::ui {

CommentButton::CommentButton() : juce::Button("comment") {
  setWantsKeyboardFocus(false);
  setMouseClickGrabsKeyboardFocus(false);
}

void CommentButton::setComments(int count, juce::Colour colour) {
  if (count == count_ && colour == colour_) return;
  count_ = count;
  colour_ = colour;
  repaint();
}

void CommentButton::paintButton(juce::Graphics& g, bool highlighted, bool down) {
  const auto bounds = getLocalBounds().toFloat().reduced(0.5f);
  juce::Colour fill = theme::panelRaised;
  if (down)
    fill = fill.brighter(0.2f);
  else if (highlighted)
    fill = fill.brighter(0.08f);
  g.setColour(fill);
  g.fillRoundedRectangle(bounds, 3.0f);
  if (count_ > 0) {
    paintCommentBadge(g, bounds.reduced(2.0f, 4.0f), count_, colour_);
  } else {
    const auto glyph = bounds.withSizeKeepingCentre(12.0f, 11.0f);
    paintBubbleGlyph(g, glyph, highlighted ? theme::text : theme::textDim);
  }
}

}  // namespace maxdaw::ui
