#include "ui/mixer/StripRows.h"

#include "ui/Theme.h"
#include "ui/comments/CommentModel.h"

namespace maxdaw::ui {

void StripRows::setRows(std::vector<Row> rows) {
  rows_ = std::move(rows);
  repaint();
}

int StripRows::rowAt(int y) const {
  const int slot = y / kRowHeight;
  const int capacity = visibleRows();
  const int count = static_cast<int>(rows_.size());
  if (slot < 0 || slot >= capacity) return -2;
  if (count > capacity && slot == capacity - 1) return -1;
  return slot < count ? slot : -2;
}

void StripRows::paint(juce::Graphics& g) {
  g.setColour(theme::background);
  g.fillRoundedRectangle(getLocalBounds().toFloat(), 2.0f);
  const int capacity = visibleRows();
  const int count = static_cast<int>(rows_.size());
  g.setFont(theme::font(10.5f));
  for (int slot = 0; slot < capacity; ++slot) {
    const juce::Rectangle<int> area(0, slot * kRowHeight, getWidth(), kRowHeight);
    const bool overflow = count > capacity && slot == capacity - 1;
    if (!overflow && slot >= count) break;
    const int index = overflow ? -1 : slot;
    if (index == hovered_) {
      g.setColour(theme::panelRaised);
      g.fillRect(area.reduced(1, 0));
    }
    if (overflow) {
      auto textArea = area.reduced(4, 0);
      // The hidden rows' comment marks are not lost: one mark stands for them.
      for (int hidden = slot; hidden < count; ++hidden) {
        const Row& row = rows_[static_cast<std::size_t>(hidden)];
        if (row.comments == 0) continue;
        paintBubbleGlyph(g, textArea.removeFromRight(12).toFloat().withSizeKeepingCentre(10.0f, 9.0f), row.commentColour);
        break;
      }
      g.setColour(theme::textDim);
      g.drawText("+" + juce::String(count - capacity + 1) + " more...", textArea, juce::Justification::centredLeft, true);
      continue;
    }
    const Row& row = rows_[static_cast<std::size_t>(slot)];
    auto textArea = area.reduced(4, 0);
    if (row.comments > 0) {
      // A speech-bubble mark: someone left a remark about this plugin.
      const auto mark = textArea.removeFromRight(12).toFloat().withSizeKeepingCentre(10.0f, 9.0f);
      paintBubbleGlyph(g, mark, row.commentColour);
      textArea.removeFromRight(2);
    }
    if (row.mark.isNotEmpty()) {
      g.setColour(theme::accent);
      g.drawText(row.mark, textArea.removeFromRight(16), juce::Justification::centredRight, false);
      textArea.removeFromRight(2);
    }
    g.setColour(row.action ? theme::accent : (row.dimmed ? theme::textDim : theme::text));
    g.drawText(row.text, textArea, juce::Justification::centredLeft, true);
  }
}

void StripRows::mouseDown(const juce::MouseEvent& e) {
  const int row = rowAt(e.y);
  if (row != -2 && onRowClicked) onRowClicked(row, e);
}

void StripRows::mouseMove(const juce::MouseEvent& e) {
  const int row = rowAt(e.y);
  if (row != hovered_) {
    hovered_ = row;
    repaint();
  }
}

void StripRows::mouseExit(const juce::MouseEvent&) {
  hovered_ = -2;
  repaint();
}

}  // namespace maxdaw::ui
