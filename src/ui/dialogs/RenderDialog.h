#pragma once

#include <memory>

#include <juce_gui_basics/juce_gui_basics.h>

#include "ui/util/Shell.h"
#include "ui/util/Widgets.h"

namespace maxdaw::ui {

// Exports the song ("render" command, on a worker thread) and shows the measurements it
// returns: the same numbers an agent gets. While it runs, ExportOverlay is what the human
// sees, and this window steps aside.
class RenderDialog final : public juce::Component, private juce::Timer {
 public:
  explicit RenderDialog(Shell& shell);

  void paint(juce::Graphics&) override;
  void resized() override;

 private:
  void timerCallback() override { showDefaultFolder(); }
  void rangeChanged();
  // Where a file without a name goes: it changes when the project is saved or its media
  // folder is moved, both possible with this window open.
  void showDefaultFolder();
  juce::File defaultFolder() const;
  void browse();
  void render();
  static juce::String describe(const json& result, const Project& project);

  Shell& shell_;
  juce::Label rangeCaption_, startCaption_, endCaption_, formatCaption_, depthCaption_, tailCaption_, fileCaption_;
  juce::ComboBox range_, format_, depth_;
  juce::TextEditor start_, end_, tail_, file_;
  juce::ToggleButton stems_{"Stems: one file per track"};
  juce::ToggleButton normalize_{"Normalize"};
  juce::ToggleButton keepPrevious_{"Keep the previous version"};
  FlatButton browse_{"..."};
  FlatButton render_{"Export"};
  juce::TextEditor results_;
  juce::String shownFolder_;
  std::unique_ptr<juce::FileChooser> chooser_;
  bool rendering_ = false;
};

}  // namespace maxdaw::ui
