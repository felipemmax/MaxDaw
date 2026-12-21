#include "ui/LowerPane.h"

#include <algorithm>

#include "ui/Theme.h"
#include "ui/util/UiText.h"

namespace maxdaw::ui {

namespace {
constexpr int kGripHeight = 5;
}

LowerPane::LowerPane(Shell& shell) : shell_(shell), mixer_(shell), comments_(shell) {
  mixerTab_.onClick = [this] { shell_.state.setLowerPane(Pane::Mixer); };
  pianoTab_.onClick = [this] { shell_.state.setLowerPane(Pane::PianoRoll); };
  commentsTab_.onClick = [this] { shell_.state.setLowerPane(Pane::Comments); };
  commentsTab_.setTooltip("Comments: requests and notes anchored to exact places of the song (Ctrl+Shift+C)");
  close_.setButtonText(juce::String::fromUTF8("\xc3\x97"));
  close_.setTooltip("Hide this pane");
  close_.onClick = [this] { shell_.state.setLowerPane(Pane::None); };
  title_.setFont(theme::font(12.0f));
  title_.setColour(juce::Label::textColourId, theme::textDim);
  title_.setInterceptsMouseClicks(false, false);
  for (juce::Component* c : {static_cast<juce::Component*>(&mixerTab_), static_cast<juce::Component*>(&pianoTab_),
                             static_cast<juce::Component*>(&commentsTab_), static_cast<juce::Component*>(&close_),
                             static_cast<juce::Component*>(&title_)})
    addAndMakeVisible(c);
  addChildComponent(mixer_);
  addChildComponent(comments_);

  try {
    pianoRoll_ = createPianoRoll(shell_.context, &shell_);
  } catch (const std::exception& error) {
    shell_.runner.report(juce::String("Piano roll unavailable: ") + juce::String::fromUTF8(error.what()), true);
  }
  if (pianoRoll_ != nullptr) addChildComponent(*pianoRoll_);

  shell_.state.addListener(this);
  shell_.session().addListener(this);
  updateCommentsTab();
  lowerPaneChanged();
}

LowerPane::~LowerPane() {
  shell_.session().removeListener(this);
  shell_.state.removeListener(this);
}

void LowerPane::lowerPaneChanged() {
  const Pane pane = shell_.state.lowerPane();
  mixer_.setVisible(pane == Pane::Mixer);
  comments_.setVisible(pane == Pane::Comments);
  if (pianoRoll_ != nullptr) {
    pianoRoll_->setVisible(pane == Pane::PianoRoll);
    if (pianoRoll_->clipId() != shell_.state.openClip()) pianoRoll_->setClip(shell_.state.openClip());
  }
  if (pane == Pane::Comments) commentActivity_ = false;
  const auto tabColour = [pane](Pane tab) { return pane == tab ? theme::accent.darker(0.3f) : theme::panelRaised; };
  mixerTab_.setColour(juce::TextButton::buttonColourId, tabColour(Pane::Mixer));
  pianoTab_.setColour(juce::TextButton::buttonColourId, tabColour(Pane::PianoRoll));
  commentsTab_.setColour(juce::TextButton::buttonColourId, tabColour(Pane::Comments));
  updateTitle();
  resized();
  repaint();
}

void LowerPane::projectChanged(const ChangeSet& changes, const Project&) {
  if (changes.reset || changes.structure || !changes.clips.empty() || !changes.tracks.empty()) updateTitle();
  if (changes.reset || changes.comments) updateCommentsTab();
}

void LowerPane::flagCommentActivity() {
  if (shell_.state.lowerPane() == Pane::Comments && isShowing()) return;
  commentActivity_ = true;
  repaint();
}

void LowerPane::updateCommentsTab() {
  int open = 0;
  for (const auto& comment : shell_.project().comments)
    if (comment.isOpen()) ++open;
  commentsTab_.setButtonText(open > 0 ? "Comments (" + juce::String(open) + ")" : juce::String("Comments"));
  resized();
}

void LowerPane::updateTitle() {
  juce::String text;
  if (shell_.state.lowerPane() == Pane::PianoRoll) {
    const auto ref = shell_.project().findClip(shell_.state.openClip());
    if (ref)
      text = toJuce(ref.track->name) + "  /  " + toJuce(ref.clip->name.empty() ? ref.clip->id : ref.clip->name);
    else
      text = "Double-click a MIDI clip in the arrange view to edit it here";
  }
  title_.setText(text, juce::dontSendNotification);
}

void LowerPane::paint(juce::Graphics& g) {
  g.fillAll(theme::background);
  g.setColour(theme::panel);
  g.fillRect(0, 0, getWidth(), kHeaderHeight);
  g.setColour(theme::gridBar);
  g.fillRect(0, 0, getWidth(), 1);
  g.setColour(theme::gridBeat);
  g.fillRect(getWidth() / 2 - 14, 2, 28, 2);
  if (shell_.state.lowerPane() == Pane::PianoRoll && pianoRoll_ == nullptr) {
    g.setColour(theme::textDim);
    g.setFont(theme::font(13.0f));
    g.drawText("The piano roll is not available in this build.", getLocalBounds().withTrimmedTop(kHeaderHeight),
               juce::Justification::centred, true);
  }
}

void LowerPane::paintOverChildren(juce::Graphics& g) {
  if (!commentActivity_) return;
  // A violet dot on the tab: an agent answered one of your comments.
  const auto tab = commentsTab_.getBounds().toFloat();
  const auto dot = juce::Rectangle<float>(tab.getRight() - 6.0f, tab.getY() - 2.0f, 8.0f, 8.0f);
  g.setColour(theme::panel);
  g.fillEllipse(dot.expanded(1.5f));
  g.setColour(theme::commentHuman);
  g.fillEllipse(dot);
}

void LowerPane::resized() {
  auto area = getLocalBounds();
  auto header = area.removeFromTop(kHeaderHeight).withTrimmedTop(kGripHeight).reduced(6, 1);
  mixerTab_.setBounds(header.removeFromLeft(64));
  header.removeFromLeft(4);
  pianoTab_.setBounds(header.removeFromLeft(84));
  header.removeFromLeft(4);
  const int commentsWidth =
      juce::GlyphArrangement::getStringWidthInt(theme::font(13.0f), commentsTab_.getButtonText()) + 22;
  commentsTab_.setBounds(header.removeFromLeft(std::max(84, commentsWidth)));
  close_.setBounds(header.removeFromRight(24));
  header.removeFromLeft(12);
  title_.setBounds(header);
  mixer_.setBounds(area);
  comments_.setBounds(area);
  if (pianoRoll_ != nullptr) pianoRoll_->setBounds(area);
}

void LowerPane::mouseMove(const juce::MouseEvent& e) {
  setMouseCursor(e.y < kGripHeight + 2 ? juce::MouseCursor::UpDownResizeCursor : juce::MouseCursor::NormalCursor);
}

void LowerPane::mouseDown(const juce::MouseEvent& e) {
  resizing_ = e.y < kHeaderHeight;
  dragStartY_ = e.getScreenY();
}

void LowerPane::mouseDrag(const juce::MouseEvent& e) {
  if (!resizing_ || !onResizeDrag) return;
  const int delta = dragStartY_ - e.getScreenY();
  if (delta == 0) return;
  dragStartY_ = e.getScreenY();
  onResizeDrag(delta);
}

}  // namespace maxdaw::ui
