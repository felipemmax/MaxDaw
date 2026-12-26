#include "ui/arrange/ClipCanvas.h"

#include <algorithm>
#include <cmath>

#include "core/model/TempoMap.h"
#include "core/util/Files.h"
#include "ui/Theme.h"
#include "ui/arrange/ClipActions.h"
#include "ui/arrange/TimelineGrid.h"
#include "ui/comments/CommentModel.h"
#include "ui/util/UiText.h"

namespace maxdaw::ui {

namespace {

constexpr double kMinClipLength = 1.0 / 32.0;
constexpr float kEdgeZone = 6.0f;
constexpr float kNameStripHeight = 15.0f;

bool isMidiFile(const juce::String& path) { return path.endsWithIgnoreCase(".mid") || path.endsWithIgnoreCase(".midi"); }

bool isAudioFile(const juce::String& path) {
  for (const char* extension : {".wav", ".flac", ".aif", ".aiff", ".mp3", ".ogg"})
    if (path.endsWithIgnoreCase(extension)) return true;
  return false;
}

}  // namespace

ClipCanvas::ClipCanvas(Shell& shell) : shell_(shell) {
  setOpaque(true);
  setWantsKeyboardFocus(true);
  shell_.session().addListener(this);
  shell_.state.addListener(this);
  shell_.peaks.onReady = [this] { repaint(); };
}

ClipCanvas::~ClipCanvas() {
  shell_.peaks.onReady = nullptr;
  shell_.state.removeListener(this);
  shell_.session().removeListener(this);
}

void ClipCanvas::projectChanged(const ChangeSet& changes, const Project&) {
  // A drag in progress refers to clips as they were; if an agent changed them under
  // the mouse, the preview would lie. Drop it rather than commit something stale.
  const bool draggingClips = drag_ == Drag::PendingClip || drag_ == Drag::Move || drag_ == Drag::Duplicate ||
                             drag_ == Drag::ResizeLeft || drag_ == Drag::ResizeRight;
  if (draggingClips && (changes.reset || changes.structure || !changes.clips.empty()) && !shell_.runner.isRunning())
    cancelDrag();
  // Every kind of change can move something here (tempo moves audio, track colour...);
  // JUCE coalesces these into one paint per frame.
  repaint();
}

// --- geometry ----------------------------------------------------------------------

int ClipCanvas::rowAt(int y) const {
  return static_cast<int>(std::floor(static_cast<double>(y + shell_.state.scrollY()) / shell_.state.trackHeight()));
}

juce::Rectangle<float> ClipCanvas::clipRect(double start, double length, int trackIndex) const {
  const UiState& state = shell_.state;
  const float x0 = static_cast<float>(state.beatToX(start));
  const float x1 = static_cast<float>(state.beatToX(start + length));
  const float y = static_cast<float>(trackIndex * state.trackHeight() - state.scrollY());
  return {x0, y + 1.0f, std::max(2.0f, x1 - x0), static_cast<float>(state.trackHeight()) - 3.0f};
}

double ClipCanvas::snapped(double beat, const juce::ModifierKeys& mods) const {
  return mods.isAltDown() ? std::max(0.0, beat) : snapBeat(shell_.project(), shell_.state.snap(), beat);
}

ClipCanvas::Hit ClipCanvas::hitAt(juce::Point<int> point) const {
  Hit hit;
  const Project& project = shell_.project();
  const int row = rowAt(point.y);
  if (row < 0 || row >= static_cast<int>(project.tracks.size())) return hit;
  hit.trackIndex = row;
  const auto& clips = project.tracks[static_cast<std::size_t>(row)].clips;
  // Later clips are painted on top, so they win.
  for (auto it = clips.rbegin(); it != clips.rend(); ++it) {
    const auto rect = clipRect(it->start, it->length, row);
    if (!rect.contains(point.toFloat())) continue;
    hit.clipId = it->id;
    hit.part = Part::Body;
    if (rect.getWidth() >= 18.0f) {
      if (static_cast<float>(point.x) - rect.getX() <= kEdgeZone)
        hit.part = Part::LeftEdge;
      else if (rect.getRight() - static_cast<float>(point.x) <= kEdgeZone)
        hit.part = Part::RightEdge;
    }
    break;
  }
  return hit;
}

// --- painting ------------------------------------------------------------------------

void ClipCanvas::paint(juce::Graphics& g) {
  const Project& project = shell_.project();
  const UiState& state = shell_.state;
  paintLanes(g, project);

  const auto clipArea = g.getClipBounds().toFloat();
  const bool movingOriginals = drag_ == Drag::Move || drag_ == Drag::ResizeLeft || drag_ == Drag::ResizeRight;
  const int rowHeight = state.trackHeight();
  for (std::size_t i = 0; i < project.tracks.size(); ++i) {
    const int y = static_cast<int>(i) * rowHeight - state.scrollY();
    if (y + rowHeight < 0 || y > getHeight()) continue;
    const Track& track = project.tracks[i];
    const juce::Colour colour = theme::trackColour(toJuce(track.color));
    for (const auto& clip : track.clips) {
      const auto rect = clipRect(clip.start, clip.length, static_cast<int>(i));
      if (!rect.intersects(clipArea)) continue;
      const bool selected = state.isClipSelected(clip.id);
      const bool ghosted = movingOriginals && selected;
      paintClip(g, project, clip, colour, rect, selected, (track.mute ? 0.45f : 1.0f) * (ghosted ? 0.3f : 1.0f));
    }
  }

  // The drag preview: where the clips will land on mouse-up.
  if (drag_ == Drag::Move || drag_ == Drag::Duplicate || drag_ == Drag::ResizeLeft || drag_ == Drag::ResizeRight) {
    for (const auto& item : dragClips_) {
      const auto ref = project.findClip(item.id);
      if (!ref) continue;
      double start = item.start;
      double length = item.length;
      int row = item.trackIndex;
      if (drag_ == Drag::Move || drag_ == Drag::Duplicate) {
        start += deltaBeats_;
        row += deltaRows_;
      } else if (drag_ == Drag::ResizeRight) {
        length += deltaLength_;
      } else {
        start += deltaBeats_;
        length -= deltaBeats_;
      }
      if (row < 0 || row >= static_cast<int>(project.tracks.size())) continue;
      const juce::Colour colour = theme::trackColour(toJuce(project.tracks[static_cast<std::size_t>(row)].color));
      Clip preview = *ref.clip;
      preview.start = start;
      preview.length = length;
      paintClip(g, project, preview, colour, clipRect(start, length, row), true, 0.85f);
    }
  }

  paintTimeSelection(g, project, state, getLocalBounds(), true);

  // Comments: bands under the flags, flags on top of everything else.
  marks_ = laneCommentMarks(project, state, {getWidth(), getHeight()});
  for (const auto& mark : marks_)
    if (mark.band.intersects(clipArea) || mark.flag.intersects(clipArea)) paintCommentBand(g, mark);
  for (const auto& mark : marks_)
    if (mark.flag.intersects(clipArea)) paintCommentFlag(g, mark, mark.id == hoveredComment_);

  if (drag_ == Drag::Band) {
    g.setColour(theme::accent.withAlpha(0.15f));
    g.fillRect(band_);
    g.setColour(theme::accent);
    g.drawRect(band_, 1.0f);
  }

  if (dropTarget_) {
    const float x = static_cast<float>(state.beatToX(dropTarget_->second));
    const int row = dropTarget_->first;
    g.setColour(theme::accent);
    if (row >= 0 && row < static_cast<int>(project.tracks.size())) {
      const float y = static_cast<float>(row * rowHeight - state.scrollY());
      g.drawRect(juce::Rectangle<float>(0.0f, y, static_cast<float>(getWidth()), static_cast<float>(rowHeight)), 2.0f);
    }
    g.fillRect(x - 1.0f, 0.0f, 2.0f, static_cast<float>(getHeight()));
  }
}

void ClipCanvas::paintLanes(juce::Graphics& g, const Project& project) const {
  const UiState& state = shell_.state;
  const int rowHeight = state.trackHeight();
  const int trackCount = static_cast<int>(project.tracks.size());
  g.fillAll(theme::background);
  for (int i = 0; i < trackCount; ++i) {
    const int y = i * rowHeight - state.scrollY();
    if (y + rowHeight < 0 || y > getHeight()) continue;
    const bool selected = state.isTrackSelected(project.tracks[static_cast<std::size_t>(i)].id);
    g.setColour(selected ? theme::lane.brighter(0.06f) : (i % 2 == 0 ? theme::lane : theme::laneAlt));
    g.fillRect(0, y, getWidth(), rowHeight - 1);
  }
  const int lanesBottom = juce::jlimit(0, getHeight(), trackCount * rowHeight - state.scrollY());

  if (project.loop.enabled && project.loop.end > project.loop.start) {
    const float x0 = static_cast<float>(state.beatToX(project.loop.start));
    const float x1 = static_cast<float>(state.beatToX(project.loop.end));
    g.setColour(theme::accent.withAlpha(0.07f));
    g.fillRect(juce::Rectangle<float>(x0, 0.0f, x1 - x0, static_cast<float>(getHeight())));
  }

  for (const auto& line : visibleGridLines(project, state, getWidth())) {
    const bool bar = line.level == GridLine::Level::Bar;
    g.setColour(bar ? theme::gridBar : (line.level == GridLine::Level::Beat ? theme::gridBeat : theme::gridSub));
    g.fillRect(line.x, 0.0f, 1.0f, static_cast<float>(lanesBottom));
    // Below the last track only bar lines continue, faintly.
    if (bar && lanesBottom < getHeight()) {
      g.setColour(theme::gridBeat.withAlpha(0.5f));
      g.fillRect(line.x, static_cast<float>(lanesBottom), 1.0f, static_cast<float>(getHeight() - lanesBottom));
    }
  }

  for (const auto& marker : project.markers) {
    g.setColour(theme::solo.withAlpha(0.35f));
    g.fillRect(static_cast<float>(state.beatToX(marker.beat)), 0.0f, 1.0f, static_cast<float>(getHeight()));
  }
}

void ClipCanvas::paintClip(juce::Graphics& g, const Project& project, const Clip& clip, juce::Colour colour,
                           juce::Rectangle<float> rect, bool selected, float alpha) {
  const juce::Colour body = colour.withMultipliedSaturation(0.75f).withMultipliedBrightness(0.5f).withAlpha(alpha);
  g.setColour(body);
  g.fillRoundedRectangle(rect, 3.0f);

  auto content = rect.reduced(1.0f);
  if (rect.getHeight() >= 30.0f) {
    const auto strip = content.removeFromTop(kNameStripHeight);
    g.setColour(colour.withMultipliedBrightness(0.8f).withAlpha(alpha));
    g.fillRoundedRectangle(strip, 2.0f);
    // Keep the name readable while the clip's start is scrolled out of view.
    const float textLeft = std::max(strip.getX(), 0.0f) + 4.0f;
    if (strip.getRight() - textLeft > 12.0f) {
      g.setColour((colour.getPerceivedBrightness() > 0.55f ? juce::Colour(0xff14161a) : juce::Colours::white).withAlpha(alpha));
      g.setFont(theme::font(11.0f, true));
      juce::String name = toJuce(clip.name);
      if (name.isEmpty()) name = toJuce(clip.id);
      g.drawText(name, juce::Rectangle<float>(textLeft, strip.getY(), strip.getRight() - textLeft - 2.0f, strip.getHeight()),
                 juce::Justification::centredLeft, true);
    }
  }

  if (content.getHeight() >= 6.0f && content.getWidth() >= 3.0f) {
    const juce::Colour ink = colour.brighter(0.75f).withAlpha(alpha);
    juce::Graphics::ScopedSaveState saved(g);
    g.reduceClipRegion(content.toNearestInt());
    if (clip.type == ClipType::Midi)
      paintNotes(g, clip, content.reduced(0.0f, 2.0f), ink);
    else
      paintWaveform(g, project, clip, content, ink);
  }

  g.setColour(selected ? juce::Colours::white.withAlpha(alpha) : theme::background.withAlpha(0.8f * alpha));
  g.drawRoundedRectangle(rect.reduced(0.5f), 3.0f, selected ? 1.6f : 1.0f);
}

void ClipCanvas::paintNotes(juce::Graphics& g, const Clip& clip, juce::Rectangle<float> area, juce::Colour colour) const {
  if (clip.notes.empty()) return;
  int low = 127;
  int high = 0;
  for (const auto& note : clip.notes) {
    low = std::min(low, note.pitch);
    high = std::max(high, note.pitch);
  }
  // At least an octave, so a one-note clip is not a full-height bar.
  if (high - low < 12) {
    const int pad = (12 - (high - low)) / 2;
    low -= pad;
    high = low + 12;
  }
  const float rowHeight = area.getHeight() / static_cast<float>(high - low + 1);
  const float noteHeight = juce::jlimit(1.5f, 5.0f, rowHeight);
  const double pixelsPerBeat = shell_.state.pixelsPerBeat();
  const auto visible = g.getClipBounds().toFloat();
  g.setColour(colour);
  for (const auto& note : clip.notes) {
    if (note.start >= clip.length) continue;
    const float x0 = area.getX() + static_cast<float>(note.start * pixelsPerBeat);
    const float x1 = area.getX() + static_cast<float>(std::min(note.start + note.length, clip.length) * pixelsPerBeat);
    if (x1 < visible.getX() || x0 > visible.getRight()) continue;
    const float y = area.getBottom() - (static_cast<float>(note.pitch - low) + 1.0f) * rowHeight;
    g.fillRect(x0, y, std::max(1.5f, x1 - x0 - 0.5f), noteHeight);
  }
}

void ClipCanvas::paintWaveform(juce::Graphics& g, const Project& project, const Clip& clip, juce::Rectangle<float> area,
                               juce::Colour colour) {
  std::shared_ptr<const PeakCache::Peaks> peaks;
  try {
    const auto path = shell_.session().resolvePath(clip.file);
    peaks = shell_.peaks.get(juce::File(toJuce(files::toUtf8(path))));
  } catch (const std::exception&) {
    // An unsaved project cannot resolve a relative path: nothing to draw yet.
  }
  const float mid = area.getCentreY();
  g.setColour(colour.withMultipliedAlpha(0.5f));
  g.fillRect(area.getX(), mid, area.getWidth(), 1.0f);
  if (peaks == nullptr || peaks->failed || peaks->maximum.empty()) return;

  const auto visible = g.getClipBounds().toFloat();
  const int from = static_cast<int>(std::floor(std::max(area.getX(), visible.getX())));
  const int to = static_cast<int>(std::ceil(std::min(area.getRight(), visible.getRight())));
  const double pixelsPerBeat = shell_.state.pixelsPerBeat();
  const double startSec = beatsToSeconds(project, clip.start);
  const double bucketsPerSec = peaks->sampleRate / peaks->samplesPerPeak;
  const float gain = juce::Decibels::decibelsToGain(static_cast<float>(clip.gainDb), -100.0f);
  const float half = area.getHeight() * 0.5f;
  const auto bucketCount = static_cast<long long>(peaks->maximum.size());
  const auto secondsAt = [&](int x) {
    const double beat = clip.start + (static_cast<double>(x) - area.getX()) / pixelsPerBeat;
    return clip.offsetSec + beatsToSeconds(project, beat) - startSec;
  };
  g.setColour(colour);
  double t0 = secondsAt(from);
  for (int x = from; x < to; ++x) {
    const double t1 = secondsAt(x + 1);
    const auto first = static_cast<long long>(std::floor(t0 * bucketsPerSec));
    const auto last = std::max(first + 1, static_cast<long long>(std::ceil(t1 * bucketsPerSec)));
    t0 = t1;
    if (last <= 0 || first >= bucketCount) continue;
    float low = 0.0f;
    float high = 0.0f;
    for (long long i = std::max(0LL, first); i < std::min(bucketCount, last); ++i) {
      low = std::min(low, peaks->minimum[static_cast<std::size_t>(i)]);
      high = std::max(high, peaks->maximum[static_cast<std::size_t>(i)]);
    }
    const float top = mid - juce::jlimit(0.0f, 1.0f, high * gain) * half;
    const float bottom = mid + juce::jlimit(0.0f, 1.0f, -low * gain) * half;
    g.fillRect(static_cast<float>(x), top, 1.0f, std::max(1.0f, bottom - top));
  }
}

// --- mouse ---------------------------------------------------------------------------

void ClipCanvas::mouseMove(const juce::MouseEvent& e) {
  if (const CommentMark* mark = commentMarkAt(marks_, e.position)) {
    setHoveredComment(mark->id);
    setMouseCursor(juce::MouseCursor::PointingHandCursor);
    return;
  }
  setHoveredComment({});
  const Hit hit = hitAt(e.getPosition());
  setMouseCursor(hit.part == Part::LeftEdge || hit.part == Part::RightEdge ? juce::MouseCursor::LeftRightResizeCursor
                                                                             : juce::MouseCursor::NormalCursor);
}

void ClipCanvas::mouseExit(const juce::MouseEvent&) { setHoveredComment({}); }

void ClipCanvas::setHoveredComment(const std::string& id) {
  if (id == hoveredComment_) return;
  for (const auto& mark : marks_)
    if (mark.id == hoveredComment_ || mark.id == id) repaint(mark.flag.expanded(3.0f).getSmallestIntegerContainer());
  hoveredComment_ = id;
}

juce::String ClipCanvas::getTooltip() {
  if (hoveredComment_.empty()) return {};
  const Comment* comment = shell_.project().findComment(hoveredComment_);
  return comment != nullptr ? commentTooltip(shell_.project(), *comment) : juce::String();
}

void ClipCanvas::openCommentAt(const std::string& commentId) {
  if (!actions::revealComment(shell_, commentId)) return;
  // Revealing may have scrolled: point the popover at the flag where it is now.
  marks_ = laneCommentMarks(shell_.project(), shell_.state, {getWidth(), getHeight()});
  juce::Rectangle<int> area;
  for (const auto& mark : marks_)
    if (mark.id == commentId) area = mark.flag.getSmallestIntegerContainer();
  if (shell_.openComment) shell_.openComment(commentId, this, area);
}

bool ClipCanvas::keyPressed(const juce::KeyPress& key) {
  if (key == juce::KeyPress::escapeKey && !shell_.state.timeSelection().empty()) {
    shell_.state.clearTimeSelection();
    return true;
  }
  return false;
}

void ClipCanvas::mouseDown(const juce::MouseEvent& e) {
  grabKeyboardFocus();
  const Project& project = shell_.project();
  UiState& state = shell_.state;
  drag_ = Drag::None;
  collapseSelectionOnUp_ = false;

  // A comment flag sits on top of everything: a click opens its thread.
  if (const CommentMark* mark = commentMarkAt(marks_, e.position)) {
    const std::string id = mark->id;
    openCommentAt(id);
    return;
  }

  const Hit hit = hitAt(e.getPosition());

  if (hit.trackIndex >= 0 && !e.mods.isShiftDown())
    state.selectTrack(project.tracks[static_cast<std::size_t>(hit.trackIndex)].id);

  if (!hit.clipId.empty()) {
    if (e.mods.isPopupMenu()) {
      if (!state.isClipSelected(hit.clipId)) state.selectClip(hit.clipId);
      state.setFocus(UiState::Focus::Clips);
      showClipMenu(hit);
      return;
    }
    if (e.mods.isShiftDown()) {
      state.toggleClip(hit.clipId);
      return;
    }
    if (!state.isClipSelected(hit.clipId))
      state.selectClip(hit.clipId);
    else
      collapseSelectionOnUp_ = state.selectedClips().size() > 1;
    state.setFocus(UiState::Focus::Clips);
    beginClipDrag(hit, e);
    return;
  }

  const double beat = state.xToBeat(e.x);
  if (e.mods.isPopupMenu()) {
    showLaneMenu(hit.trackIndex, snapped(beat, e.mods));
    return;
  }
  bandBase_ = e.mods.isShiftDown() ? state.selectedClips() : std::set<std::string>{};
  if (!e.mods.isShiftDown()) state.clearClipSelection();
  state.setFocus(UiState::Focus::Clips);
  bandAnchor_ = {beat, static_cast<double>(e.y + state.scrollY())};
  drag_ = Drag::PendingBand;
}

void ClipCanvas::beginClipDrag(const Hit& hit, const juce::MouseEvent& e) {
  const Project& project = shell_.project();
  dragClips_.clear();
  for (std::size_t i = 0; i < project.tracks.size(); ++i)
    for (const auto& clip : project.tracks[i].clips)
      if (shell_.state.isClipSelected(clip.id)) {
        DragClip item{clip.id, clip.start, clip.length, static_cast<int>(i)};
        if (clip.id == hit.clipId) grabbed_ = item;
        dragClips_.push_back(std::move(item));
      }
  grabOffset_ = shell_.state.xToBeat(e.x) - grabbed_.start;
  dragPart_ = hit.part;
  deltaBeats_ = 0;
  deltaRows_ = 0;
  deltaLength_ = 0;
  drag_ = Drag::PendingClip;
}

void ClipCanvas::mouseDrag(const juce::MouseEvent& e) {
  if (drag_ == Drag::PendingClip && e.getDistanceFromDragStart() >= 4) {
    collapseSelectionOnUp_ = false;
    if (dragPart_ == Part::LeftEdge)
      drag_ = Drag::ResizeLeft;
    else if (dragPart_ == Part::RightEdge)
      drag_ = Drag::ResizeRight;
    else
      drag_ = e.mods.isCommandDown() ? Drag::Duplicate : Drag::Move;
  }
  if (drag_ == Drag::PendingBand && e.getDistanceFromDragStart() >= 4) drag_ = Drag::Band;

  if (drag_ == Drag::Band)
    updateBand(e);
  else if (drag_ == Drag::Move || drag_ == Drag::Duplicate || drag_ == Drag::ResizeLeft || drag_ == Drag::ResizeRight)
    updateDrag(e);
}

void ClipCanvas::updateDrag(const juce::MouseEvent& e) {
  const UiState& state = shell_.state;
  const int trackCount = static_cast<int>(shell_.project().tracks.size());
  const double mouseBeat = state.xToBeat(e.x);

  if (drag_ == Drag::Move || drag_ == Drag::Duplicate) {
    double delta = snapped(mouseBeat - grabOffset_, e.mods) - grabbed_.start;
    int rows = rowAt(e.y) - grabbed_.trackIndex;
    for (const auto& item : dragClips_) {
      delta = std::max(delta, -item.start);
      rows = juce::jlimit(-item.trackIndex, trackCount - 1 - item.trackIndex, rows);
    }
    deltaBeats_ = delta;
    deltaRows_ = rows;
  } else if (drag_ == Drag::ResizeRight) {
    double delta = snapped(mouseBeat, e.mods) - (grabbed_.start + grabbed_.length);
    for (const auto& item : dragClips_) delta = std::max(delta, kMinClipLength - item.length);
    deltaLength_ = delta;
  } else {
    double delta = snapped(mouseBeat, e.mods) - grabbed_.start;
    for (const auto& item : dragClips_) {
      delta = std::max(delta, -item.start);
      delta = std::min(delta, item.length - kMinClipLength);
    }
    deltaBeats_ = delta;
  }
  repaint();
}

void ClipCanvas::updateBand(const juce::MouseEvent& e) {
  UiState& state = shell_.state;
  const Project& project = shell_.project();
  const float anchorX = static_cast<float>(state.beatToX(bandAnchor_.x));
  const float anchorY = static_cast<float>(bandAnchor_.y - state.scrollY());
  band_ = juce::Rectangle<float>(juce::Point<float>(anchorX, anchorY), e.position);
  std::set<std::string> selected = bandBase_;
  for (std::size_t i = 0; i < project.tracks.size(); ++i)
    for (const auto& clip : project.tracks[i].clips)
      if (clipRect(clip.start, clip.length, static_cast<int>(i)).intersects(band_)) selected.insert(clip.id);
  state.setSelectedClips(std::move(selected));

  // The same drag is the time selection: the beats it spans (snapped) on the tracks it
  // crosses. Below the last track it covers no track: the whole project.
  const double from = snapped(bandAnchor_.x, e.mods);
  const double to = snapped(state.xToBeat(e.x), e.mods);
  TimeSelection selection;
  selection.start = std::min(from, to);
  selection.end = std::max(from, to);
  const int trackCount = static_cast<int>(project.tracks.size());
  const int anchorRow = static_cast<int>(std::floor(bandAnchor_.y / state.trackHeight()));
  const int firstRow = std::max(0, std::min(anchorRow, rowAt(e.y)));
  const int lastRow = std::min(trackCount - 1, std::max(anchorRow, rowAt(e.y)));
  for (int row = firstRow; row <= lastRow; ++row) selection.tracks.push_back(project.tracks[static_cast<std::size_t>(row)].id);
  state.setTimeSelection(std::move(selection));
  repaint();
}

void ClipCanvas::mouseUp(const juce::MouseEvent& e) {
  const Drag finished = drag_;
  if (finished == Drag::PendingBand) {
    // A plain click on an empty lane moves the edit cursor there and drops the time
    // selection.
    drag_ = Drag::None;
    if (!e.mods.isPopupMenu()) {
      shell_.state.clearTimeSelection();
      actions::seek(shell_, snapped(shell_.state.xToBeat(e.x), e.mods));
    }
    return;
  }
  if (finished == Drag::PendingClip) {
    drag_ = Drag::None;
    if (collapseSelectionOnUp_) shell_.state.selectClip(grabbed_.id);
    return;
  }
  if (finished == Drag::Band) {
    drag_ = Drag::None;
    repaint();
    return;
  }
  if (finished != Drag::None) commitDrag();
}

void ClipCanvas::commitDrag() {
  const Drag finished = drag_;
  const std::vector<DragClip> clips = dragClips_;
  const double deltaBeats = deltaBeats_;
  const int deltaRows = deltaRows_;
  const double deltaLength = deltaLength_;
  cancelDrag();

  const Project& project = shell_.project();
  const auto trackIdAt = [&](int row) { return project.tracks[static_cast<std::size_t>(row)].id; };

  if (finished == Drag::Move) {
    if (deltaBeats == 0 && deltaRows == 0) return;
    json commands = json::array();
    for (const auto& item : clips) {
      json params = {{"clip", item.id}};
      if (deltaBeats != 0) params["start"] = item.start + deltaBeats;
      if (deltaRows != 0) params["track"] = trackIdAt(item.trackIndex + deltaRows);
      commands.push_back({{"cmd", "clip.set"}, {"params", params}});
    }
    shell_.runner.runBatch(std::move(commands), "Move clips");
  } else if (finished == Drag::Duplicate) {
    const std::string gesture = shell_.runner.newGesture();
    std::set<std::string> created;
    for (const auto& item : clips) {
      const auto result = shell_.runner.run("clip.duplicate", json{{"clip", item.id},
                                                                    {"start", item.start + deltaBeats},
                                                                    {"track", trackIdAt(item.trackIndex + deltaRows)},
                                                                    {"gesture", gesture}});
      if (!result || !result->is_object()) break;
      if (const auto ids = result->find("ids"); ids != result->end() && ids->is_array())
        for (const auto& id : *ids)
          if (id.is_string()) created.insert(id.get<std::string>());
    }
    if (!created.empty()) shell_.state.setSelectedClips(std::move(created));
  } else if (finished == Drag::ResizeRight) {
    if (deltaLength == 0) return;
    json commands = json::array();
    for (const auto& item : clips)
      commands.push_back({{"cmd", "clip.set"}, {"params", {{"clip", item.id}, {"length", item.length + deltaLength}}}});
    shell_.runner.runBatch(std::move(commands), "Resize clips");
  } else if (finished == Drag::ResizeLeft) {
    if (deltaBeats == 0) return;
    json commands = json::array();
    for (const auto& item : clips)
      commands.push_back(
          {{"cmd", "clip.set"},
           {"params", {{"clip", item.id}, {"start", item.start + deltaBeats}, {"length", item.length - deltaBeats}}}});
    shell_.runner.runBatch(std::move(commands), "Resize clips");
  }
}

void ClipCanvas::cancelDrag() {
  drag_ = Drag::None;
  dragClips_.clear();
  deltaBeats_ = 0;
  deltaRows_ = 0;
  deltaLength_ = 0;
  repaint();
}

void ClipCanvas::mouseDoubleClick(const juce::MouseEvent& e) {
  const Project& project = shell_.project();
  const Hit hit = hitAt(e.getPosition());
  if (!hit.clipId.empty()) {
    const auto ref = project.findClip(hit.clipId);
    if (ref && ref.clip->type == ClipType::Midi) shell_.state.openClipInPianoRoll(hit.clipId);
    return;
  }
  if (hit.trackIndex >= 0)
    actions::addMidiClipAt(shell_, project.tracks[static_cast<std::size_t>(hit.trackIndex)].id, shell_.state.xToBeat(e.x));
  else
    shell_.runner.run("track.add");
}

void ClipCanvas::mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) {
  if (auto* parent = getParentComponent()) parent->mouseWheelMove(e.getEventRelativeTo(parent), wheel);
}

void ClipCanvas::showClipMenu(const Hit& hit) {
  Shell* s = &shell_;
  const std::string clipId = hit.clipId;
  const auto ref = shell_.project().findClip(clipId);
  if (!ref) return;
  juce::PopupMenu menu;
  if (ref.clip->type == ClipType::Midi)
    menu.addItem("Open in piano roll", [s, clipId] { s->state.openClipInPianoRoll(clipId); });
  menu.addItem("Rename...", [s, clipId] { actions::renameClip(*s, clipId); });
  menu.addSeparator();
  const CommentDraft draft = draftForClip(shell_, clipId);
  menu.addItem(draft.anchor.start ? "Comment on the selected part of this clip..." : "Comment on clip...",
               [s, draft] { actions::newComment(*s, draft); });
  std::vector<const Comment*> onClip;
  for (const auto& comment : shell_.project().comments)
    if (comment.isOpen() && comment.anchor.clip == clipId) onClip.push_back(&comment);
  if (!onClip.empty()) {
    juce::PopupMenu comments;
    actions::addCommentItems(shell_, comments, onClip, this);
    menu.addSubMenu("Comments on this clip (" + juce::String(static_cast<int>(onClip.size())) + ")", comments);
  }
  menu.addSeparator();
  menu.addItem("Split at cursor (S)", [s] { actions::splitAtCursor(*s); });
  menu.addItem("Duplicate (Ctrl+D)", [s] {
    s->state.setFocus(UiState::Focus::Clips);
    actions::duplicateSelection(*s);
  });
  menu.addItem("Copy (Ctrl+C)", [s] { actions::copySelection(*s); });
  menu.addItem("Cut (Ctrl+X)", [s] { actions::cutSelection(*s); });
  menu.addSeparator();
  menu.addItem("Delete (Del)", [s] {
    s->state.setFocus(UiState::Focus::Clips);
    actions::deleteSelection(*s);
  });
  menu.showMenuAsync(juce::PopupMenu::Options());
}

void ClipCanvas::showLaneMenu(int row, double beat) {
  Shell* s = &shell_;
  const Project& project = shell_.project();
  juce::PopupMenu menu;
  const TimeSelection& selection = shell_.state.timeSelection();
  if (!selection.empty()) {
    const CommentDraft draft = draftFromSelection(shell_);
    menu.addItem("Add comment on selection (" + rangeLabel(project, selection.start, selection.end) + ")...  Ctrl+Alt+M",
                 [s, draft] { actions::newComment(*s, draft); });
  }
  if (row >= 0 && row < static_cast<int>(project.tracks.size())) {
    const std::string trackId = project.tracks[static_cast<std::size_t>(row)].id;
    CommentDraft here;
    here.anchor.track = trackId;
    here.anchor.start = beat;
    menu.addItem("Add comment on this track at " + rangeLabel(project, beat, std::nullopt) + "...",
                 [s, here] { actions::newComment(*s, here); });
    menu.addSeparator();
    menu.addItem("Add MIDI clip here", [s, trackId, beat] { actions::addMidiClipAt(*s, trackId, beat); });
    menu.addItem("Paste at cursor (Ctrl+V)", !shell_.clipboard.empty(), false, [s] { actions::paste(*s); });
    menu.addSeparator();
  } else if (!selection.empty()) {
    menu.addSeparator();
  }
  menu.addItem("Set cursor here", [s, beat] { actions::seek(*s, beat); });
  menu.addItem("Add track (Ctrl+T)", [s] { s->runner.run("track.add"); });
  menu.showMenuAsync(juce::PopupMenu::Options());
}

// --- files from Explorer ---------------------------------------------------------------

bool ClipCanvas::isInterestedInFileDrag(const juce::StringArray& files) {
  for (const auto& file : files)
    if (isMidiFile(file) || isAudioFile(file)) return true;
  return false;
}

void ClipCanvas::fileDragMove(const juce::StringArray&, int x, int y) {
  dropTarget_ = std::make_pair(rowAt(y), snapBeat(shell_.project(), shell_.state.snap(), shell_.state.xToBeat(x)));
  repaint();
}

void ClipCanvas::fileDragExit(const juce::StringArray&) {
  dropTarget_.reset();
  repaint();
}

void ClipCanvas::filesDropped(const juce::StringArray& files, int x, int y) {
  dropTarget_.reset();
  repaint();
  const double beat = snapBeat(shell_.project(), shell_.state.snap(), shell_.state.xToBeat(x));
  int row = rowAt(y);
  // Everything one drop does is one undo step.
  const std::string gesture = shell_.runner.newGesture();
  juce::StringArray lost;
  juce::String reason;  // why the first of them did not come in
  for (const auto& path : files) {
    juce::String failure;
    const juce::File file(path);
    const Project& project = shell_.project();
    const bool onTrack = row >= 0 && row < static_cast<int>(project.tracks.size());
    if (isMidiFile(path)) {
      // On a track the file is merged into it; on empty space it brings its own tracks.
      json params = {{"file", toStd(file.getFullPathName())}, {"start", beat}, {"gesture", gesture}};
      if (onTrack) params["track"] = project.tracks[static_cast<std::size_t>(row)].id;
      shell_.runner.run("midi.import", params, failure);
    } else if (isAudioFile(path)) {
      std::string trackId;
      if (onTrack) {
        trackId = project.tracks[static_cast<std::size_t>(row)].id;
      } else {
        const auto added = shell_.runner.run(
            "track.add", json{{"name", toStd(file.getFileNameWithoutExtension())}, {"gesture", gesture}}, failure);
        if (added && added->contains("id")) trackId = added->at("id").get<std::string>();
      }
      if (!trackId.empty())
        shell_.runner.run("audio.import",
                          json{{"file", toStd(file.getFullPathName())}, {"track", trackId}, {"start", beat}, {"gesture", gesture}},
                          failure);
      // Several audio files dropped together go on consecutive tracks.
      if (onTrack) ++row;
    }
    if (failure.isEmpty()) continue;
    if (lost.isEmpty()) reason = failure;
    lost.add(file.getFileName());
  }
  if (!lost.isEmpty())
    shell_.tellFailure("'" + lost[0] + "' " + (lost.size() == 1 ? juce::String("was") : "and " + juce::String(lost.size() - 1) + " more were") +
                           " not imported",
                       reason);
}

}  // namespace maxdaw::ui
