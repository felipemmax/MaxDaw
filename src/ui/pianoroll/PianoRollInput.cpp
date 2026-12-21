#include <algorithm>
#include <cmath>

#include "ui/pianoroll/PianoRollEditor.h"

// Mouse and keyboard. A gesture only changes preview state here; the project is
// edited once, by one command, when the button is released (PianoRollEdit.cpp).

namespace maxdaw::pianoroll {

namespace {

constexpr float kClickTolerance = 3.0f;
constexpr double kShortestNote = 0.0625;  // a 64th note

juce::juce_wchar upperKey(const juce::KeyPress& key) {
  return juce::CharacterFunctions::toUpperCase(static_cast<juce::juce_wchar>(key.getKeyCode()));
}

}  // namespace

// --- hit testing -------------------------------------------------------------------------

int Editor::noteAt(juce::Point<float> position, NotePart* part) const {
  if (part != nullptr) *part = NotePart::None;
  const ConstClipRef ref = clip();
  if (!ref) return -1;
  const std::vector<Note>& notes = ref.clip->notes;
  const double beat = xToBeat(position.x) - ref.clip->start;
  const double slack = 3.0 / pixelsPerBeat_;
  const int pitch = yToPitch(position.y);
  int best = -1;
  float bestX0 = 0, bestX1 = 0;
  index_.forEachInRange(beat - slack, beat + slack, [&](int index) {
    const Note& note = notes[static_cast<std::size_t>(index)];
    if (note.pitch != pitch || isHidden(index)) return;
    const float x0 = beatToX(ref.clip->start + note.start);
    const float x1 = std::max(x0 + 2.0f, beatToX(ref.clip->start + note.start + note.length));
    if (position.x < x0 - 1.0f || position.x > x1) return;
    // Overlapping notes: a selected one wins, then the one drawn last.
    if (best >= 0 && isSelected(best) && !isSelected(index)) return;
    best = index;
    bestX0 = x0;
    bestX1 = x1;
  });
  if (best >= 0 && part != nullptr) {
    const float width = bestX1 - bestX0;
    const float edge = std::min(6.0f, width / 3.0f);
    *part = NotePart::Body;
    if (width >= 10.0f) {
      if (position.x < bestX0 + edge)
        *part = NotePart::LeftEdge;
      else if (position.x > bestX1 - edge)
        *part = NotePart::RightEdge;
    }
  }
  return best;
}

bool Editor::nearClipEnd(float x) const {
  const ConstClipRef ref = clip();
  return ref && std::abs(x - beatToX(ref.clip->end())) <= 4.0f;
}

double Editor::minimumNoteLength(bool bypassSnap) const {
  return grid_.snap && !bypassSnap ? gridStep() : kShortestNote;
}

double Editor::newNoteLength() const {
  if (defaultLengthDivision_ < 0 && lastDrawnLength_ > 0) return lastDrawnLength_;
  if (defaultLengthDivision_ > 0) return 4.0 / defaultLengthDivision_;
  return gridStep();
}

// --- dispatch ----------------------------------------------------------------------------

void Editor::paneMouseDown(Pane which, const juce::MouseEvent& e) {
  if (!hasClip()) return;
  // Takes the keyboard from a toolbar field too, which commits what was typed.
  grabKeyboardFocus();
  gesture_ = {};
  gesture_.down = gesture_.current = e.position;
  switch (which) {
    case Pane::Grid:
      gridMouseDown(e);
      break;
    case Pane::Ruler:
      rulerMouseDown(e);
      break;
    case Pane::Keys:
      keysMouse(e, true);
      break;
    case Pane::Lane:
      laneMouseDown(e);
      break;
    case Pane::Comments:
      commentsMouseDown(e);
      break;
    case Pane::Divider:
      gesture_.mode = Mode::LaneHeight;
      gesture_.down = e.getScreenPosition().toFloat();
      gesture_.laneHeightAtDown = pane(Pane::Lane).getHeight();
      break;
    default:
      break;
  }
}

void Editor::paneMouseDrag(Pane, const juce::MouseEvent& e) {
  if (gesture_.mode == Mode::None || !hasClip()) return;
  switch (gesture_.mode) {
    case Mode::RubberBand:
    case Mode::Move:
    case Mode::ResizeLeft:
    case Mode::ResizeRight:
    case Mode::Draw:
    case Mode::Erase:
      gridMouseDrag(e);
      break;
    case Mode::ClipLength:
    case Mode::EditCursor:
    case Mode::TimeRange:
      rulerMouseDrag(e);
      break;
    case Mode::Keys:
      keysMouse(e, false);
      break;
    case Mode::VelocityDrag:
    case Mode::VelocityLine:
    case Mode::ControllerDraw:
    case Mode::ControllerErase:
      laneMouseDrag(e);
      break;
    case Mode::LaneHeight:
      laneHeight_ = gesture_.laneHeightAtDown + static_cast<int>(gesture_.down.y - e.getScreenPosition().toFloat().y);
      laneHeight_ = juce::jlimit(30, 400, laneHeight_);
      resized();
      repaintContent();
      break;
    case Mode::None:
      break;
  }
}

void Editor::paneMouseUp(Pane, const juce::MouseEvent&) { finishGesture(); }

void Editor::paneMouseMove(Pane which, const juce::MouseEvent& e) {
  if (!hasClip()) return;
  if (which == Pane::Grid) {
    NotePart part = NotePart::None;
    const int index = noteAt(e.position, &part);
    juce::MouseCursor shape = tool_ == Tool::Draw ? juce::MouseCursor::CrosshairCursor : juce::MouseCursor::NormalCursor;
    if (part == NotePart::LeftEdge || part == NotePart::RightEdge || (index < 0 && nearClipEnd(e.position.x)))
      shape = juce::MouseCursor::LeftRightResizeCursor;
    else if (index >= 0)
      shape = juce::MouseCursor::DraggingHandCursor;
    pane(Pane::Grid).setMouseCursor(shape);
  } else if (which == Pane::Ruler) {
    pane(Pane::Ruler).setMouseCursor(nearClipEnd(e.position.x) ? juce::MouseCursor::LeftRightResizeCursor
                                                               : juce::MouseCursor::NormalCursor);
  } else if (which == Pane::Comments) {
    const std::vector<ClipComment> comments = clipComments();
    const ClipComment* hit = commentInStrip(comments, e.position);
    setHoveredComment(hit != nullptr ? hit->mark.id : std::string());
    pane(Pane::Comments).setMouseCursor(hit != nullptr ? juce::MouseCursor::PointingHandCursor
                                                       : juce::MouseCursor::NormalCursor);
  }
  updateHoverStatus(which, e.position);
}

void Editor::paneMouseExit(Pane which) {
  setHoverPitch(-1);
  if (which == Pane::Comments) setHoveredComment({});
  showStatus({});
}

// JUCE reports a double-click after the second button release, so both presses have
// already been handled as single clicks by then.
void Editor::paneDoubleClick(Pane which, const juce::MouseEvent& e) {
  const ConstClipRef ref = clip();
  if (!ref || which != Pane::Grid || e.mods.isRightButtonDown() || gesture_.mode != Mode::None) return;
  const int index = noteAt(e.position, nullptr);
  if (index >= 0) {
    const Note note = ref.clip->notes[static_cast<std::size_t>(index)];
    const bool drawnByFirstClick =
        justDrawn_ && keyOf(*justDrawn_) == keyOf(note) &&
        juce::Time::getMillisecondCounter() - justDrawnAt_ <= static_cast<juce::uint32>(juce::MouseEvent::getDoubleClickTimeout()) + 100;
    if (drawnByFirstClick) return;
    Gesture erase;
    erase.originals.push_back(note);
    commitErase(erase);
  } else if (tool_ == Tool::Select) {
    Gesture draw;
    const double start = grid_.snap ? floorToGrid(context_.session.project(), xToBeat(e.position.x), gridStep())
                                    : xToBeat(e.position.x);
    draw.anchor = Note{std::max(0.0, start - ref.clip->start), newNoteLength(), yToPitch(e.position.y), defaultVelocity_};
    audition(draw.anchor.pitch, draw.anchor.velocity);
    commitDraw(draw);
  }
  repaintContent();
}

void Editor::paneWheel(Pane which, const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) {
  if (!hasClip()) return;
  float delta = wheel.deltaY != 0.0f ? wheel.deltaY : wheel.deltaX;
  if (wheel.isReversed) delta = -delta;
  if (delta == 0.0f) return;
  const bool sharesTime = which == Pane::Grid || which == Pane::Ruler || which == Pane::Lane || which == Pane::Comments;
  const bool sharesPitch = which == Pane::Grid || which == Pane::Keys;
  if (e.mods.isCommandDown()) {
    zoomTime(std::exp(static_cast<double>(delta) * 0.9),
             sharesTime ? e.position.x : static_cast<float>(gridPane().getWidth()) * 0.5f);
  } else if (e.mods.isAltDown()) {
    const int steps = std::max(1, static_cast<int>(std::lround(std::abs(delta) * 4.0f)));
    zoomPitch(delta > 0 ? steps : -steps,
              sharesPitch ? e.position.y : static_cast<float>(gridPane().getHeight()) * 0.5f);
  } else if (e.mods.isShiftDown() || wheel.deltaY == 0.0f) {
    scrollBeat_ -= static_cast<double>(delta) * 260.0 / pixelsPerBeat_;
    clampView();
    updateScrollBars();
    repaintContent();
  } else {
    scrollY_ -= static_cast<int>(std::lround(delta * 170.0f));
    clampView();
    updateScrollBars();
    repaintContent();
  }
}

// --- grid --------------------------------------------------------------------------------

void Editor::beginNoteGesture(Mode mode, int index, const juce::MouseEvent& e) {
  const ConstClipRef ref = clip();
  if (!ref) return;
  gesture_.mode = mode;
  gesture_.anchor = ref.clip->notes[static_cast<std::size_t>(index)];
  gesture_.originals = selection_;
  gesture_.copy = mode == Mode::Move && e.mods.isCommandDown();
  if (auto indices = resolveIndices(ref.clip->notes, gesture_.originals))
    gesture_.indices = std::move(*indices);
  else
    gesture_ = {};
  rebuildHidden();
}

void Editor::gridMouseDown(const juce::MouseEvent& e) {
  const ConstClipRef ref = clip();
  if (!ref) return;
  const juce::Point<float> position = e.position;
  gesture_.downBeat = xToBeat(position.x) - ref.clip->start;
  gesture_.downPitch = yToPitch(position.y);
  gesture_.downWorldY = position.y + static_cast<float>(scrollY_);

  if (e.mods.isRightButtonDown()) {
    gesture_.mode = Mode::Erase;
    // A right-click on a note erases it; on empty space, released without dragging
    // over notes, it opens the menu (comment on the selected notes).
    gesture_.menuOnClick = shell_ != nullptr && noteAt(position, nullptr) < 0;
    eraseAt(position);
    return;
  }

  NotePart part = NotePart::None;
  const int index = noteAt(position, &part);
  if (index >= 0) {
    const Note note = ref.clip->notes[static_cast<std::size_t>(index)];
    const bool wasSelected = isSelected(index);
    bool toggleOff = false, collapse = false;
    if (e.mods.isShiftDown()) {
      if (wasSelected) {
        toggleOff = true;
      } else {
        std::vector<Note> grown = selection_;
        grown.push_back(note);
        setSelection(std::move(grown));
      }
    } else if (!wasSelected) {
      setSelection({note});
    } else if (selection_.size() > 1 && !e.mods.isCommandDown()) {
      collapse = true;
    }
    const Mode mode = part == NotePart::LeftEdge    ? Mode::ResizeLeft
                      : part == NotePart::RightEdge ? Mode::ResizeRight
                                                    : Mode::Move;
    beginNoteGesture(mode, index, e);
    gesture_.down = gesture_.current = position;
    gesture_.downBeat = xToBeat(position.x) - ref.clip->start;
    gesture_.downWorldY = position.y + static_cast<float>(scrollY_);
    gesture_.downPitch = note.pitch;
    gesture_.toggleOffOnClick = toggleOff;
    gesture_.collapseOnClick = collapse;
    lastDrawnLength_ = note.length;
    audition(note.pitch, note.velocity);
    return;
  }

  if (nearClipEnd(position.x)) {
    gesture_.mode = Mode::ClipLength;
    gesture_.clipLength = ref.clip->length;
    return;
  }

  if (tool_ == Tool::Draw) {
    const Project& project = context_.session.project();
    const double absolute = grid_.snap && !e.mods.isShiftDown() ? floorToGrid(project, xToBeat(position.x), gridStep())
                                                                : xToBeat(position.x);
    gesture_.mode = Mode::Draw;
    gesture_.anchor = Note{std::max(0.0, absolute - ref.clip->start), newNoteLength(), gesture_.downPitch, defaultVelocity_};
    audition(gesture_.anchor.pitch, gesture_.anchor.velocity);
    repaintNotes();
    return;
  }

  gesture_.mode = Mode::RubberBand;
  gesture_.additive = e.mods.isShiftDown();
  if (gesture_.additive) gesture_.baseSelection = selection_;
}

void Editor::gridMouseDrag(const juce::MouseEvent& e) {
  const ConstClipRef ref = clip();
  if (!ref) return;
  const Clip& clipData = *ref.clip;
  gesture_.current = e.position;
  if (!gesture_.moved && gesture_.down.getDistanceFrom(e.position) > kClickTolerance) {
    gesture_.moved = true;
    rebuildHidden();
  }
  if (gesture_.mode != Mode::Erase) autoScroll(e);
  const bool bypass = e.mods.isShiftDown();
  // Measured in beats from where the press landed, so it stays right when the view
  // scrolls under the mouse during the drag.
  const double dragBeats = xToBeat(e.position.x) - clipData.start - gesture_.downBeat;

  double earliest = 0, shortest = 0;
  int lowest = 127, highest = 0;
  if (!gesture_.originals.empty()) {
    earliest = shortest = 1e12;
    for (const Note& note : gesture_.originals) {
      earliest = std::min(earliest, note.start);
      shortest = std::min(shortest, note.length);
      lowest = std::min(lowest, note.pitch);
      highest = std::max(highest, note.pitch);
    }
  }
  const double minimum = std::min(shortest, minimumNoteLength(bypass));

  switch (gesture_.mode) {
    case Mode::Move: {
      if (!gesture_.moved) break;
      const bool copy = e.mods.isCommandDown();
      if (copy != gesture_.copy) {
        gesture_.copy = copy;
        rebuildHidden();
      }
      // The note under the mouse snaps to the grid; the others keep their offset to it.
      const double anchorStart = clipData.start + gesture_.anchor.start;
      gesture_.dBeats = std::max(snappedOffset(anchorStart, dragBeats, bypass), -earliest);
      const int dPitch = juce::jlimit(-lowest, 127 - highest, yToPitch(e.position.y) - gesture_.downPitch);
      if (dPitch != gesture_.dPitch) {
        gesture_.dPitch = dPitch;
        audition(gesture_.anchor.pitch + dPitch, gesture_.anchor.velocity);
      }
      break;
    }
    case Mode::ResizeRight: {
      if (!gesture_.moved) break;
      const double anchorEnd = clipData.start + gesture_.anchor.start + gesture_.anchor.length;
      gesture_.dLength = std::max(snappedOffset(anchorEnd, dragBeats, bypass), minimum - shortest);
      break;
    }
    case Mode::ResizeLeft: {
      if (!gesture_.moved) break;
      const double anchorStart = clipData.start + gesture_.anchor.start;
      const double delta = snappedOffset(anchorStart, dragBeats, bypass);
      gesture_.dBeats = std::max(std::min(delta, shortest - minimum), -earliest);
      break;
    }
    case Mode::Draw: {
      if (!gesture_.moved) break;
      const double end = snapped(xToBeat(e.position.x), bypass) - clipData.start;
      gesture_.anchor.length = std::max(end - gesture_.anchor.start, minimumNoteLength(bypass));
      break;
    }
    case Mode::RubberBand:
      updateRubberBand();
      break;
    case Mode::Erase:
      eraseAt(e.position);
      break;
    default:
      break;
  }
  repaintNotes();
}

// While the mouse is held outside the grid during a drag the view scrolls towards
// it, and the drag keeps being delivered so the scrolling continues without the
// mouse moving.
void Editor::autoScroll(const juce::MouseEvent& e) {
  const juce::Rectangle<int> bounds = gridPane().getLocalBounds();
  const float overX = e.position.x < 0.0f ? e.position.x : std::max(0.0f, e.position.x - static_cast<float>(bounds.getWidth()));
  const float overY = e.position.y < 0.0f ? e.position.y : std::max(0.0f, e.position.y - static_cast<float>(bounds.getHeight()));
  if (overX == 0.0f && overY == 0.0f) {
    pane(Pane::Grid).beginDragAutoRepeat(0);
    return;
  }
  scrollBeat_ += static_cast<double>(juce::jlimit(-60.0f, 60.0f, overX)) * 0.5 / pixelsPerBeat_;
  scrollY_ += static_cast<int>(std::lround(juce::jlimit(-60.0f, 60.0f, overY) * 0.5f));
  clampView();
  updateScrollBars();
  repaintContent();
  pane(Pane::Grid).beginDragAutoRepeat(40);
}

// The rubber band in grid coordinates as they are now: its first corner is pinned
// to the beat and row where the press landed, not to a pixel.
juce::Rectangle<float> Editor::rubberBand() const {
  const ConstClipRef ref = clip();
  const double start = ref ? ref.clip->start : 0.0;
  const juce::Point<float> corner(beatToX(start + gesture_.downBeat), gesture_.downWorldY - static_cast<float>(scrollY_));
  return juce::Rectangle<float>(corner, gesture_.current);
}

void Editor::updateRubberBand() {
  const ConstClipRef ref = clip();
  if (!ref || !gesture_.moved) return;
  const std::vector<Note>& notes = ref.clip->notes;
  const juce::Rectangle<float> band = rubberBand();
  const double from = xToBeat(band.getX()) - ref.clip->start;
  const double to = xToBeat(band.getRight()) - ref.clip->start;
  const int high = yToPitch(band.getY());
  const int low = yToPitch(band.getBottom());

  std::vector<Note> base = gesture_.baseSelection;
  const std::vector<std::uint8_t> inBase = markSelected(notes, base);
  std::vector<Note> picked = std::move(base);
  index_.forEachInRange(from, to, [&](int index) {
    const Note& note = notes[static_cast<std::size_t>(index)];
    if (note.pitch < low || note.pitch > high || note.start + note.length <= from) return;
    if (inBase[static_cast<std::size_t>(index)] == 0) picked.push_back(note);
  });
  selection_ = std::move(picked);
  refreshSelection();
}

void Editor::eraseAt(juce::Point<float> position) {
  const ConstClipRef ref = clip();
  if (!ref) return;
  const int index = noteAt(position, nullptr);
  if (index < 0) return;
  gesture_.originals.push_back(ref.clip->notes[static_cast<std::size_t>(index)]);
  gesture_.indices.push_back(index);
  rebuildHidden();
  repaintNotes();
}

// --- ruler -------------------------------------------------------------------------------

void Editor::rulerMouseDown(const juce::MouseEvent& e) {
  const ConstClipRef ref = clip();
  if (!ref) return;
  if (nearClipEnd(e.position.x + 3.0f)) {
    gesture_.mode = Mode::ClipLength;
    gesture_.clipLength = ref.clip->length;
    return;
  }
  // A click places the edit cursor; a drag selects a time range (with a window to
  // keep it in) and leaves the cursor where it was.
  gesture_.mode = Mode::EditCursor;
  gesture_.cursorAtDown = editCursor_;
  gesture_.timeAnchor = snapped(xToBeat(e.position.x), e.mods.isShiftDown());
  rulerMouseDrag(e);
}

void Editor::rulerMouseDrag(const juce::MouseEvent& e) {
  const ConstClipRef ref = clip();
  if (!ref) return;
  gesture_.current = e.position;
  const double beat = snapped(xToBeat(e.position.x), e.mods.isShiftDown());
  if (gesture_.mode == Mode::ClipLength) {
    gesture_.moved = true;
    gesture_.clipLength = std::max(minimumNoteLength(e.mods.isShiftDown()), beat - ref.clip->start);
  } else if (gesture_.mode == Mode::EditCursor && shell_ != nullptr &&
             gesture_.down.getDistanceFrom(e.position) > kClickTolerance) {
    gesture_.mode = Mode::TimeRange;
    gesture_.moved = true;
    editCursor_ = gesture_.cursorAtDown;
  } else if (gesture_.mode == Mode::EditCursor) {
    editCursor_ = beat;
  }
  if (gesture_.mode == Mode::TimeRange)
    setTimeRange(std::min(gesture_.timeAnchor, beat), std::max(gesture_.timeAnchor, beat));
  repaintContent();
}

// --- keyboard pane -------------------------------------------------------------------------

void Editor::keysMouse(const juce::MouseEvent& e, bool down) {
  const ConstClipRef ref = clip();
  if (!ref) return;
  const int pitch = yToPitch(e.position.y);
  if (down && e.mods.isAltDown()) {
    // Alt-click a key: every note of that pitch.
    std::vector<Note> picked = e.mods.isShiftDown() ? selection_ : std::vector<Note>{};
    std::vector<Note> base = picked;
    const std::vector<std::uint8_t> inBase = markSelected(ref.clip->notes, base);
    for (std::size_t i = 0; i < ref.clip->notes.size(); ++i)
      if (ref.clip->notes[i].pitch == pitch && inBase[i] == 0) picked.push_back(ref.clip->notes[i]);
    setSelection(std::move(picked));
    return;
  }
  gesture_.mode = Mode::Keys;
  if (pitch == gesture_.lastKey) return;
  gesture_.lastKey = pitch;
  pressedKey_ = pitch;
  // Further right on the key = louder, like striking it harder.
  const float across = juce::jlimit(0.0f, 1.0f, e.position.x / static_cast<float>(std::max(1, pane(Pane::Keys).getWidth())));
  const bool wasOn = audition_;
  audition_ = true;  // the keyboard always sounds, whatever the audition switch says
  audition(pitch, 50 + static_cast<int>(across * 77.0f));
  audition_ = wasOn;
  pane(Pane::Keys).repaint();
}

// --- bottom lane ---------------------------------------------------------------------------

int Editor::velocityNoteAt(juce::Point<float> position) const {
  const ConstClipRef ref = clip();
  if (!ref) return -1;
  const std::vector<Note>& notes = ref.clip->notes;
  const double beat = xToBeat(position.x) - ref.clip->start;
  int best = -1;
  float bestDistance = 0;
  index_.forEachInRange(beat - 8.0 / pixelsPerBeat_, beat + 2.0 / pixelsPerBeat_, [&](int index) {
    const Note& note = notes[static_cast<std::size_t>(index)];
    const float x = std::round(beatToX(ref.clip->start + note.start));
    const float width = juce::jlimit(2.0f, 6.0f, static_cast<float>(note.length * pixelsPerBeat_) - 1.0f);
    if (position.x < x - 1.0f || position.x > x + width + 1.0f) return;
    // Stacked bars (a chord): a selected note wins, then the bar whose top is nearest.
    const float distance = std::abs(position.y - laneValueToY(note.velocity / 127.0));
    if (best >= 0 && isSelected(best) && !isSelected(index)) return;
    if (best < 0 || (isSelected(index) && !isSelected(best)) || distance < bestDistance) {
      best = index;
      bestDistance = distance;
    }
  });
  return best;
}

void Editor::laneMouseDown(const juce::MouseEvent& e) {
  const ConstClipRef ref = clip();
  if (!ref) return;
  gesture_.downBeat = xToBeat(e.position.x) - ref.clip->start;

  if (lane_ != LaneKind::Velocity) {
    if (e.mods.isRightButtonDown()) {
      gesture_.mode = Mode::ControllerErase;
      gesture_.rangeFrom = gesture_.rangeTo = std::max(0.0, gesture_.downBeat);
    } else {
      gesture_.mode = Mode::ControllerDraw;
      double step = grid_.snap ? gridStep() : 0.125;
      while (step * pixelsPerBeat_ < 4.0) step *= 2.0;
      gesture_.slotBeats = step;
      drawControllerTo(e.position);
    }
    pane(Pane::Lane).repaint();
    return;
  }

  // A press on a bar drags it (with the rest of the selection when it is part of
  // one); a press between bars, or with Ctrl, draws a ramp across the notes.
  const int index = e.mods.isCommandDown() || e.mods.isRightButtonDown() ? -1 : velocityNoteAt(e.position);
  if (index < 0) {
    gesture_.mode = Mode::VelocityLine;
    return;
  }
  const Note note = ref.clip->notes[static_cast<std::size_t>(index)];
  if (!isSelected(index)) setSelection({note});
  gesture_.mode = Mode::VelocityDrag;
  gesture_.anchor = note;
  gesture_.originals = selection_;
  if (auto indices = resolveIndices(ref.clip->notes, gesture_.originals)) {
    gesture_.indices = std::move(*indices);
  } else {
    gesture_ = {};
    return;
  }
  for (const Note& original : gesture_.originals) gesture_.velocities.push_back(original.velocity);
  laneMouseDrag(e);
}

void Editor::updateVelocityLine() {
  const ConstClipRef ref = clip();
  if (!ref) return;
  const std::vector<Note>& notes = ref.clip->notes;
  const juce::Point<float> a = gesture_.down.x <= gesture_.current.x ? gesture_.down : gesture_.current;
  const juce::Point<float> b = gesture_.down.x <= gesture_.current.x ? gesture_.current : gesture_.down;
  const double from = xToBeat(a.x) - ref.clip->start;
  const double to = xToBeat(b.x) - ref.clip->start;
  const bool onlySelected = selection_.size() > 1;
  gesture_.originals.clear();
  gesture_.indices.clear();
  gesture_.velocities.clear();
  index_.forEachInRange(from, to, [&](int index) {
    const Note& note = notes[static_cast<std::size_t>(index)];
    if (note.start < from || note.start > to || (onlySelected && !isSelected(index))) return;
    const float x = beatToX(ref.clip->start + note.start);
    const float t = b.x > a.x ? (x - a.x) / (b.x - a.x) : 0.0f;
    const int velocity = juce::jlimit(1, 127, laneValueAt(a.y + (b.y - a.y) * juce::jlimit(0.0f, 1.0f, t)));
    gesture_.originals.push_back(note);
    gesture_.indices.push_back(index);
    gesture_.velocities.push_back(velocity);
  });
}

void Editor::laneMouseDrag(const juce::MouseEvent& e) {
  const ConstClipRef ref = clip();
  if (!ref) return;
  gesture_.current = e.position;
  if (gesture_.down.getDistanceFrom(e.position) > kClickTolerance) gesture_.moved = true;
  switch (gesture_.mode) {
    case Mode::VelocityDrag:
      if (gesture_.originals.size() == 1) {
        gesture_.velocities[0] = juce::jlimit(1, 127, laneValueAt(e.position.y));
      } else {
        const int range = std::max(1, pane(Pane::Lane).getHeight() - 7);
        const int delta = static_cast<int>(std::lround((gesture_.down.y - e.position.y) * 126.0f / static_cast<float>(range)));
        for (std::size_t i = 0; i < gesture_.originals.size(); ++i)
          gesture_.velocities[i] = juce::jlimit(1, 127, gesture_.originals[i].velocity + delta);
      }
      if (!gesture_.velocities.empty()) showStatus("Velocity " + juce::String(gesture_.velocities.front()));
      break;
    case Mode::VelocityLine:
      if (gesture_.moved) updateVelocityLine();
      break;
    case Mode::ControllerDraw:
      drawControllerTo(e.position);
      break;
    case Mode::ControllerErase: {
      const double beat = std::max(0.0, xToBeat(e.position.x) - ref.clip->start);
      gesture_.rangeFrom = std::min(std::max(0.0, gesture_.downBeat), beat);
      gesture_.rangeTo = std::max(std::max(0.0, gesture_.downBeat), beat);
      break;
    }
    default:
      break;
  }
  pane(Pane::Lane).repaint();
}

// Freehand controller drawing: one value per grid slot, with the slots between two
// mouse positions filled in on a straight line so a fast drag leaves no holes.
void Editor::drawControllerTo(juce::Point<float> position) {
  const ConstClipRef ref = clip();
  if (!ref) return;
  const double beat = std::max(0.0, xToBeat(position.x) - ref.clip->start);
  const long long slot = static_cast<long long>(std::floor(beat / gesture_.slotBeats + 1e-9));
  const int value = laneValueAt(position.y);
  if (gesture_.drawn.empty()) {
    gesture_.drawn[slot] = value;
  } else {
    const long long from = gesture_.lastSlot;
    const long long distance = std::abs(slot - from);
    for (long long i = 0; i <= distance; ++i) {
      const double t = distance == 0 ? 1.0 : static_cast<double>(i) / static_cast<double>(distance);
      const long long at = from + (slot > from ? i : -i);
      gesture_.drawn[at] = static_cast<int>(std::lround(gesture_.lastValue + (value - gesture_.lastValue) * t));
    }
  }
  gesture_.lastSlot = slot;
  gesture_.lastValue = value;
  showStatus(laneName() + " " + juce::String(value));
}

// --- finishing ---------------------------------------------------------------------------

void Editor::cancelGesture(const juce::String& reason) {
  gesture_ = {};
  hidden_.clear();
  pressedKey_ = -1;
  if (reason.isNotEmpty()) showError(reason);
  repaintContent();
}

void Editor::finishGesture() {
  if (gesture_.mode == Mode::None) return;
  // The gesture is over before its command runs: the change notification the
  // command causes must find the editor idle.
  const Gesture gesture = std::move(gesture_);
  gesture_ = {};
  hidden_.clear();
  pressedKey_ = -1;
  if (!hasClip()) return;

  switch (gesture.mode) {
    case Mode::Move:
      if (gesture.moved) {
        commitMove(gesture);
      } else if (gesture.toggleOffOnClick) {
        std::vector<Note> kept = selection_;
        const NoteKey key = keyOf(gesture.anchor);
        const auto it = std::find_if(kept.begin(), kept.end(), [&](const Note& note) { return keyOf(note) == key; });
        if (it != kept.end()) kept.erase(it);
        setSelection(std::move(kept));
      } else if (gesture.collapseOnClick) {
        setSelection({gesture.anchor});
      }
      break;
    case Mode::ResizeLeft:
    case Mode::ResizeRight:
      if (gesture.moved) commitResize(gesture);
      break;
    case Mode::Draw:
      commitDraw(gesture);
      justDrawn_ = gesture.anchor;
      justDrawnAt_ = juce::Time::getMillisecondCounter();
      break;
    case Mode::Erase:
      if (gesture.menuOnClick && !gesture.moved && gesture.originals.empty())
        showCommentMenu(Pane::Grid, gesture.down);
      else
        commitErase(gesture);
      break;
    case Mode::RubberBand:
      if (!gesture.moved) {
        if (!gesture.additive) setSelection({});
        editCursor_ = snapped(xToBeat(gesture.down.x), false);
      } else {
        updateToolbarState();
      }
      break;
    case Mode::ClipLength:
      commitClipLength(gesture);
      break;
    case Mode::EditCursor:
      clearTimeRange();
      seekTransport(editCursor_);
      break;
    case Mode::TimeRange:
      break;
    case Mode::VelocityDrag:
    case Mode::VelocityLine:
      commitVelocities(gesture);
      break;
    case Mode::ControllerDraw:
    case Mode::ControllerErase:
      commitController(gesture);
      break;
    case Mode::Keys:
    case Mode::LaneHeight:
    case Mode::None:
      break;
  }
  repaintContent();
}

// --- keyboard ------------------------------------------------------------------------------

bool Editor::keyPressed(const juce::KeyPress& key) {
  if (!hasClip()) return false;
  // A key the text field did not use comes here next: it is still not a shortcut.
  if (dynamic_cast<juce::TextEditor*>(juce::Component::getCurrentlyFocusedComponent()) != nullptr) return false;

  const juce::ModifierKeys mods = key.getModifiers();
  const bool command = mods.isCommandDown();
  const juce::juce_wchar letter = upperKey(key);

  if (key.isKeyCode(juce::KeyPress::escapeKey)) {
    if (gesture_.mode != Mode::None)
      cancelGesture({});
    else if (selection_.empty() && timeSelectionShown())
      clearTimeRange();
    else
      setSelection({});
    return true;
  }
  if (gesture_.mode != Mode::None) return true;  // no edits from the keyboard in the middle of a drag

  // The window's "add comment" key, here for the selected notes.
  if (command && mods.isAltDown() && letter == 'M') return commentOnSelection();

  if (key.isKeyCode(juce::KeyPress::deleteKey) || key.isKeyCode(juce::KeyPress::backspaceKey)) {
    deleteSelection();
    return true;
  }
  if (command) {
    switch (letter) {
      case 'A':
        selectAll();
        return true;
      case 'C':
        copySelection(false);
        return true;
      case 'X':
        copySelection(true);
        return true;
      case 'V':
        paste();
        return true;
      case 'D':
        duplicateSelection();
        return true;
      case 'Z':
        undoRedo(mods.isShiftDown());
        return true;
      case 'Y':
        undoRedo(true);
        return true;
      default:
        return false;
    }
  }
  if (mods.isAltDown()) return false;

  if (key.isKeyCode(juce::KeyPress::leftKey) || key.isKeyCode(juce::KeyPress::rightKey)) {
    nudge(key.isKeyCode(juce::KeyPress::leftKey) ? -gridStep() : gridStep(), 0);
    return true;
  }
  if (key.isKeyCode(juce::KeyPress::upKey) || key.isKeyCode(juce::KeyPress::downKey)) {
    const int step = mods.isShiftDown() ? 12 : 1;
    nudge(0, key.isKeyCode(juce::KeyPress::upKey) ? step : -step);
    return true;
  }
  const bool zoomIn = letter == '+' || letter == '=' || key.isKeyCode(juce::KeyPress::numberPadAdd);
  if (zoomIn || letter == '-' || key.isKeyCode(juce::KeyPress::numberPadSubtract)) {
    // Around the edit cursor when it is on screen, otherwise around the middle.
    const float width = static_cast<float>(gridPane().getWidth());
    const float cursorX = beatToX(editCursor_);
    zoomTime(zoomIn ? 1.25 : 0.8, cursorX >= 0.0f && cursorX <= width ? cursorX : width * 0.5f);
    return true;
  }
  switch (letter) {
    case 'S':
      splitAtCursor();
      return true;
    case 'Q':
      quantize();
      return true;
    case 'F':
      zoomToFit();
      return true;
    case 'B':
      setTool(Tool::Draw);
      return true;
    case 'V':
      setTool(Tool::Select);
      return true;
    default:
      return false;
  }
}

}  // namespace maxdaw::pianoroll
