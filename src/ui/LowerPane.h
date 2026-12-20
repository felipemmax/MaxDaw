#pragma once

#include <functional>
#include <memory>

#include <juce_gui_basics/juce_gui_basics.h>

#include "ui/mixer/MixerPane.h"
#include "ui/pianoroll/PianoRoll.h"
#include "ui/util/Shell.h"
#include "ui/util/Widgets.h"

namespace maxdaw::ui {

// The pane under the arrange view: the mixer or the piano roll, chosen by tabs
// (UiState::lowerPane). Its top edge is a drag handle that resizes it.
class LowerPane final : public juce::Component, private UiState::Listener, private Session::Listener {
 public:
  explicit LowerPane(Shell& shell);
  ~LowerPane() override;

  // Called with the wanted change in height while the top edge is dragged.
  std::function<void(int deltaPixels)> onResizeDrag;

  juce::Component& mixer() { return mixer_; }
  // nullptr when the piano roll could not be created.
  juce::Component* pianoRoll() { return pianoRoll_.get(); }

  void paint(juce::Graphics&) override;
  void resized() override;
  void mouseDown(const juce::MouseEvent&) override;
  void mouseDrag(const juce::MouseEvent&) override;
  void mouseMove(const juce::MouseEvent&) override;

  static constexpr int kHeaderHeight = 26;

 private:
  void lowerPaneChanged() override;
  void projectChanged(const ChangeSet& changes, const Project& before) override;
  void updateTitle();

  Shell& shell_;
  FlatButton mixerTab_{"Mixer"};
  FlatButton pianoTab_{"Piano Roll"};
  FlatButton close_;
  juce::Label title_;
  MixerPane mixer_;
  std::unique_ptr<PianoRoll> pianoRoll_;
  int dragStartY_ = 0;
  bool resizing_ = false;
};

}  // namespace maxdaw::ui
