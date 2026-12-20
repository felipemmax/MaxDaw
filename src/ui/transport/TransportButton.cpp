#include "ui/transport/TransportButton.h"

#include "ui/Theme.h"

namespace maxdaw::ui {

TransportButton::TransportButton(Icon icon, const juce::String& tooltip, juce::Colour activeColour)
    : juce::Button(tooltip), icon_(icon), activeColour_(activeColour) {
  setTooltip(tooltip);
  setWantsKeyboardFocus(false);
  setMouseClickGrabsKeyboardFocus(false);
}

void TransportButton::setActive(bool active) {
  if (active == active_) return;
  active_ = active;
  repaint();
}

void TransportButton::paintButton(juce::Graphics& g, bool highlighted, bool down) {
  const auto bounds = getLocalBounds().toFloat().reduced(1.0f);
  juce::Colour fill = theme::panelRaised;
  if (down)
    fill = fill.brighter(0.25f);
  else if (highlighted)
    fill = fill.brighter(0.1f);
  g.setColour(fill);
  g.fillRoundedRectangle(bounds, 4.0f);
  if (active_) {
    g.setColour(activeColour_.withAlpha(0.25f));
    g.fillRoundedRectangle(bounds, 4.0f);
    g.setColour(activeColour_);
    g.drawRoundedRectangle(bounds.reduced(0.5f), 4.0f, 1.2f);
  }

  const juce::Colour ink = active_ ? activeColour_.brighter(0.3f) : theme::text;
  const auto box = bounds.withSizeKeepingCentre(14.0f, 14.0f);
  g.setColour(ink);
  juce::Path path;
  switch (icon_) {
    case Icon::Home:
      g.fillRect(box.getX(), box.getY(), 2.5f, box.getHeight());
      path.addTriangle(box.getRight(), box.getY(), box.getRight(), box.getBottom(), box.getX() + 3.5f, box.getCentreY());
      g.fillPath(path);
      break;
    case Icon::Play:
      path.addTriangle(box.getX() + 1.5f, box.getY(), box.getX() + 1.5f, box.getBottom(), box.getRight(), box.getCentreY());
      g.fillPath(path);
      break;
    case Icon::Stop:
      g.fillRect(box.reduced(1.0f));
      break;
    case Icon::Record:
      g.setColour(active_ ? activeColour_.brighter(0.2f) : theme::record);
      g.fillEllipse(box.reduced(0.5f));
      break;
    case Icon::Loop: {
      const auto ring = box.expanded(1.5f, -1.5f);
      g.drawRoundedRectangle(ring, 4.5f, 1.8f);
      path.addTriangle(ring.getCentreX() - 1.0f, ring.getY() - 3.5f, ring.getCentreX() - 1.0f, ring.getY() + 3.5f,
                       ring.getCentreX() + 4.0f, ring.getY());
      g.fillPath(path);
      break;
    }
    case Icon::Metronome: {
      path.startNewSubPath(box.getX() + 2.0f, box.getBottom());
      path.lineTo(box.getX() + 5.0f, box.getY());
      path.lineTo(box.getRight() - 5.0f, box.getY());
      path.lineTo(box.getRight() - 2.0f, box.getBottom());
      path.closeSubPath();
      g.strokePath(path, juce::PathStrokeType(1.5f));
      g.drawLine(box.getCentreX(), box.getBottom() - 2.0f, box.getRight() - 1.0f, box.getY() + 2.0f, 1.5f);
      break;
    }
  }
}

}  // namespace maxdaw::ui
