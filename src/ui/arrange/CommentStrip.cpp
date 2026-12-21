#include "ui/arrange/CommentStrip.h"

#include "ui/Theme.h"
#include "ui/arrange/TimelineGrid.h"
#include "ui/comments/CommentModel.h"
#include "ui/util/UiText.h"

namespace maxdaw::ui {

CommentStrip::CommentStrip(Shell& shell) : shell_(shell) {
  setOpaque(true);
  shell_.session().addListener(this);
  shell_.state.addListener(this);
}

CommentStrip::~CommentStrip() {
  shell_.state.removeListener(this);
  shell_.session().removeListener(this);
}

void CommentStrip::projectChanged(const ChangeSet& changes, const Project&) {
  if (changes.reset || changes.comments || changes.tempo || changes.structure) repaint();
}

void CommentStrip::paint(juce::Graphics& g) {
  const Project& project = shell_.project();
  const UiState& state = shell_.state;
  g.fillAll(theme::background.darker(0.15f));
  for (const auto& line : visibleGridLines(project, state, getWidth()))
    if (line.level == GridLine::Level::Bar) {
      g.setColour(theme::gridBeat.withAlpha(0.6f));
      g.fillRect(line.x, 0.0f, 1.0f, static_cast<float>(getHeight()));
    }

  const TimeSelection& selection = state.timeSelection();
  if (!selection.empty()) {
    const auto x0 = static_cast<float>(state.beatToX(selection.start));
    const auto x1 = static_cast<float>(state.beatToX(selection.end));
    // Brighter when the selection is the project's own (no track): what a comment
    // added here would be anchored to.
    g.setColour(theme::timeSelection.withAlpha(selection.tracks.empty() ? 0.28f : 0.1f));
    g.fillRect(juce::Rectangle<float>(x0, 0.0f, x1 - x0, static_cast<float>(getHeight())));
  }

  marks_ = stripCommentMarks(project, state, {getWidth(), getHeight()});
  for (const auto& mark : marks_) paintCommentBand(g, mark);
  for (const auto& mark : marks_) paintCommentFlag(g, mark, mark.id == hovered_);

  g.setColour(theme::background);
  g.fillRect(0, getHeight() - 1, getWidth(), 1);
}

double CommentStrip::snapped(const juce::MouseEvent& e) const {
  const double beat = shell_.state.xToBeat(e.x);
  return e.mods.isAltDown() ? std::max(0.0, beat) : snapBeat(shell_.project(), shell_.state.snap(), beat);
}

void CommentStrip::mouseMove(const juce::MouseEvent& e) {
  const CommentMark* mark = commentMarkAt(marks_, e.position);
  const std::string id = mark != nullptr ? mark->id : std::string();
  setMouseCursor(mark != nullptr ? juce::MouseCursor::PointingHandCursor : juce::MouseCursor::NormalCursor);
  if (id != hovered_) {
    hovered_ = id;
    repaint();
  }
}

void CommentStrip::mouseExit(const juce::MouseEvent&) {
  if (hovered_.empty()) return;
  hovered_.clear();
  repaint();
}

juce::String CommentStrip::getTooltip() {
  if (hovered_.empty())
    return "Project comments. Right-click to add one here; drag to select a time range for the whole project.";
  const Comment* comment = shell_.project().findComment(hovered_);
  return comment != nullptr ? commentTooltip(shell_.project(), *comment) : juce::String();
}

void CommentStrip::mouseDown(const juce::MouseEvent& e) {
  dragging_ = false;
  if (const CommentMark* mark = commentMarkAt(marks_, e.position)) {
    const std::string id = mark->id;
    actions::openComment(shell_, id, this, mark->flag.getSmallestIntegerContainer());
    return;
  }
  if (e.mods.isPopupMenu()) {
    showMenu(snapped(e));
    return;
  }
  dragAnchor_ = snapped(e);
  dragging_ = true;
}

void CommentStrip::mouseDrag(const juce::MouseEvent& e) {
  if (!dragging_ || e.getDistanceFromDragStart() < 4) return;
  const double beat = snapped(e);
  TimeSelection selection;
  selection.start = std::min(beat, dragAnchor_);
  selection.end = std::max(beat, dragAnchor_);
  shell_.state.setTimeSelection(std::move(selection));
}

void CommentStrip::mouseUp(const juce::MouseEvent& e) {
  if (dragging_ && e.getDistanceFromDragStart() < 4) {
    shell_.state.clearTimeSelection();
    actions::seek(shell_, snapped(e));
  }
  dragging_ = false;
}

void CommentStrip::mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) {
  if (auto* parent = getParentComponent()) parent->mouseWheelMove(e.getEventRelativeTo(parent), wheel);
}

void CommentStrip::showMenu(double beat) {
  Shell* s = &shell_;
  const Project& project = shell_.project();
  juce::PopupMenu menu;
  const TimeSelection& selection = shell_.state.timeSelection();
  if (!selection.empty()) {
    CommentDraft onSelection;
    onSelection.anchor.start = selection.start;
    onSelection.anchor.end = selection.end;
    menu.addItem("Add project comment on " + rangeLabel(project, selection.start, selection.end) + "...",
                 [s, onSelection] { actions::newComment(*s, onSelection); });
  }
  CommentDraft here;
  here.anchor.start = beat;
  menu.addItem("Add project comment here (" + rangeLabel(project, beat, std::nullopt) + ")...",
               [s, here] { actions::newComment(*s, here); });
  menu.addItem("Add comment about the whole project...", [s] { actions::newComment(*s, CommentDraft{}); });
  menu.addSeparator();
  menu.addItem("Show resolved comments", true, shell_.state.showResolvedComments(),
               [s] { s->state.setShowResolvedComments(!s->state.showResolvedComments()); });
  menu.addItem("Comments panel", [s] { s->state.setLowerPane(Pane::Comments); });
  menu.showMenuAsync(juce::PopupMenu::Options());
}

}  // namespace maxdaw::ui
