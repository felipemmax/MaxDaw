#include "ui/dialogs/PluginBrowserDialog.h"

#include "ui/Theme.h"
#include "ui/dialogs/ToolWindow.h"
#include "ui/util/UiText.h"

namespace maxdaw::ui {

PluginBrowserDialog::PluginBrowserDialog(Shell& shell) : shell_(shell) {
  search_.setTextToShowWhenEmpty("Search name or vendor...", theme::textDim);
  search_.setFont(theme::font(14.0f));
  search_.onTextChange = [this] { reload(); };
  addAndMakeVisible(search_);

  kind_.addItem("All", 1);
  kind_.addItem("Instruments", 2);
  kind_.addItem("Effects", 3);
  kind_.setSelectedId(1, juce::dontSendNotification);
  kind_.onChange = [this] { reload(); };
  addAndMakeVisible(kind_);

  list_.setModel(this);
  list_.setRowHeight(22);
  list_.setOutlineThickness(1);
  addAndMakeVisible(list_);

  add_.onClick = [this] { addToTrack(list_.getSelectedRow()); };
  scan_.onClick = [this] { scan(false); };
  rescan_.onClick = [this] { scan(true); };
  scan_.setTooltip("Looks for plugins that are not in the cache yet");
  rescan_.setTooltip("Scans every plugin file again; this can take minutes");
  for (auto* button : {&add_, &scan_, &rescan_}) addAndMakeVisible(button);

  styleDialogStatus(status_);
  addAndMakeVisible(status_);
  progress_.setPercentageDisplay(false);
  addChildComponent(progress_);

  shell_.state.addListener(this);
  shell_.session().addListener(this);
  setSize(640, 480);
  reload();
}

PluginBrowserDialog::~PluginBrowserDialog() {
  shell_.session().removeListener(this);
  shell_.state.removeListener(this);
}

void PluginBrowserDialog::paint(juce::Graphics& g) { g.fillAll(theme::panel); }

void PluginBrowserDialog::resized() {
  auto area = getLocalBounds().reduced(12);
  auto top = area.removeFromTop(26);
  kind_.setBounds(top.removeFromRight(130));
  top.removeFromRight(8);
  search_.setBounds(top);
  area.removeFromTop(8);
  auto bottom = area.removeFromBottom(26);
  add_.setBounds(bottom.removeFromLeft(110));
  rescan_.setBounds(bottom.removeFromRight(130));
  bottom.removeFromRight(6);
  scan_.setBounds(bottom.removeFromRight(150));
  area.removeFromBottom(8);
  auto statusRow = area.removeFromBottom(20);
  progress_.setBounds(statusRow.removeFromRight(160).reduced(0, 3));
  statusRow.removeFromRight(8);
  status_.setBounds(statusRow);
  area.removeFromBottom(6);
  list_.setBounds(area);
}

void PluginBrowserDialog::reload() {
  const juce::String kind = kind_.getSelectedId() == 2 ? "instrument" : (kind_.getSelectedId() == 3 ? "effect" : "");
  entries_ = shell_.catalog.plugins(kind, search_.getText().trim());
  list_.updateContent();
  list_.deselectAllRows();
  list_.repaint();
  if (!scanning_) status_.setText(juce::String(static_cast<int>(entries_.size())) + " plugin(s)", juce::dontSendNotification);
  updateButtons();
}

void PluginBrowserDialog::updateButtons() {
  const Project& project = shell_.project();
  const Track* track = project.findTrack(shell_.state.primaryTrack(project));
  const int row = list_.getSelectedRow();
  add_.setEnabled(track != nullptr && row >= 0 && row < static_cast<int>(entries_.size()));
  add_.setTooltip(track != nullptr ? "Add to '" + toJuce(track->name) + "'" : juce::String("Select a track in the main window first"));
  scan_.setEnabled(!scanning_);
  rescan_.setEnabled(!scanning_);
}

void PluginBrowserDialog::paintListBoxItem(int row, juce::Graphics& g, int width, int height, bool selected) {
  if (row < 0 || row >= static_cast<int>(entries_.size())) return;
  const PluginEntry& entry = entries_[static_cast<std::size_t>(row)];
  if (selected)
    g.fillAll(theme::accent.withAlpha(0.45f));
  else if (row % 2 == 1)
    g.fillAll(theme::laneAlt);
  auto area = juce::Rectangle<int>(0, 0, width, height).reduced(8, 0);
  g.setFont(theme::font(11.0f));
  g.setColour(theme::textDim);
  g.drawText(entry.format.toUpperCase(), area.removeFromRight(60), juce::Justification::centredRight, true);
  g.setColour(entry.kind == "instrument" ? theme::solo : theme::textDim);
  g.drawText(entry.kind, area.removeFromRight(80), juce::Justification::centredLeft, true);
  g.setColour(theme::textDim);
  g.setFont(theme::font(12.0f));
  g.drawText(entry.vendor, area.removeFromRight(160), juce::Justification::centredLeft, true);
  g.setColour(theme::text);
  g.setFont(theme::font(13.0f));
  g.drawText(entry.name, area, juce::Justification::centredLeft, true);
}

void PluginBrowserDialog::addToTrack(int row) {
  if (row < 0 || row >= static_cast<int>(entries_.size())) return;
  const Project& project = shell_.project();
  const std::string trackId = shell_.state.primaryTrack(project);
  if (trackId.empty()) {
    shell_.runner.report("Select a track to put the plugin on", true);
    return;
  }
  const PluginEntry& entry = entries_[static_cast<std::size_t>(row)];
  if (entry.kind == "instrument")
    actions::setInstrument(shell_, trackId, entry.id);
  else
    actions::addFx(shell_, trackId, entry.id);
}

void PluginBrowserDialog::scan(bool everything) {
  if (scanning_) return;
  scanning_ = true;
  progress_.setVisible(true);
  status_.setText(everything ? "Rescanning every plugin (this can take minutes)..." : "Scanning for new plugins...",
                  juce::dontSendNotification);
  updateButtons();
  juce::Component::SafePointer<PluginBrowserDialog> self(this);
  shell_.runner.runAsync("plugin.scan", json{{"rescan", everything}}, [self](std::optional<json> result, juce::String error) {
    if (self == nullptr) return;
    self->scanning_ = false;
    self->progress_.setVisible(false);
    self->reload();
    juce::String text;
    if (!result) {
      text = "Scan failed: " + error;
    } else {
      text = "Scan finished";
      // Show whichever counters the scan reports, without depending on their names.
      if (result->is_object())
        for (auto it = result->begin(); it != result->end(); ++it)
          if (it->is_number()) text += "  -  " + toJuce(it.key()) + ": " + toJuce(it->dump());
    }
    self->status_.setText(text, juce::dontSendNotification);
  });
}

}  // namespace maxdaw::ui
