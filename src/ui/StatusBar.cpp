#include "ui/StatusBar.h"

#include "ui/Theme.h"

namespace maxdaw::ui {

namespace {
constexpr int kAgentAreaWidth = 420;
}

StatusBar::StatusBar(Shell& shell) : shell_(shell) {
  setOpaque(true);
  shell_.runner.addListener(this);
}

StatusBar::~StatusBar() {
  stopTimer();
  shell_.runner.removeListener(this);
}

void StatusBar::commandReported(const CommandRunner::LogEntry& entry) {
  if (entry.agent) {
    agentLabel_ = entry.text;
    ++agentCount_;
    agentGlow_ = 1.0f;
    startTimerHz(20);
  } else {
    message_ = entry.text;
    messageIsError_ = entry.error;
  }
  repaint();
}

void StatusBar::timerCallback() {
  // Bright for a moment, then fading to a dim "last activity" over a few seconds.
  agentGlow_ = std::max(0.0f, agentGlow_ - 0.02f);
  if (agentGlow_ <= 0.0f) stopTimer();
  repaint(getWidth() - kAgentAreaWidth, 0, kAgentAreaWidth, getHeight());
}

void StatusBar::mouseDown(const juce::MouseEvent&) {
  if (onClicked) onClicked();
}

void StatusBar::paint(juce::Graphics& g) {
  g.fillAll(theme::panel);
  g.setColour(theme::background);
  g.fillRect(0, 0, getWidth(), 1);

  auto area = getLocalBounds().withTrimmedTop(1).reduced(8, 0);
  auto agent = area.removeFromRight(std::min(kAgentAreaWidth, getWidth() / 2));

  g.setFont(theme::font(12.0f));
  g.setColour(messageIsError_ ? theme::record.brighter(0.25f) : theme::textDim);
  g.drawText(message_, area.withTrimmedRight(12), juce::Justification::centredLeft, true);

  // Agent activity: a lamp and the label of the latest outside change.
  const juce::Colour lamp = theme::solo;
  if (agentGlow_ > 0.0f) {
    g.setColour(lamp.withAlpha(0.22f * agentGlow_));
    g.fillRoundedRectangle(agent.toFloat().reduced(0.0f, 2.0f), 3.0f);
  }
  const auto dot = agent.removeFromLeft(18).toFloat().withSizeKeepingCentre(9.0f, 9.0f);
  g.setColour(agentCount_ == 0 ? theme::gridBar : lamp.withMultipliedBrightness(0.45f + 0.55f * agentGlow_));
  g.fillEllipse(dot);
  g.setColour(agentCount_ == 0 ? theme::textDim : theme::text.withAlpha(0.6f + 0.4f * agentGlow_));
  const juce::String text = agentCount_ == 0 ? juce::String("Agent: idle") : "Agent: " + agentLabel_;
  g.drawText(text, agent.withTrimmedLeft(2), juce::Justification::centredLeft, true);
}

}  // namespace maxdaw::ui
