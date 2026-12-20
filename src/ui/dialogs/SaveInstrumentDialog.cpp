#include "ui/dialogs/SaveInstrumentDialog.h"

#include "ui/Theme.h"
#include "ui/dialogs/ToolWindow.h"
#include "ui/util/UiText.h"

namespace maxdaw::ui {

SaveInstrumentDialog::SaveInstrumentDialog(Shell& shell, std::string slotId) : shell_(shell), slotId_(std::move(slotId)) {
  styleDialogStatus(pluginInfo_);
  styleDialogCaption(nameCaption_, "Name");
  styleDialogCaption(categoryCaption_, "Category");
  styleDialogCaption(tagsCaption_, "Tags");
  styleDialogCaption(descriptionCaption_, "Description");
  styleDialogStatus(status_);

  const auto ref = shell_.project().findSlot(slotId_);
  if (ref) {
    juce::String info = "Plugin: " + toJuce(ref.slot->plugin);
    if (ref.track != nullptr) info += "   on track '" + toJuce(ref.track->name) + "'";
    pluginInfo_.setText(info, juce::dontSendNotification);
    name_.setText(slotDisplayName(*ref.slot), juce::dontSendNotification);
  } else {
    pluginInfo_.setText("This plugin slot no longer exists.", juce::dontSendNotification);
    save_.setEnabled(false);
  }

  category_.setEditableText(true);
  int id = 1;
  for (const char* category : {"keys", "bass", "drums", "guitar", "strings", "brass", "woodwinds", "synth", "vocal", "fx"})
    category_.addItem(category, id++);
  tags_.setTextToShowWhenEmpty("comma separated, e.g. piano, upright, soft", theme::textDim);
  description_.setMultiLine(true);
  description_.setReturnKeyStartsNewLine(true);
  description_.setTextToShowWhenEmpty("What it sounds like and what it suits", theme::textDim);
  save_.onClick = [this] { save(); };

  for (juce::Component* c :
       {static_cast<juce::Component*>(&pluginInfo_), static_cast<juce::Component*>(&nameCaption_),
        static_cast<juce::Component*>(&categoryCaption_), static_cast<juce::Component*>(&tagsCaption_),
        static_cast<juce::Component*>(&descriptionCaption_), static_cast<juce::Component*>(&status_),
        static_cast<juce::Component*>(&name_), static_cast<juce::Component*>(&tags_),
        static_cast<juce::Component*>(&description_), static_cast<juce::Component*>(&category_),
        static_cast<juce::Component*>(&overwrite_), static_cast<juce::Component*>(&save_)})
    addAndMakeVisible(c);
  setSize(500, 360);
}

void SaveInstrumentDialog::paint(juce::Graphics& g) { g.fillAll(theme::panel); }

void SaveInstrumentDialog::resized() {
  auto area = getLocalBounds().reduced(14, 12);
  pluginInfo_.setBounds(area.removeFromTop(20));
  area.removeFromTop(8);
  const auto row = [&](juce::Label& caption, juce::Component& field, int height) {
    auto line = area.removeFromTop(height);
    caption.setBounds(line.removeFromLeft(90).withHeight(26));
    field.setBounds(line);
    area.removeFromTop(7);
  };
  row(nameCaption_, name_, 26);
  row(categoryCaption_, category_, 26);
  row(tagsCaption_, tags_, 26);
  auto bottom = area.removeFromBottom(28);
  save_.setBounds(bottom.removeFromRight(100));
  bottom.removeFromRight(10);
  status_.setBounds(bottom);
  area.removeFromBottom(8);
  overwrite_.setBounds(area.removeFromBottom(22).withTrimmedLeft(90));
  area.removeFromBottom(6);
  row(descriptionCaption_, description_, area.getHeight());
}

void SaveInstrumentDialog::save() {
  const std::string name = toStd(name_.getText().trim());
  if (name.empty()) {
    status_.setText("Give the instrument a name.", juce::dontSendNotification);
    return;
  }
  json params = {{"slot", slotId_}, {"name", name}};
  if (category_.getText().trim().isNotEmpty()) params["category"] = toStd(category_.getText().trim());
  json tags = json::array();
  for (const auto& tag : juce::StringArray::fromTokens(tags_.getText(), ",;", ""))
    if (tag.trim().isNotEmpty()) tags.push_back(toStd(tag.trim()));
  if (!tags.empty()) params["tags"] = tags;
  if (description_.getText().trim().isNotEmpty()) params["description"] = toStd(description_.getText().trim());
  if (overwrite_.getToggleState()) params["overwrite"] = true;

  if (shell_.runner.run("instrument.save", params)) {
    if (onSaved) onSaved();
  } else {
    status_.setText("Could not save - see the status bar.", juce::dontSendNotification);
  }
}

}  // namespace maxdaw::ui
