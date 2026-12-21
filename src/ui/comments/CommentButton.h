#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

namespace maxdaw::ui {

// A small button with a speech bubble: dim when nothing was said about its subject,
// coloured with a count when there are open comments. Never takes keyboard focus.
class CommentButton final : public juce::Button {
 public:
  CommentButton();
  void setComments(int count, juce::Colour colour);

 private:
  void paintButton(juce::Graphics&, bool highlighted, bool down) override;
  int count_ = 0;
  juce::Colour colour_;
};

}  // namespace maxdaw::ui
