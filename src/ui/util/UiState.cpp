#include "ui/util/UiState.h"

#include <algorithm>
#include <cmath>

#include "core/model/TempoMap.h"

namespace maxdaw::ui {

const char* snapName(Snap snap) {
  switch (snap) {
    case Snap::Off: return "Off";
    case Snap::Bar: return "Bar";
    case Snap::Half: return "1/2";
    case Snap::Quarter: return "1/4";
    case Snap::Eighth: return "1/8";
    case Snap::Sixteenth: return "1/16";
    case Snap::EighthTriplet: return "1/8T";
    case Snap::SixteenthTriplet: return "1/16T";
  }
  return "";
}

double snapStep(Snap snap) {
  switch (snap) {
    case Snap::Half: return 2.0;
    case Snap::Quarter: return 1.0;
    case Snap::Eighth: return 0.5;
    case Snap::Sixteenth: return 0.25;
    case Snap::EighthTriplet: return 1.0 / 3.0;
    case Snap::SixteenthTriplet: return 1.0 / 6.0;
    case Snap::Off:
    case Snap::Bar: break;
  }
  return 0.0;
}

double snapBeat(const Project& project, Snap snap, double beat) {
  beat = std::max(0.0, beat);
  if (snap == Snap::Off) return beat;
  const int bar = beatToBarPosition(project, beat).bar;
  const double barStart = barToBeat(project, bar);
  const double nextBar = barToBeat(project, bar + 1);
  if (snap == Snap::Bar) return (beat - barStart < nextBar - beat) ? barStart : nextBar;
  const double step = snapStep(snap);
  const double snapped = barStart + std::round((beat - barStart) / step) * step;
  return std::min(snapped, nextBar);
}

void UiState::selectTrack(const std::string& id, bool addToSelection) {
  if (!addToSelection) selectedTracks_.clear();
  selectedTracks_.insert(id);
  focus_ = Focus::Tracks;
  selectionDidChange();
}

void UiState::toggleTrack(const std::string& id) {
  if (selectedTracks_.erase(id) == 0) selectedTracks_.insert(id);
  focus_ = Focus::Tracks;
  selectionDidChange();
}

void UiState::setSelectedTracks(std::set<std::string> ids) {
  if (ids == selectedTracks_) return;
  selectedTracks_ = std::move(ids);
  selectionDidChange();
}

void UiState::setSelectedClips(std::set<std::string> ids) {
  if (ids == selectedClips_) return;
  selectedClips_ = std::move(ids);
  if (!selectedClips_.empty()) focus_ = Focus::Clips;
  selectionDidChange();
}

void UiState::selectClip(const std::string& id, bool addToSelection) {
  if (!addToSelection) selectedClips_.clear();
  selectedClips_.insert(id);
  focus_ = Focus::Clips;
  selectionDidChange();
}

void UiState::toggleClip(const std::string& id) {
  if (selectedClips_.erase(id) == 0) selectedClips_.insert(id);
  focus_ = Focus::Clips;
  selectionDidChange();
}

void UiState::clearClipSelection() {
  if (selectedClips_.empty()) return;
  selectedClips_.clear();
  selectionDidChange();
}

std::string UiState::primaryTrack(const Project& project) const {
  for (const auto& track : project.tracks)
    if (selectedTracks_.count(track.id) != 0) return track.id;
  return {};
}

void UiState::prune(const Project& project) {
  bool changed = false;
  for (auto it = selectedTracks_.begin(); it != selectedTracks_.end();) {
    if (project.findTrack(*it) == nullptr) {
      it = selectedTracks_.erase(it);
      changed = true;
    } else {
      ++it;
    }
  }
  for (auto it = selectedClips_.begin(); it != selectedClips_.end();) {
    if (!project.findClip(*it)) {
      it = selectedClips_.erase(it);
      changed = true;
    } else {
      ++it;
    }
  }
  auto& timeTracks = timeSelection_.tracks;
  const auto removed = std::remove_if(timeTracks.begin(), timeTracks.end(),
                                      [&](const std::string& id) { return project.findTrack(id) == nullptr; });
  if (removed != timeTracks.end()) {
    timeTracks.erase(removed, timeTracks.end());
    changed = true;
  }
  // openClip_ stays: a deleted clip comes back with an undo, and the piano roll shows
  // it again by itself.
  if (changed) selectionDidChange();
}

void UiState::setTimeSelection(TimeSelection selection) {
  if (selection.empty()) selection = {};
  if (selection == timeSelection_) return;
  timeSelection_ = std::move(selection);
  selectionDidChange();
}

void UiState::setShowResolvedComments(bool show) {
  if (show == showResolvedComments_) return;
  showResolvedComments_ = show;
  viewDidChange();
}

void UiState::setPixelsPerBeat(double value, double anchorBeat, double anchorX) {
  value = juce::jlimit(kMinPixelsPerBeat, kMaxPixelsPerBeat, value);
  if (value == pixelsPerBeat_) return;
  pixelsPerBeat_ = value;
  // Keep the beat under the anchor (the mouse, or the playhead) where it was.
  scrollBeats_ = std::max(0.0, anchorBeat - (anchorX - kTimelinePad) / pixelsPerBeat_);
  viewDidChange();
}

void UiState::setScrollBeats(double value) {
  value = std::max(0.0, value);
  if (value == scrollBeats_) return;
  scrollBeats_ = value;
  viewDidChange();
}

void UiState::setTrackHeight(int value) {
  value = juce::jlimit(kMinTrackHeight, kMaxTrackHeight, value);
  if (value == trackHeight_) return;
  trackHeight_ = value;
  viewDidChange();
}

void UiState::setScrollY(int value) {
  value = std::max(0, value);
  if (value == scrollY_) return;
  scrollY_ = value;
  viewDidChange();
}

void UiState::setSnap(Snap snap) {
  if (snap == snap_) return;
  snap_ = snap;
  viewDidChange();
}

void UiState::setLowerPane(Pane pane) {
  if (pane == lowerPane_) return;
  lowerPane_ = pane;
  listeners_.call([](Listener& l) { l.lowerPaneChanged(); });
}

void UiState::openClipInPianoRoll(const std::string& clipId) {
  openClip_ = clipId;
  lowerPane_ = Pane::PianoRoll;
  listeners_.call([](Listener& l) { l.lowerPaneChanged(); });
}

void UiState::forgetOpenClip() {
  if (openClip_.empty()) return;
  openClip_.clear();
  listeners_.call([](Listener& l) { l.lowerPaneChanged(); });
}

}  // namespace maxdaw::ui
