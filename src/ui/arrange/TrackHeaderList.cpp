#include "ui/arrange/TrackHeaderList.h"

#include <algorithm>

#include "ui/Theme.h"
#include "ui/util/PluginRoutes.h"

namespace maxdaw::ui {

TrackHeaderList::TrackHeaderList(Shell& shell) : shell_(shell) {
  shell_.session().addListener(this);
  shell_.state.addListener(this);
  shell_.monitor.addListener(this);
  rebuild();
}

TrackHeaderList::~TrackHeaderList() {
  shell_.monitor.removeListener(this);
  shell_.state.removeListener(this);
  shell_.session().removeListener(this);
}

void TrackHeaderList::projectChanged(const ChangeSet& changes, const Project&) {
  if (changes.reset || changes.structure) {
    rebuild();
    return;
  }
  // Comment badges: a comment changed, or a clip that comments hang on was removed.
  if (changes.comments || (!changes.clips.empty() && !shell_.project().comments.empty())) {
    for (auto& header : headers_) header->refresh();
    return;
  }
  // A header also names the tracks whose instruments play into it.
  for (const auto& id : changes.tracks)
    for (auto& header : headers_)
      if (header->trackId() == id || playsInto(shell_.project(), id, header->trackId())) header->refresh();
}

void TrackHeaderList::selectionChanged() {
  for (auto& header : headers_) header->repaint();
}

void TrackHeaderList::viewChanged() { layout(); }

void TrackHeaderList::metersUpdated() {
  for (auto& header : headers_) header->feedMeter(shell_.monitor.levels(header->trackId()));
}

void TrackHeaderList::rebuild() {
  // Headers of tracks that still exist are kept (a control being dragged survives
  // an agent adding a track); the rest are created or dropped.
  std::vector<std::unique_ptr<TrackHeader>> next;
  for (const auto& track : shell_.project().tracks) {
    auto existing = std::find_if(headers_.begin(), headers_.end(),
                                 [&](const auto& header) { return header != nullptr && header->trackId() == track.id; });
    if (existing != headers_.end()) {
      (*existing)->refresh();
      next.push_back(std::move(*existing));
    } else {
      auto header = std::make_unique<TrackHeader>(shell_, track.id);
      header->onReorderDrag = [this](TrackHeader& h, const juce::MouseEvent& e) { reorderDrag(h, e); };
      header->onReorderEnd = [this](TrackHeader& h, const juce::MouseEvent& e) { reorderEnd(h, e); };
      addAndMakeVisible(*header);
      next.push_back(std::move(header));
    }
  }
  headers_ = std::move(next);
  insertionIndex_ = -1;
  layout();
  repaint();
}

void TrackHeaderList::layout() {
  const int height = shell_.state.trackHeight();
  int y = -shell_.state.scrollY();
  for (auto& header : headers_) {
    header->setBounds(0, y, getWidth(), height);
    y += height;
  }
}

void TrackHeaderList::resized() { layout(); }

void TrackHeaderList::paint(juce::Graphics& g) {
  g.fillAll(theme::background);
  if (headers_.empty()) {
    g.setColour(theme::textDim);
    g.setFont(theme::font(12.0f));
    g.drawFittedText("No tracks yet.\nDouble-click here or press Ctrl+T to add one.", getLocalBounds().reduced(12).removeFromTop(60),
                     juce::Justification::centredLeft, 3);
  }
}

void TrackHeaderList::paintOverChildren(juce::Graphics& g) {
  if (insertionIndex_ < 0) return;
  const int y = insertionIndex_ * shell_.state.trackHeight() - shell_.state.scrollY();
  g.setColour(theme::accent);
  g.fillRect(0, juce::jlimit(0, std::max(0, getHeight() - 3), y - 1), getWidth(), 3);
}

int TrackHeaderList::insertionIndexAt(int y) const {
  const int height = shell_.state.trackHeight();
  const int index = (y + shell_.state.scrollY() + height / 2) / height;
  return juce::jlimit(0, static_cast<int>(headers_.size()), index);
}

void TrackHeaderList::reorderDrag(TrackHeader& header, const juce::MouseEvent& e) {
  const int index = insertionIndexAt(header.getY() + e.y);
  if (index != insertionIndex_) {
    insertionIndex_ = index;
    repaint();
  }
}

void TrackHeaderList::reorderEnd(TrackHeader& header, const juce::MouseEvent& e) {
  const int insertion = insertionIndexAt(header.getY() + e.y);
  insertionIndex_ = -1;
  repaint();
  const std::string id = header.trackId();
  const int from = shell_.project().trackIndex(id);
  if (from < 0) return;
  // track.move takes the final position, i.e. the slot after the track left its own.
  const int to = insertion > from ? insertion - 1 : insertion;
  if (to != from) shell_.runner.run("track.move", json{{"id", id}, {"index", to}});
}

void TrackHeaderList::mouseDown(const juce::MouseEvent& e) {
  shell_.state.setFocus(UiState::Focus::Tracks);
  if (e.mods.isPopupMenu()) {
    Shell* s = &shell_;
    juce::PopupMenu menu;
    menu.addItem("Add track", [s] { s->runner.run("track.add"); });
    menu.showMenuAsync(juce::PopupMenu::Options());
  } else {
    shell_.state.setSelectedTracks({});
  }
}

void TrackHeaderList::mouseDoubleClick(const juce::MouseEvent&) { shell_.runner.run("track.add"); }

}  // namespace maxdaw::ui
