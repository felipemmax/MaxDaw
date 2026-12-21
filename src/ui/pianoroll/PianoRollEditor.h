#pragma once

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <juce_gui_basics/juce_gui_basics.h>

#include "ui/Theme.h"
#include "ui/comments/CommentButton.h"
#include "ui/comments/CommentMarks.h"
#include "ui/comments/CommentModel.h"
#include "ui/pianoroll/PianoRoll.h"
#include "ui/pianoroll/PianoRollModel.h"
#include "ui/util/UiState.h"

// The piano-roll component itself. Private to src/ui/pianoroll: the rest of the UI
// only sees PianoRoll.h. The class is split over several files by concern:
//
//   PianoRoll.cpp          construction, toolbar, layout, view (zoom/scroll), live sync
//   PianoRollPaint.cpp     painting of every pane
//   PianoRollInput.cpp     mouse and keyboard gestures (preview only, no project edits)
//   PianoRollEdit.cpp      everything that changes the project: one command per gesture
//   PianoRollComments.cpp  comments over the notes: which, where, their strip and menu
//
// It keeps no copy of the project. Every paint and every gesture looks the clip up
// in the session again, so what an agent writes while the editor is open is what
// the next frame shows.

namespace maxdaw::pianoroll {

// Colour roles the shared theme does not have (reported to the theme's owner).
namespace colours {
inline const juce::Colour whiteKey{0xffc6c9ce};
inline const juce::Colour blackKey{0xff1f2125};
inline const juce::Colour keyLine{0xff8d9198};
inline const juce::Colour keyText{0xff30343a};
inline const juce::Colour octaveLine{0xff3d4249};      // B/C boundary across the grid
inline const juce::Colour noteSelected{0xfffff1c9};    // fill of a selected note
inline const juce::Colour noteSelectedEdge{0xffffffff};
inline const juce::Colour outsideClip{0x66000000};     // shade over the area outside the clip
inline const juce::Colour editCursor{0xffe9b949};
inline const juce::Colour clipEnd{0xffe6e8eb};
inline const juce::Colour rubberBand{0xff4f9dde};
}  // namespace colours

// The order is the order of Editor::panes_. Comments is the strip under the ruler
// that holds the comments' flags.
enum class Pane { Corner, Ruler, Keys, Grid, Divider, LaneHeader, Lane, Comments };
enum class Tool { Select, Draw };
enum class LaneKind { Velocity, Modulation, Sustain, Expression, PitchBend };
enum class NotePart { None, Body, LeftEdge, RightEdge };

class Editor;

// A pane paints and handles the mouse by calling back into the editor, which owns
// all the state. There is no component per note.
class PaneComponent final : public juce::Component, public juce::TooltipClient {
 public:
  PaneComponent(Editor& editor, Pane pane);
  void paint(juce::Graphics& g) override;
  void mouseDown(const juce::MouseEvent& e) override;
  void mouseDrag(const juce::MouseEvent& e) override;
  void mouseUp(const juce::MouseEvent& e) override;
  void mouseMove(const juce::MouseEvent& e) override;
  void mouseExit(const juce::MouseEvent& e) override;
  void mouseDoubleClick(const juce::MouseEvent& e) override;
  void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override;
  juce::String getTooltip() override;

 private:
  Editor& editor_;
  Pane pane_;
};

class PlayheadLine final : public juce::Component {
 public:
  PlayheadLine() { setInterceptsMouseClicks(false, false); }
  void paint(juce::Graphics& g) override { g.fillAll(theme::playhead); }
};

class ToolbarLook;

class Editor final : public PianoRoll,
                     private Session::Listener,
                     private ui::UiState::Listener,
                     private juce::ScrollBar::Listener,
                     private juce::Timer {
 public:
  // `shell` may be null: see createPianoRoll.
  Editor(const UiContext& context, ui::Shell* shell);
  ~Editor() override;

  void setClip(const std::string& clipId) override;
  std::string clipId() const override { return clipId_; }

  // Without a shell (a snapshot) the editor has its own "show resolved comments".
  void setShowResolvedComments(bool show);
  // How many comments the editor draws for the open clip.
  int visibleCommentCount() const { return static_cast<int>(clipComments(false).size()); }

  // --- juce::Component ---------------------------------------------------------
  void paint(juce::Graphics& g) override;
  void resized() override;
  bool keyPressed(const juce::KeyPress& key) override;

  // --- called by the panes -------------------------------------------------------
  void paintPane(Pane pane, juce::Graphics& g);
  void paneMouseDown(Pane pane, const juce::MouseEvent& e);
  void paneMouseDrag(Pane pane, const juce::MouseEvent& e);
  void paneMouseUp(Pane pane, const juce::MouseEvent& e);
  void paneMouseMove(Pane pane, const juce::MouseEvent& e);
  void paneMouseExit(Pane pane);
  void paneDoubleClick(Pane pane, const juce::MouseEvent& e);
  void paneWheel(Pane pane, const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel);
  juce::String paneTooltip(Pane pane);

 private:
  // What a mouse gesture is doing. A gesture only changes this preview state; the
  // project is edited once, when the button is released.
  enum class Mode {
    None,
    RubberBand,
    Move,
    ResizeLeft,
    ResizeRight,
    Draw,
    Erase,
    ClipLength,
    EditCursor,
    TimeRange,  // a drag in the ruler or the comment strip: the window's time selection
    Keys,
    VelocityDrag,
    VelocityLine,
    ControllerDraw,
    ControllerErase,
    LaneHeight,
  };

  struct Gesture {
    Mode mode = Mode::None;
    juce::Point<float> down;      // in the pane that started the gesture
    juce::Point<float> current;
    bool moved = false;           // the mouse left the click tolerance
    bool additive = false;        // rubber band: add to the selection that was there
    bool copy = false;            // Move with Ctrl: leave the originals, add copies
    bool collapseOnClick = false; // plain click on one of several selected notes
    bool toggleOffOnClick = false;
    // The notes the gesture acts on, by value, and where they are in the clip now.
    // `indices` is refreshed whenever the project changes; the gesture is cancelled
    // when one of the notes is gone.
    std::vector<Note> originals;
    std::vector<int> indices;
    Note anchor;                  // the note under the mouse (Move/Resize), or the one being drawn
    double downBeat = 0;          // clip-relative, unsnapped
    float downWorldY = 0;         // down.y plus the vertical scroll at that moment
    int downPitch = 60;
    double dBeats = 0;
    int dPitch = 0;
    double dLength = 0;
    double clipLength = 0;        // ClipLength preview
    std::vector<Note> baseSelection;  // rubber band with Shift
    std::vector<int> velocities;      // VelocityDrag/Line preview, parallel to originals
    std::map<long long, int> drawn;   // ControllerDraw: grid slot -> value
    double slotBeats = 0.25;
    long long lastSlot = 0;           // ControllerDraw: where the previous mouse position landed
    int lastValue = 0;
    double rangeFrom = 0, rangeTo = 0;  // ControllerErase, clip-relative beats
    double cursorAtDown = 0;            // EditCursor: where the cursor was before the press
    double timeAnchor = 0;              // TimeRange: where the drag began, project beats
    bool menuOnClick = false;           // Erase that began on empty grid: a click is a menu
    int lastKey = -1;
    int laneHeightAtDown = 0;
  };

  // A comment as the editor draws it: its time and pitch band over the grid, and its
  // flag (and, for a range, a bar along its span) in the comment strip.
  struct ClipComment {
    ui::CommentMark mark;       // strip coordinates
    juce::Colour colour;        // over the grid (the flag of a project comment is dimmer)
    double start = 0;           // project beats
    double end = 0;             // == start: a point
    int pitchLow = -1;          // -1: every row
    int pitchHigh = -1;
    bool projectLevel = false;  // about the whole project at that time: drawn dimmer
  };

  struct ControllerPoint {
    double beat = 0;
    int value = 0;
  };

  // --- model access (PianoRoll.cpp) ----------------------------------------------
  // The clip being edited, looked up now. Empty when it is gone or not a MIDI clip.
  ConstClipRef clip() const;
  bool hasClip() const { return static_cast<bool>(clip()); }
  void refreshFromProject(bool notesChanged);
  void projectChanged(const ChangeSet& changes, const Project& before) override;
  void setSelection(std::vector<Note> notes);
  void refreshSelection();
  std::vector<Note> selectedNotes() const { return selection_; }
  bool isSelected(int index) const {
    return index >= 0 && static_cast<std::size_t>(index) < selected_.size() &&
           selected_[static_cast<std::size_t>(index)] != 0;
  }
  bool isHidden(int index) const {
    return index >= 0 && static_cast<std::size_t>(index) < hidden_.size() &&
           hidden_[static_cast<std::size_t>(index)] != 0;
  }
  void rebuildHidden();
  bool drumNames() const;
  juce::Colour trackColour() const;

  // --- view (PianoRoll.cpp) --------------------------------------------------------
  void setHoverPitch(int pitch);
  void repaintRow(int pitch);
  const PaneComponent& gridPane() const { return *panes_[static_cast<std::size_t>(Pane::Grid)]; }
  PaneComponent& pane(Pane p) { return *panes_[static_cast<std::size_t>(p)]; }
  const PaneComponent& pane(Pane p) const { return *panes_[static_cast<std::size_t>(p)]; }
  double xToBeat(float x) const { return scrollBeat_ + static_cast<double>(x) / pixelsPerBeat_; }
  float beatToX(double beat) const { return static_cast<float>((beat - scrollBeat_) * pixelsPerBeat_); }
  float pitchToY(int pitch) const { return static_cast<float>((127 - pitch) * rowHeight_ - scrollY_); }
  int yToPitch(float y) const;
  double visibleBeats() const { return gridPane().getWidth() / pixelsPerBeat_; }
  double gridStep() const { return grid_.stepBeats(); }
  double snapped(double projectBeat, bool bypass) const;
  double snappedOffset(double from, double offset, bool bypass) const;
  void updateTimeRange();
  void clampView();
  void updateScrollBars();
  void scrollBarMoved(juce::ScrollBar* bar, double newRangeStart) override;
  void zoomTime(double factor, float anchorX);
  void zoomPitch(int delta, float anchorY);
  void zoomToFit();
  void applyInitialView();
  void repaintContent();
  void repaintNotes();
  void timerCallback() override;
  void updatePlayhead();
  void setTool(Tool tool);
  void buildToolbar();
  void layoutToolbar(juce::Rectangle<int> area);
  void updateToolbarState();
  void showStatus(const juce::String& text);
  void showError(const juce::String& text);
  void updateHoverStatus(Pane pane, juce::Point<float> position);

  // --- painting (PianoRollPaint.cpp) -------------------------------------------------
  void paintCorner(juce::Graphics& g);
  void paintRuler(juce::Graphics& g);
  void paintKeys(juce::Graphics& g);
  void paintGrid(juce::Graphics& g);
  void paintLane(juce::Graphics& g);
  void paintLaneHeader(juce::Graphics& g);
  void paintTimeLines(juce::Graphics& g, juce::Rectangle<int> area, bool subdivisions);
  void paintOutsideClip(juce::Graphics& g, juce::Rectangle<int> area, const Clip& clip);
  void paintNote(juce::Graphics& g, const Clip& clip, const Note& note, bool selected, float alpha);
  void rebuildNoteColours();
  std::vector<Note> previewNotes() const;

  // --- gestures (PianoRollInput.cpp) ---------------------------------------------------
  int noteAt(juce::Point<float> position, NotePart* part) const;
  void gridMouseDown(const juce::MouseEvent& e);
  void gridMouseDrag(const juce::MouseEvent& e);
  void gridMouseUp(const juce::MouseEvent& e);
  void rulerMouseDown(const juce::MouseEvent& e);
  void rulerMouseDrag(const juce::MouseEvent& e);
  void keysMouse(const juce::MouseEvent& e, bool down);
  void laneMouseDown(const juce::MouseEvent& e);
  void laneMouseDrag(const juce::MouseEvent& e);
  void beginNoteGesture(Mode mode, int index, const juce::MouseEvent& e);
  void updateRubberBand();
  juce::Rectangle<float> rubberBand() const;
  void autoScroll(const juce::MouseEvent& e);
  void eraseAt(juce::Point<float> position);
  void cancelGesture(const juce::String& reason);
  void finishGesture();
  bool nearClipEnd(float x) const;
  int velocityNoteAt(juce::Point<float> position) const;
  float laneValueToY(double fraction) const;
  double laneYToFraction(float y) const;
  int laneValueAt(float y) const;
  int laneMin() const { return lane_ == LaneKind::PitchBend ? -8192 : (lane_ == LaneKind::Velocity ? 1 : 0); }
  int laneMax() const { return lane_ == LaneKind::PitchBend ? 8191 : 127; }
  int laneController() const;
  juce::String laneName() const;
  std::vector<ControllerPoint> lanePoints(const Clip& clip) const;
  void drawControllerTo(juce::Point<float> position);
  void updateVelocityLine();
  double minimumNoteLength(bool bypassSnap) const;
  double newNoteLength() const;

  // --- edits (PianoRollEdit.cpp) -------------------------------------------------------
  // Edits go through the window's command runner (with a shell), so the command log
  // lists them like every other edit of the window; `quiet` commands (auditions,
  // seeks) are not edits and go straight to the registry, unlogged.
  std::optional<json> call(const char* command, const json& params, bool reportErrors = true, bool quiet = false);
  bool run(const char* command, const json& params, bool reportErrors = true, bool quiet = false) {
    return call(command, params, reportErrors, quiet).has_value();
  }
  bool runBatch(const json& commands);
  std::optional<std::vector<int>> indicesFor(const std::vector<Note>& notes);
  void audition(int pitch, int velocity);
  // note.move on `notes`; the result is `notes` where the command put them (it may
  // clamp the offsets at the clip start or the MIDI range), nullopt when it failed.
  std::optional<std::vector<Note>> moveNotes(const std::vector<Note>& notes, double dBeats, int dPitch);
  bool setNotes(const std::vector<Note>& before, const std::vector<Note>& after, const std::vector<Note>& added = {});
  bool runOnSelection(const char* command, json params);
  bool gridFollowsClip(double step) const;
  bool addNotes(const std::vector<Note>& notes);
  void commitMove(const Gesture& gesture);
  void commitResize(const Gesture& gesture);
  void commitDraw(const Gesture& gesture);
  void commitErase(const Gesture& gesture);
  void commitVelocities(const Gesture& gesture);
  void commitController(const Gesture& gesture);
  void commitClipLength(const Gesture& gesture);
  void deleteSelection();
  void selectAll();
  void nudge(double dBeats, int dPitch);
  void copySelection(bool cut);
  void paste();
  void duplicateSelection();
  void splitAtCursor();
  void quantize();
  void transpose(int semitones);
  void humanize();
  void applyVelocityField();
  void undoRedo(bool redo);
  void seekTransport(double beat);

  // --- comments and the time selection (PianoRollComments.cpp) -------------------------
  // The comments about the open clip, laid out for the current view: anchored to the
  // clip, or timed on its track or the whole project and overlapping the clip.
  // Without `withFlags` the strip's flags are left empty (painting the grid needs none).
  std::vector<ClipComment> clipComments(bool withFlags = true) const;
  bool showResolvedComments() const;
  // Grid coordinates: the pitch band, or every row (a point is a 2 px line).
  juce::Rectangle<float> commentArea(const ClipComment& comment) const;
  const ClipComment* commentInStrip(const std::vector<ClipComment>& comments, juce::Point<float> position) const;
  // The comment whose pitch band holds `position` (grid coordinates); unless
  // `pitchedOnly`, else the one whose time span does.
  std::string commentInGrid(juce::Point<float> position, bool pitchedOnly = false) const;
  void paintCommentStrip(juce::Graphics& g);
  void paintCommentAreas(juce::Graphics& g, bool overNotes);
  void paintTimeSelection(juce::Graphics& g, juce::Rectangle<int> area, bool ruler);
  void commentsMouseDown(const juce::MouseEvent& e);
  void setHoveredComment(const std::string& id);
  void repaintComments();
  void updateCommentButton();
  void openCommentThread(const std::string& commentId);
  // What "comment on the selection" anchors to now, and a short name for it.
  ui::CommentDraft selectionDraft() const;
  juce::String selectionDraftName() const;
  bool commentOnSelection();
  void showCommentMenu(Pane pane, juce::Point<float> position);
  // The window's time selection when it is about this clip (on its track, or on no
  // track), clipped to the clip; nullopt otherwise or without a shell.
  std::optional<std::pair<double, double>> clipTimeRange() const;
  bool timeSelectionShown() const;
  void setTimeRange(double from, double to);
  void clearTimeRange();
  void selectionChanged() override;
  void viewChanged() override;

  const UiContext context_;
  ui::Shell* const shell_;
  std::string clipId_;
  std::string trackId_;  // the clip's track when it was last seen

  // Derived from the clip, rebuilt when it changes.
  NoteIndex index_;
  std::vector<Note> selection_;         // by value: survives index changes
  std::vector<std::uint8_t> selected_;  // one flag per note of the clip
  std::vector<std::uint8_t> hidden_;    // notes a gesture is previewing somewhere else
  double timeMin_ = 0;                  // scrollable range, project beats
  double timeMax_ = 16;

  // View.
  double pixelsPerBeat_ = 48;
  double scrollBeat_ = 0;  // project beat at the left edge of the grid
  int rowHeight_ = 14;
  int scrollY_ = 0;        // pixels between pitch 127's top and the top of the grid
  int laneHeight_ = 84;
  bool initialViewPending_ = false;
  double editCursor_ = 0;  // project beats
  int hoverPitch_ = -1;
  int pressedKey_ = -1;
  double playheadBeat_ = -1;

  // Settings.
  Tool tool_ = Tool::Select;
  GridSetting grid_;
  int defaultLengthDivision_ = 0;  // 0 = one grid step
  double lastDrawnLength_ = 0;
  int defaultVelocity_ = 100;
  LaneKind lane_ = LaneKind::Velocity;
  bool audition_ = true;
  bool follow_ = true;
  bool auditionErrorShown_ = false;
  bool velocityEdited_ = false;  // typed into since it last showed a value

  Gesture gesture_;
  // The note the last click of the draw tool added, so that the double-click it may
  // be the first half of does not erase it again.
  std::optional<Note> justDrawn_;
  juce::uint32 justDrawnAt_ = 0;
  juce::String errorText_;
  juce::uint32 errorUntil_ = 0;
  std::vector<juce::Colour> noteColours_;  // by velocity, for the current track colour
  juce::Colour noteColourBase_;

  // Comments.
  bool showResolvedLocal_ = false;  // without a shell
  bool shownResolved_ = false;      // the window's setting as last drawn
  ui::TimeSelection shownTimeSelection_;
  std::string hoveredComment_;
  juce::Rectangle<int> commentCorner_;  // left of the strip, over the keyboard
  int stripLevels_ = 1;                 // rows of flags in the strip (see updateCommentButton)

  // Children.
  std::unique_ptr<ToolbarLook> look_;
  std::vector<std::unique_ptr<PaneComponent>> panes_;
  PlayheadLine playhead_;
  juce::ScrollBar horizontalBar_{false};
  juce::ScrollBar verticalBar_{true};
  std::unique_ptr<juce::Button> selectTool_, drawTool_;
  juce::ComboBox gridBox_, lengthBox_, laneBox_;
  juce::TextButton tripletButton_{"T"}, dottedButton_{"."};
  juce::TextButton quantizeButton_{"Quantize"}, humanizeButton_{"Humanize"};
  juce::TextButton transposeButtons_[4];
  juce::TextEditor strengthField_, velocityField_;
  juce::Label strengthLabel_, velocityLabel_, statusLabel_;
  juce::TextButton auditionButton_{"Audition"}, followButton_{"Follow"}, fitButton_{"Fit"};
  ui::CommentButton commentButton_;
  juce::Rectangle<int> toolbarArea_;
};

}  // namespace maxdaw::pianoroll
