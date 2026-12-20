#pragma once

#include <memory>
#include <string>
#include <vector>

#include <juce_gui_basics/juce_gui_basics.h>

#include "ui/util/Shell.h"

namespace maxdaw::ui {

// The FX chain of one track (or of the master) as a small popup: bypass, open the
// editor, reorder, remove, add. It shows the live chain: an agent adding an effect
// while the popup is open makes a row appear.
class FxChainPanel final : public juce::Component, private Session::Listener, private juce::AsyncUpdater {
 public:
  // `owner` is a track id or "master".
  FxChainPanel(Shell& shell, std::string owner);
  ~FxChainPanel() override;

  void paint(juce::Graphics&) override;
  void resized() override;

  static void show(Shell& shell, const std::string& owner, juce::Component* target);

 private:
  class Row;
  void projectChanged(const ChangeSet& changes, const Project& before) override;
  // Rows are rebuilt asynchronously: the change may come from a click on a row
  // that the rebuild is about to delete.
  void handleAsyncUpdate() override { rebuild(); }
  void rebuild();
  const std::vector<PluginSlot>* chain() const;

  Shell& shell_;
  std::string owner_;
  juce::Label title_;
  std::vector<std::unique_ptr<Row>> rows_;
  std::unique_ptr<juce::TextButton> add_;
};

}  // namespace maxdaw::ui
