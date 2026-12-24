#pragma once

#include <functional>
#include <vector>

#include <juce_gui_basics/juce_gui_basics.h>

namespace maxdaw::ui {

// A compact list inside a mixer strip (FX slots, sends): a few text rows painted
// directly, each clickable. Rows that do not fit are folded into a last "+N more" row.
class StripRows final : public juce::Component {
 public:
  struct Row {
    juce::String text;
    bool dimmed = false;   // bypassed slot, or an action row such as "+ FX"
    bool action = false;   // "+ FX" / "+ Send"
    int comments = 0;      // open comments about this row's plugin slot
    juce::Colour commentColour;
    juce::String mark;     // a short note at the right end: "SC" for a connected sidechain
  };

  static constexpr int kRowHeight = 16;

  void setRows(std::vector<Row> rows);
  // `index` is the row in the list given to setRows; -1 for the "+N more" row.
  std::function<void(int index, const juce::MouseEvent&)> onRowClicked;

  void paint(juce::Graphics&) override;
  void mouseDown(const juce::MouseEvent&) override;
  void mouseMove(const juce::MouseEvent&) override;
  void mouseExit(const juce::MouseEvent&) override;

 private:
  int visibleRows() const { return std::max(1, getHeight() / kRowHeight); }
  // Row index for a y position, -1 for the overflow row, -2 for nothing.
  int rowAt(int y) const;

  std::vector<Row> rows_;
  int hovered_ = -2;
};

}  // namespace maxdaw::ui
