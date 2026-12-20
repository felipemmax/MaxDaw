#pragma once

#include <functional>
#include <string>

#include <juce_gui_basics/juce_gui_basics.h>

#include "ui/util/Shell.h"
#include "ui/util/Widgets.h"

namespace maxdaw::ui {

// "Save current instrument as...": stores the sound loaded in a plugin slot in the
// instrument library (instrument.save), with the tags and description that let an
// agent find it later by name.
class SaveInstrumentDialog final : public juce::Component {
 public:
  SaveInstrumentDialog(Shell& shell, std::string slotId);

  // Called after a successful save, so the owner can close the window.
  std::function<void()> onSaved;

  void paint(juce::Graphics&) override;
  void resized() override;

 private:
  void save();

  Shell& shell_;
  std::string slotId_;
  juce::Label pluginInfo_, nameCaption_, categoryCaption_, tagsCaption_, descriptionCaption_, status_;
  juce::TextEditor name_, tags_, description_;
  juce::ComboBox category_;
  juce::ToggleButton overwrite_{"Replace an entry with the same name"};
  FlatButton save_{"Save"};
};

}  // namespace maxdaw::ui
