#pragma once

#include <vector>

#include <juce_gui_basics/juce_gui_basics.h>

#include "ui/util/Shell.h"
#include "ui/util/Widgets.h"

namespace maxdaw::ui {

// Search the plugin catalogue (plugin.list), put a plugin on the selected track
// (track.setInstrument / fx.add) and run a scan (plugin.scan, on a worker thread).
class PluginBrowserDialog final : public juce::Component,
                                  private juce::ListBoxModel,
                                  private UiState::Listener,
                                  private Session::Listener {
 public:
  explicit PluginBrowserDialog(Shell& shell);
  ~PluginBrowserDialog() override;

  void paint(juce::Graphics&) override;
  void resized() override;

 private:
  int getNumRows() override { return static_cast<int>(entries_.size()); }
  void paintListBoxItem(int row, juce::Graphics&, int width, int height, bool selected) override;
  void listBoxItemDoubleClicked(int row, const juce::MouseEvent&) override { addToTrack(row); }
  void selectedRowsChanged(int) override { updateButtons(); }
  void selectionChanged() override { updateButtons(); }
  void projectChanged(const ChangeSet&, const Project&) override { updateButtons(); }

  void reload();
  void addToTrack(int row);
  void scan(bool everything);
  void updateButtons();

  Shell& shell_;
  juce::TextEditor search_;
  juce::ComboBox kind_;
  juce::ListBox list_;
  FlatButton add_{"Add to track"};
  FlatButton scan_{"Scan for new plugins"};
  FlatButton rescan_{"Rescan everything"};
  juce::Label status_;
  double progressValue_ = -1.0;
  juce::ProgressBar progress_{progressValue_};
  std::vector<PluginEntry> entries_;
  bool scanning_ = false;
};

}  // namespace maxdaw::ui
