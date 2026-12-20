#pragma once

#include <memory>
#include <vector>

#include <juce_gui_basics/juce_gui_basics.h>

#include "ui/mixer/MixerStrip.h"
#include "ui/util/Shell.h"

namespace maxdaw::ui {

// One strip per track, scrolling sideways, with the master strip pinned on the right.
class MixerPane final : public juce::Component,
                        private Session::Listener,
                        private UiState::Listener,
                        private EngineMonitor::Listener,
                        private juce::AsyncUpdater {
 public:
  explicit MixerPane(Shell& shell);
  ~MixerPane() override;

  void paint(juce::Graphics&) override;
  void resized() override;

 private:
  void projectChanged(const ChangeSet& changes, const Project& before) override;
  void selectionChanged() override;
  void metersUpdated() override;
  // Strips are rebuilt asynchronously: a click on a strip may be what changed the
  // track list, and the strip must outlive its own callback.
  void handleAsyncUpdate() override { rebuild(); }
  void rebuild();
  void layoutStrips();

  Shell& shell_;
  juce::Viewport viewport_;
  juce::Component stripHolder_;
  std::vector<std::unique_ptr<MixerStrip>> strips_;
  MixerStrip master_;
};

}  // namespace maxdaw::ui
