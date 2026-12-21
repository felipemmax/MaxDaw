#include "ui/mixer/MixerPane.h"

#include <algorithm>

#include "ui/Theme.h"

namespace maxdaw::ui {

MixerPane::MixerPane(Shell& shell) : shell_(shell), master_(shell, kMasterId) {
  viewport_.setViewedComponent(&stripHolder_, false);
  viewport_.setScrollBarsShown(false, true);
  viewport_.setScrollBarThickness(10);
  addAndMakeVisible(viewport_);
  addAndMakeVisible(master_);
  shell_.session().addListener(this);
  shell_.state.addListener(this);
  shell_.monitor.addListener(this);
  rebuild();
}

MixerPane::~MixerPane() {
  cancelPendingUpdate();
  shell_.monitor.removeListener(this);
  shell_.state.removeListener(this);
  shell_.session().removeListener(this);
}

void MixerPane::projectChanged(const ChangeSet& changes, const Project&) {
  if (changes.reset || changes.structure) {
    triggerAsyncUpdate();
    return;
  }
  if (changes.settings) master_.refresh();
  // Comment marks: a comment changed, or a clip that comments hang on was removed.
  if (changes.comments || (!changes.clips.empty() && !shell_.project().comments.empty())) {
    for (auto& strip : strips_) strip->refresh();
    master_.refresh();
    return;
  }
  if (changes.tracks.empty()) return;
  // A rename also changes the output menus and send labels of the other strips.
  for (auto& strip : strips_) strip->refresh();
}

void MixerPane::selectionChanged() {
  for (auto& strip : strips_) strip->repaint();
}

void MixerPane::metersUpdated() {
  if (!isShowing()) return;
  for (auto& strip : strips_) strip->feedMeter(shell_.monitor.levels(strip->id()));
  master_.feedMeter(shell_.monitor.levels(kMasterId));
}

void MixerPane::rebuild() {
  std::vector<std::unique_ptr<MixerStrip>> next;
  for (const auto& track : shell_.project().tracks) {
    auto existing = std::find_if(strips_.begin(), strips_.end(),
                                 [&](const auto& strip) { return strip != nullptr && strip->id() == track.id; });
    if (existing != strips_.end()) {
      (*existing)->refresh();
      next.push_back(std::move(*existing));
    } else {
      auto strip = std::make_unique<MixerStrip>(shell_, track.id);
      stripHolder_.addAndMakeVisible(*strip);
      next.push_back(std::move(strip));
    }
  }
  strips_ = std::move(next);
  master_.refresh();
  layoutStrips();
}

void MixerPane::layoutStrips() {
  const int height = std::max(0, viewport_.getHeight() - (viewport_.isHorizontalScrollBarShown() ? viewport_.getScrollBarThickness() : 0));
  stripHolder_.setSize(std::max(1, static_cast<int>(strips_.size()) * MixerStrip::kWidth), std::max(1, height));
  int x = 0;
  for (auto& strip : strips_) {
    strip->setBounds(x, 0, MixerStrip::kWidth, height);
    x += MixerStrip::kWidth;
  }
}

void MixerPane::paint(juce::Graphics& g) {
  g.fillAll(theme::background);
  if (strips_.empty()) {
    g.setColour(theme::textDim);
    g.setFont(theme::font(12.0f));
    g.drawText("No tracks yet", viewport_.getBounds().reduced(12), juce::Justification::centredLeft, true);
  }
}

void MixerPane::resized() {
  auto area = getLocalBounds();
  master_.setBounds(area.removeFromRight(MixerStrip::kWidth));
  area.removeFromRight(4);
  viewport_.setBounds(area);
  layoutStrips();
  // The scroll bar appears only once the holder is wider than the viewport, which
  // changes the height the strips may use.
  layoutStrips();
}

}  // namespace maxdaw::ui
