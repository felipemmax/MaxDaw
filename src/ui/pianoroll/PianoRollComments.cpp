#include <algorithm>
#include <cmath>
#include <map>

#include "ui/pianoroll/PianoRollEditor.h"
#include "ui/util/Shell.h"
#include "ui/util/UiText.h"

// Comments over the notes. They are looked up in the session on every paint and
// every mouse event, like the notes: the editor keeps no copy, so a comment an agent
// adds or resolves shows up on the next frame. What the arrange view draws for a clip
// (a band and a flag) is drawn here over the pitch rows: a translucent area (the
// pitch band when the comment names one, every row otherwise), a line for a point,
// and the flag in the strip under the ruler, where a click opens the thread. The
// grid itself stays the notes': a comment never takes a click from it.

namespace maxdaw::pianoroll {

namespace {

constexpr double kEps = 1e-6;
constexpr float kFlagHeight = 15.0f;

bool containsTrack(const std::vector<std::string>& ids, const std::string& id) {
  return std::find(ids.begin(), ids.end(), id) != ids.end();
}

juce::String notesText(int low, int high) {
  if (low == high) return "note " + juce::String(pitchName(low));
  return "notes " + juce::String(pitchName(low)) + "-" + juce::String(pitchName(high));
}

}  // namespace

// --- which comments, where ---------------------------------------------------------------

bool Editor::showResolvedComments() const {
  return shell_ != nullptr ? shell_->state.showResolvedComments() : showResolvedLocal_;
}

void Editor::setShowResolvedComments(bool show) {
  showResolvedLocal_ = show;
  repaintComments();
}

std::vector<Editor::ClipComment> Editor::clipComments(bool withFlags) const {
  std::vector<ClipComment> found;
  const ConstClipRef ref = clip();
  if (!ref) return found;
  const Project& project = context_.session.project();
  const double clipStart = ref.clip->start;
  const double clipEnd = ref.clip->end();
  const bool showResolved = showResolvedComments();
  const PaneComponent& strip = pane(Pane::Comments);
  const auto width = static_cast<float>(strip.getWidth());
  const auto height = static_cast<float>(strip.getHeight());

  for (const Comment& comment : project.comments) {
    if (!ui::commentVisible(comment, showResolved)) continue;
    const ui::CommentPlace place = ui::placeOf(project, comment);
    if (place.orphaned) continue;
    ClipComment item;
    if (place.clipId == clipId_) {
      item.start = place.timed ? place.start : clipStart;
      item.end = place.timed ? place.end : clipEnd;
    } else if (place.clipId.empty() && place.timed && (place.trackId == trackId_ || place.trackIndex < 0)) {
      const bool overlaps = place.isPoint() ? place.start > clipStart - kEps && place.start < clipEnd + kEps
                                            : place.start < clipEnd - kEps && place.end > clipStart + kEps;
      if (!overlaps) continue;
      item.start = place.start;
      item.end = place.end;
      item.projectLevel = place.trackIndex < 0;
    } else {
      continue;
    }
    const CommentAnchor& anchor = comment.anchor;
    if (anchor.pitchLow || anchor.pitchHigh) {
      const int low = anchor.pitchLow.value_or(anchor.pitchHigh.value_or(0));
      const int high = anchor.pitchHigh.value_or(low);
      item.pitchLow = juce::jlimit(0, 127, std::min(low, high));
      item.pitchHigh = juce::jlimit(0, 127, std::max(low, high));
    }
    item.colour = ui::commentColour(comment);
    item.mark = ui::commentMark(comment);
    if (item.projectLevel) item.mark.colour = item.colour.interpolatedWith(theme::background, 0.3f);
    item.mark.bar = true;
    item.mark.point = item.end <= item.start + kEps;
    const float x0 = beatToX(item.start);
    const float x1 = beatToX(item.end);
    item.mark.band = item.mark.point ? juce::Rectangle<float>(x0 - 1.0f, 0.0f, 2.0f, height)
                                     : juce::Rectangle<float>(x0, height - 3.0f, std::max(2.0f, x1 - x0), 3.0f);
    found.push_back(std::move(item));
  }
  if (!withFlags) return found;

  // Flags only for what is in view; a range scrolled partly out keeps its flag at the edge.
  std::vector<ui::CommentMark*> row;
  for (auto& item : found)
    if (item.mark.band.getRight() >= -2.0f && item.mark.band.getX() <= width + 2.0f) row.push_back(&item.mark);
  ui::placeCommentFlags(row, height - 3.0f, kFlagHeight, stripLevels_, width);
  // A flag with no free level shrinks to its glyph on top of another one (comments
  // on the whole clip all start at the clip's start); move it just past, so that
  // every flag stays visible and clickable.
  std::map<float, float> rightEdge;  // per level (flag top)
  for (ui::CommentMark* mark : row) {
    auto [it, fresh] = rightEdge.try_emplace(mark->flag.getY(), -1.0e9f);
    if (!fresh && mark->flag.getX() < it->second + 2.0f) mark->flag.setX(it->second + 2.0f);
    it->second = mark->flag.getRight();
  }
  return found;
}

juce::Rectangle<float> Editor::commentArea(const ClipComment& comment) const {
  const float x0 = beatToX(comment.start);
  const float x1 = std::max(x0 + 2.0f, beatToX(comment.end));
  float top = 0.0f;
  auto bottom = static_cast<float>(gridPane().getHeight());
  if (comment.pitchLow >= 0) {
    top = pitchToY(comment.pitchHigh);
    bottom = pitchToY(comment.pitchLow) + static_cast<float>(rowHeight_);
  }
  if (comment.mark.point) return {x0 - 1.0f, top, 2.0f, bottom - top};
  return {x0, top, x1 - x0, bottom - top};
}

const Editor::ClipComment* Editor::commentInStrip(const std::vector<ClipComment>& comments,
                                                  juce::Point<float> position) const {
  // Flags first (they sit on top), then the bars under them.
  for (auto it = comments.rbegin(); it != comments.rend(); ++it)
    if (!it->mark.flag.isEmpty() && it->mark.flag.expanded(1.0f).contains(position)) return &*it;
  for (auto it = comments.rbegin(); it != comments.rend(); ++it)
    if (it->mark.band.expanded(2.0f, 2.0f).contains(position)) return &*it;
  return nullptr;
}

std::string Editor::commentInGrid(juce::Point<float> position, bool pitchedOnly) const {
  const std::vector<ClipComment> comments = clipComments(false);
  // The smallest pitch band holding the point: nested requests stay reachable.
  const ClipComment* best = nullptr;
  float bestSize = 0.0f;
  for (const ClipComment& comment : comments) {
    if (comment.pitchLow < 0) continue;
    const auto area = commentArea(comment).expanded(comment.mark.point ? 3.0f : 0.0f, 0.0f);
    if (!area.contains(position)) continue;
    const float size = area.getWidth() * area.getHeight();
    if (best == nullptr || size < bestSize) {
      best = &comment;
      bestSize = size;
    }
  }
  if (best != nullptr || pitchedOnly) return best != nullptr ? best->mark.id : std::string();
  for (auto it = comments.rbegin(); it != comments.rend(); ++it) {
    if (it->pitchLow >= 0) continue;
    const auto area = commentArea(*it).expanded(it->mark.point ? 3.0f : 0.0f, 0.0f);
    if (position.x >= area.getX() && position.x <= area.getRight()) return it->mark.id;
  }
  return {};
}

// --- painting ------------------------------------------------------------------------------

void Editor::paintCommentAreas(juce::Graphics& g, bool overNotes) {
  const auto dirty = g.getClipBounds().toFloat();
  std::vector<ClipComment> comments = clipComments(false);
  // Bands over every row first, then pitch bands, then points: the most precise mark
  // is the one on top.
  const auto rank = [](const ClipComment& c) { return c.mark.point ? 2 : (c.pitchLow >= 0 ? 1 : 0); };
  std::stable_sort(comments.begin(), comments.end(),
                   [&](const ClipComment& a, const ClipComment& b) { return rank(a) < rank(b); });
  for (const ClipComment& comment : comments) {
    const juce::Rectangle<float> area = commentArea(comment);
    const bool pitched = comment.pitchLow >= 0;
    // A pitch band is tied to its flag by a dashed line from the top of the grid.
    const auto reach = pitched ? area.withTop(0.0f) : area;
    if (!reach.expanded(4.0f).intersects(dirty)) continue;
    const bool hovered = comment.mark.id == hoveredComment_;
    const float strength = (comment.mark.resolved ? 0.75f : 1.0f) * (comment.projectLevel ? 0.6f : 1.0f) *
                           (hovered ? 1.6f : 1.0f);
    const juce::Colour colour = comment.colour;
    const auto alpha = [strength](float a) { return juce::jlimit(0.0f, 1.0f, a * strength); };
    if (!overNotes) {
      if (comment.mark.point) continue;
      g.setColour(colour.withAlpha(alpha(pitched ? 0.2f : 0.08f)));
      g.fillRect(area);
      continue;
    }
    if (comment.mark.point && pitched) {
      // A pin on the row: a line through the band and a diamond at its top, which a
      // note starting at the same spot does not hide.
      g.setColour(colour.withAlpha(alpha(0.95f)));
      g.fillRect(area.expanded(0.0f, 2.0f));
      const float size = std::clamp(static_cast<float>(rowHeight_) * 0.8f, 7.0f, 11.0f);
      juce::Path diamond;
      diamond.addPolygon({area.getCentreX(), area.getY()}, 4, size * 0.5f);
      g.setColour(theme::background);
      g.strokePath(diamond, juce::PathStrokeType(1.5f));
      g.setColour(colour.withAlpha(alpha(1.0f)));
      g.fillPath(diamond);
    } else if (comment.mark.point) {
      g.setColour(colour.withAlpha(alpha(0.9f)));
      g.fillRect(area);
    } else if (pitched) {
      // Just outside the rows, so that notes filling the band do not cover the frame.
      const auto frame = area.expanded(1.5f, 1.5f);
      g.setColour(theme::background.withAlpha(0.6f));
      g.drawRoundedRectangle(frame.expanded(1.0f), 3.0f, 1.0f);
      g.setColour(colour.withAlpha(alpha(0.9f)));
      g.drawRoundedRectangle(frame, 2.5f, hovered ? 2.0f : 1.5f);
      g.fillRect(frame.withHeight(2.5f));
    } else {
      g.setColour(colour.withAlpha(alpha(0.8f)));
      g.fillRect(area.withWidth(std::min(2.0f, area.getWidth())));
      g.setColour(colour.withAlpha(alpha(0.45f)));
      g.fillRect(area.withLeft(std::max(area.getX(), area.getRight() - 1.0f)));
    }
    if (pitched && area.getY() > 6.0f) {
      const float x = comment.mark.point ? area.getCentreX() : area.getX() + 1.0f;
      const float dashes[] = {3.0f, 3.0f};
      g.setColour(colour.withAlpha(alpha(0.45f)));
      g.drawDashedLine(juce::Line<float>(x, 0.0f, x, area.getY() - 2.0f), dashes, 2, 1.0f);
    }
  }
}

void Editor::paintCommentStrip(juce::Graphics& g) {
  const juce::Rectangle<int> bounds = pane(Pane::Comments).getLocalBounds();
  g.fillAll(theme::background.darker(0.15f));
  const ConstClipRef ref = clip();
  if (!ref) return;
  const Project& project = context_.session.project();
  const juce::Rectangle<int> dirty = g.getClipBounds();
  for (const BarInfo& bar : barsInRange(project, std::max(0.0, xToBeat(static_cast<float>(dirty.getX() - 1))),
                                        xToBeat(static_cast<float>(dirty.getRight() + 1)))) {
    g.setColour(theme::gridBeat.withAlpha(0.6f));
    g.fillRect(std::round(beatToX(bar.start)), 0.0f, 1.0f, static_cast<float>(bounds.getHeight()));
  }
  paintOutsideClip(g, bounds, *ref.clip);
  paintTimeSelection(g, bounds, true);

  const std::vector<ClipComment> comments = clipComments();
  for (const ClipComment& comment : comments) ui::paintCommentBand(g, comment.mark);
  for (const ClipComment& comment : comments) ui::paintCommentFlag(g, comment.mark, comment.mark.id == hoveredComment_);
  if (comments.empty() && shell_ != nullptr) {
    g.setColour(theme::textDim.withAlpha(0.55f));
    g.setFont(theme::font(10.5f));
    g.drawText("Comments: select notes and press Ctrl+Alt+M, or right-click an empty spot",
               bounds.withTrimmedLeft(6).withTrimmedBottom(1), juce::Justification::centredLeft, true);
  }
  g.setColour(theme::background);
  g.fillRect(0, bounds.getHeight() - 1, bounds.getWidth(), 1);
}

void Editor::paintTimeSelection(juce::Graphics& g, juce::Rectangle<int> area, bool ruler) {
  if (!timeSelectionShown()) return;
  const ui::TimeSelection& selection = shell_->state.timeSelection();
  const float x0 = beatToX(selection.start);
  const float x1 = beatToX(selection.end);
  if (x1 < static_cast<float>(area.getX()) || x0 > static_cast<float>(area.getRight())) return;
  const juce::Rectangle<float> band(x0, static_cast<float>(area.getY()), x1 - x0, static_cast<float>(area.getHeight()));
  g.setColour(theme::timeSelection.withAlpha(ruler ? 0.22f : 0.07f));
  g.fillRect(band);
  g.setColour(theme::timeSelection.withAlpha(ruler ? 0.85f : 0.6f));
  g.fillRect(band.withWidth(1.0f));
  g.fillRect(band.withLeft(x1 - 1.0f));
}

// --- the strip's mouse, hover and tooltips --------------------------------------------------

void Editor::commentsMouseDown(const juce::MouseEvent& e) {
  const std::vector<ClipComment> comments = clipComments();
  if (const ClipComment* hit = commentInStrip(comments, e.position)) {
    const std::string id = hit->mark.id;
    openCommentThread(id);
    return;
  }
  if (e.mods.isPopupMenu()) {
    showCommentMenu(Pane::Comments, e.position);
    return;
  }
  // Like the ruler: a click places the edit cursor, a drag selects a time range.
  gesture_.mode = Mode::EditCursor;
  gesture_.cursorAtDown = editCursor_;
  gesture_.timeAnchor = snapped(xToBeat(e.position.x), e.mods.isShiftDown());
  rulerMouseDrag(e);
}

void Editor::setHoveredComment(const std::string& id) {
  if (id == hoveredComment_) return;
  hoveredComment_ = id;
  pane(Pane::Comments).repaint();
  pane(Pane::Grid).repaint();
}

juce::String Editor::paneTooltip(Pane which) {
  if (!hasClip()) return {};
  const Project& project = context_.session.project();
  if (which == Pane::Comments) {
    if (const Comment* comment = project.findComment(hoveredComment_)) return ui::commentTooltip(project, *comment);
    if (shell_ == nullptr) return {};
    return "Comments on this clip, its track and the whole project here. Click a flag to open the thread; drag to "
           "select a time range; right-click to add a comment.";
  }
  if (which == Pane::Grid && gesture_.mode == Mode::None) {
    const juce::Point<float> mouse = pane(Pane::Grid).getMouseXYRelative().toFloat();
    if (noteAt(mouse, nullptr) >= 0) return {};
    if (const Comment* comment = project.findComment(commentInGrid(mouse, true)))
      return ui::commentTooltip(project, *comment);
  }
  return {};
}

void Editor::repaintComments() {
  updateCommentButton();
  pane(Pane::Comments).repaint();
  pane(Pane::Grid).repaint();
}

void Editor::updateCommentButton() {
  const Project& project = context_.session.project();
  const std::vector<ClipComment> comments = clipComments(false);
  std::vector<const Comment*> open;
  for (const ClipComment& item : comments) {
    const Comment* comment = project.findComment(item.mark.id);
    if (comment != nullptr && comment->isOpen() && !item.projectLevel) open.push_back(comment);
  }
  commentButton_.setComments(static_cast<int>(open.size()), ui::badgeColour(open));
  // The strip grows a second row of flags with the second comment; it does not
  // follow zoom or scroll, so the grid never jumps while the human looks around.
  const int levels = comments.size() >= 2 ? 2 : 1;
  if (levels != stripLevels_) {
    stripLevels_ = levels;
    resized();
    repaint();
  }
}

void Editor::openCommentThread(const std::string& commentId) {
  if (shell_ == nullptr || !shell_->openComment) return;
  std::vector<ClipComment> comments = clipComments();
  auto found = std::find_if(comments.begin(), comments.end(), [&](const ClipComment& c) { return c.mark.id == commentId; });
  if (found != comments.end() && found->mark.flag.isEmpty()) {
    // Scrolled out of view: bring its start in, so the thread points at its flag.
    scrollBeat_ = found->start - 24.0 / pixelsPerBeat_;
    clampView();
    updateScrollBars();
    repaintContent();
    comments = clipComments();
    found = std::find_if(comments.begin(), comments.end(), [&](const ClipComment& c) { return c.mark.id == commentId; });
  }
  juce::Rectangle<int> area = pane(Pane::Comments).getLocalBounds();
  if (found != comments.end() && !found->mark.flag.isEmpty()) area = found->mark.flag.getSmallestIntegerContainer();
  shell_->openComment(commentId, &pane(Pane::Comments), area);
}

// --- new comments --------------------------------------------------------------------------

ui::CommentDraft Editor::selectionDraft() const {
  ui::CommentDraft draft;
  const ConstClipRef ref = clip();
  if (!ref) return draft;
  draft.anchor.clip = clipId_;
  draft.anchor.track = trackId_;
  // Clip-relative, like the model; comment.add wants it inside the clip.
  const double length = ref.clip->length;
  if (!selection_.empty()) {
    double from = selection_.front().start;
    double to = from;
    int low = 127;
    int high = 0;
    for (const Note& note : selection_) {
      from = std::min(from, note.start);
      to = std::max(to, note.start + note.length);
      low = std::min(low, note.pitch);
      high = std::max(high, note.pitch);
    }
    from = std::max(0.0, from);
    to = std::min(to, length);
    if (from < length - kEps) {
      draft.anchor.start = from;
      if (to > from + kEps) draft.anchor.end = to;
    }
    draft.anchor.pitchLow = low;
    draft.anchor.pitchHigh = high;
    return draft;
  }
  if (const auto range = clipTimeRange()) {
    draft.anchor.start = range->first - ref.clip->start;
    draft.anchor.end = range->second - ref.clip->start;
  }
  return draft;
}

juce::String Editor::selectionDraftName() const {
  const ConstClipRef ref = clip();
  if (!ref) return "Comment";
  const ui::CommentDraft draft = selectionDraft();
  const CommentAnchor& anchor = draft.anchor;
  juce::String where;
  if (anchor.start) {
    const double start = ref.clip->start + *anchor.start;
    const std::optional<double> end = anchor.end ? std::optional<double>(ref.clip->start + *anchor.end) : std::nullopt;
    where = ui::rangeLabel(context_.session.project(), start, end);
  }
  if (!selection_.empty()) {
    const juce::String notes = notesText(*anchor.pitchLow, *anchor.pitchHigh);
    return "Comment on the selected notes (" + (where.isEmpty() ? notes : where + ", " + notes) + ")";
  }
  if (where.isNotEmpty()) return "Comment on " + where + " of this clip";
  return "Comment on this clip";
}

bool Editor::commentOnSelection() {
  if (shell_ == nullptr || !hasClip()) return false;
  ui::actions::newComment(*shell_, selectionDraft());
  return true;
}

void Editor::showCommentMenu(Pane which, juce::Point<float> position) {
  const ConstClipRef ref = clip();
  if (shell_ == nullptr || !ref) return;
  ui::Shell* s = shell_;
  const Project& project = context_.session.project();
  juce::PopupMenu menu;

  const ui::CommentDraft draft = selectionDraft();
  juce::PopupMenu::Item primary(selectionDraftName() + "...");
  primary.shortcutKeyDescription = "Ctrl+Alt+M";
  primary.action = [s, draft] { ui::actions::newComment(*s, draft); };
  menu.addItem(std::move(primary));

  // A point where the mouse is: in the grid on its pitch row, in the strip on no pitch.
  if (position.x >= 0.0f) {
    const double beat = snapped(xToBeat(position.x), false);
    if (beat > ref.clip->start - kEps && beat < ref.clip->end() - kEps) {
      ui::CommentDraft here;
      here.anchor.clip = clipId_;
      here.anchor.track = trackId_;
      here.anchor.start = std::max(0.0, beat - ref.clip->start);
      juce::String name = ui::rangeLabel(project, beat, std::nullopt);
      if (which == Pane::Grid) {
        const int pitch = yToPitch(position.y);
        here.anchor.pitchLow = here.anchor.pitchHigh = pitch;
        name = juce::String(pitchName(pitch)) + " at " + name;
      }
      menu.addItem("Comment here (" + name + ")...", [s, here] { ui::actions::newComment(*s, here); });
    }
  }

  const std::vector<ClipComment> comments = clipComments();
  if (!comments.empty()) {
    juce::PopupMenu list;
    juce::Component::SafePointer<Editor> self(this);
    for (const ClipComment& item : comments) {
      const Comment* comment = project.findComment(item.mark.id);
      if (comment == nullptr) continue;
      juce::PopupMenu::Item entry(ui::toJuce(comment->id) + "  " + ui::firstLine(comment->text, 60));
      entry.colour = item.mark.colour;
      entry.action = [self, id = comment->id] {
        if (self != nullptr) self->openCommentThread(id);
      };
      list.addItem(std::move(entry));
    }
    menu.addSeparator();
    menu.addSubMenu("Comments here (" + juce::String(static_cast<int>(comments.size())) + ")", list);
  }
  menu.addSeparator();
  menu.addItem("Show resolved comments", true, showResolvedComments(),
               [s] { s->state.setShowResolvedComments(!s->state.showResolvedComments()); });

  juce::PopupMenu::Options options;
  if (position.x < 0.0f) options = options.withTargetComponent(&commentButton_);
  menu.showMenuAsync(options);
}

// --- the window's time selection -------------------------------------------------------------

bool Editor::timeSelectionShown() const {
  if (shell_ == nullptr || trackId_.empty()) return false;
  const ui::TimeSelection& selection = shell_->state.timeSelection();
  return !selection.empty() && (selection.tracks.empty() || containsTrack(selection.tracks, trackId_));
}

std::optional<std::pair<double, double>> Editor::clipTimeRange() const {
  const ConstClipRef ref = clip();
  if (!ref || !timeSelectionShown()) return std::nullopt;
  const ui::TimeSelection& selection = shell_->state.timeSelection();
  const double from = std::max(selection.start, ref.clip->start);
  const double to = std::min(selection.end, ref.clip->end());
  if (to <= from + kEps) return std::nullopt;
  return std::make_pair(from, to);
}

void Editor::setTimeRange(double from, double to) {
  if (shell_ == nullptr || trackId_.empty()) return;
  ui::TimeSelection selection;
  selection.start = from;
  selection.end = to;
  selection.tracks = {trackId_};
  shell_->state.setTimeSelection(std::move(selection));
}

void Editor::clearTimeRange() {
  if (timeSelectionShown()) shell_->state.clearTimeSelection();
}

void Editor::selectionChanged() {
  const ui::TimeSelection& now = shell_->state.timeSelection();
  if (now == shownTimeSelection_) return;
  shownTimeSelection_ = now;
  if (!hasClip()) return;
  for (const Pane p : {Pane::Ruler, Pane::Comments, Pane::Grid}) pane(p).repaint();
}

void Editor::viewChanged() {
  const bool resolved = shell_->state.showResolvedComments();
  if (resolved == shownResolved_) return;
  shownResolved_ = resolved;
  repaintComments();
}

}  // namespace maxdaw::pianoroll
