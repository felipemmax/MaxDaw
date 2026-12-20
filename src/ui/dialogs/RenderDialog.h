#pragma once

#include <memory>

#include <juce_gui_basics/juce_gui_basics.h>

#include "ui/util/Shell.h"
#include "ui/util/Widgets.h"

namespace maxdaw::ui {

// Offline render ("render" command, on a worker thread) and the measurements it
// returns: the same numbers an agent gets, shown to the human.
class RenderDialog final : public juce::Component {
 public:
  explicit RenderDialog(Shell& shell);

  void paint(juce::Graphics&) override;
  void resized() override;

 private:
  void rangeChanged();
  void browse();
  void render();
  static juce::String describe(const json& result);

  Shell& shell_;
  juce::Label rangeCaption_, startCaption_, endCaption_, formatCaption_, depthCaption_, tailCaption_, fileCaption_;
  juce::ComboBox range_, format_, depth_;
  juce::TextEditor start_, end_, tail_, file_;
  juce::ToggleButton stems_{"Stems: one file per track"};
  juce::ToggleButton normalize_{"Normalize"};
  FlatButton browse_{"..."};
  FlatButton render_{"Render"};
  juce::TextEditor results_;
  double progressValue_ = -1.0;
  juce::ProgressBar progress_{progressValue_};
  std::unique_ptr<juce::FileChooser> chooser_;
  bool rendering_ = false;
};

}  // namespace maxdaw::ui
