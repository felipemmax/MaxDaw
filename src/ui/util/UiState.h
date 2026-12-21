#pragma once

#include <set>
#include <string>
#include <vector>

#include <juce_gui_basics/juce_gui_basics.h>

#include "core/model/Project.h"

namespace maxdaw::ui {

enum class Snap { Off, Bar, Half, Quarter, Eighth, Sixteenth, EighthTriplet, SixteenthTriplet };

const char* snapName(Snap snap);
// Grid step in quarter-note beats; 0 for Off and Bar.
double snapStep(Snap snap);
// `beat` moved to the nearest grid line (the grid restarts at every bar line).
double snapBeat(const Project& project, Snap snap, double beat);

enum class Pane { None, Mixer, PianoRoll, Comments };

// A range of beats chosen in the arrange view (drag over empty lanes, or Shift+drag in
// the ruler), optionally limited to some tracks. Comments are anchored to it; other
// features may use it later.
struct TimeSelection {
  double start = 0;
  double end = 0;
  std::vector<std::string> tracks;  // top to bottom; empty = no track (the whole project)
  bool empty() const { return end <= start; }
  bool operator==(const TimeSelection&) const = default;
};

// What the window is looking at: selection, zoom, scroll, the open clip. None of it
// is project state, and every id in it may go stale at any moment because agents
// edit the same project: prune() drops what no longer exists.
class UiState {
 public:
  struct Listener {
    virtual ~Listener() = default;
    virtual void selectionChanged() {}
    virtual void viewChanged() {}
    virtual void lowerPaneChanged() {}
  };

  enum class Focus { Tracks, Clips };

  // --- selection ---------------------------------------------------------------
  const std::set<std::string>& selectedTracks() const { return selectedTracks_; }
  const std::set<std::string>& selectedClips() const { return selectedClips_; }
  bool isTrackSelected(const std::string& id) const { return selectedTracks_.count(id) != 0; }
  bool isClipSelected(const std::string& id) const { return selectedClips_.count(id) != 0; }
  Focus focus() const { return focus_; }

  void selectTrack(const std::string& id, bool addToSelection = false);
  void toggleTrack(const std::string& id);
  void setSelectedTracks(std::set<std::string> ids);
  void setSelectedClips(std::set<std::string> ids);
  void selectClip(const std::string& id, bool addToSelection = false);
  void toggleClip(const std::string& id);
  void clearClipSelection();
  void setFocus(Focus focus) { focus_ = focus; }
  // The track new things go to: the first selected one that still exists.
  std::string primaryTrack(const Project& project) const;
  void prune(const Project& project);

  // Time selection. Changing it is a selection change (selectionChanged()).
  const TimeSelection& timeSelection() const { return timeSelection_; }
  void setTimeSelection(TimeSelection selection);
  void clearTimeSelection() { setTimeSelection({}); }

  // Resolved comments (done / won't do) are drawn in the arrange view only when this
  // is on; the comments panel has its own filter. A view change (viewChanged()).
  bool showResolvedComments() const { return showResolvedComments_; }
  void setShowResolvedComments(bool show);

  // --- timeline view -------------------------------------------------------------
  static constexpr double kMinPixelsPerBeat = 1.5;
  static constexpr double kMaxPixelsPerBeat = 480.0;
  static constexpr int kMinTrackHeight = 28;
  static constexpr int kMaxTrackHeight = 240;

  double pixelsPerBeat() const { return pixelsPerBeat_; }
  double scrollBeats() const { return scrollBeats_; }
  int trackHeight() const { return trackHeight_; }
  int scrollY() const { return scrollY_; }
  Snap snap() const { return snap_; }
  // Beat 0 sits a few pixels in from the left edge, so bar 1 and its marker are not
  // cut off by the track headers.
  static constexpr double kTimelinePad = 8.0;
  double beatToX(double beat) const { return (beat - scrollBeats_) * pixelsPerBeat_ + kTimelinePad; }
  double xToBeat(double x) const { return scrollBeats_ + (x - kTimelinePad) / pixelsPerBeat_; }

  void setPixelsPerBeat(double value, double anchorBeat, double anchorX);
  void setScrollBeats(double value);
  void setTrackHeight(int value);
  void setScrollY(int value);
  void setSnap(Snap snap);

  // --- lower pane ------------------------------------------------------------------
  Pane lowerPane() const { return lowerPane_; }
  // The clip the piano roll edits. prune() keeps it when the clip is deleted: the
  // piano roll then says the clip is gone, and shows it again when an undo restores
  // it. Loading another project forgets it (forgetOpenClip, called by the piano roll).
  const std::string& openClip() const { return openClip_; }
  void setLowerPane(Pane pane);
  void openClipInPianoRoll(const std::string& clipId);
  // Leaves the lower pane as it is.
  void forgetOpenClip();

  // Where the edit cursor is while the engine has no transport to ask.
  double fallbackCursor = 0;

  void addListener(Listener* listener) { listeners_.add(listener); }
  void removeListener(Listener* listener) { listeners_.remove(listener); }

 private:
  void selectionDidChange() { listeners_.call([](Listener& l) { l.selectionChanged(); }); }
  void viewDidChange() { listeners_.call([](Listener& l) { l.viewChanged(); }); }

  std::set<std::string> selectedTracks_;
  std::set<std::string> selectedClips_;
  TimeSelection timeSelection_;
  bool showResolvedComments_ = false;
  Focus focus_ = Focus::Tracks;
  double pixelsPerBeat_ = 24.0;
  double scrollBeats_ = 0;
  int trackHeight_ = 72;
  int scrollY_ = 0;
  Snap snap_ = Snap::Quarter;
  Pane lowerPane_ = Pane::None;
  std::string openClip_;
  juce::ListenerList<Listener> listeners_;
};

}  // namespace maxdaw::ui
