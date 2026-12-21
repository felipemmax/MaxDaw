#include "ui/comments/CommentMarks.h"

#include <algorithm>
#include <map>

#include "ui/Theme.h"
#include "ui/comments/CommentModel.h"

namespace maxdaw::ui {

namespace {

constexpr float kMaxFlagWidth = 190.0f;
constexpr float kFlagGap = 3.0f;
const juce::Colour kInk{0xff1b1d21};

juce::Font flagFont(float flagHeight) { return theme::font(juce::jlimit(9.5f, 11.5f, flagHeight - 4.0f)); }

float glyphWidth(float flagHeight) { return flagHeight * 0.8f; }

float repliesWidth(int replies) { return replies > 0 ? 17.0f + (replies > 9 ? 6.0f : 0.0f) : 0.0f; }

// Sets the flag's size from its caption; returns the width it would like.
float wantedFlagWidth(const CommentMark& mark, float flagHeight) {
  const float text = mark.caption.isEmpty() ? 0.0f : juce::GlyphArrangement::getStringWidth(flagFont(flagHeight), mark.caption) + 5.0f;
  return std::min(kMaxFlagWidth, 5.0f + glyphWidth(flagHeight) + 3.0f + text + repliesWidth(mark.replies));
}

float iconOnlyWidth(float flagHeight) { return 5.0f + glyphWidth(flagHeight) + 4.0f; }

CommentMark baseMark(const Comment& comment) {
  CommentMark mark;
  mark.id = comment.id;
  mark.colour = commentColour(comment);
  mark.caption = firstLine(comment.text, 48);
  mark.replies = static_cast<int>(comment.replies.size());
  mark.resolved = !comment.isOpen();
  return mark;
}

// Places the flags of one row: left to right, each on the lowest level where it does
// not overlap the previous flag; when no level is free it shrinks to the glyph.
void placeFlags(std::vector<CommentMark*>& row, float baseline, float flagHeight, int levels, float canvasWidth) {
  std::sort(row.begin(), row.end(), [](const CommentMark* a, const CommentMark* b) { return a->band.getX() < b->band.getX(); });
  std::vector<float> rightEdge(static_cast<std::size_t>(std::max(1, levels)), -1.0e9f);
  for (CommentMark* mark : row) {
    // Like clip names, a flag stays in view while its range is partly scrolled out.
    const float x = juce::jlimit(0.0f, std::max(0.0f, canvasWidth - iconOnlyWidth(flagHeight)),
                                 mark->wholeClip ? mark->band.getX() + 2.0f : mark->band.getX());
    float width = wantedFlagWidth(*mark, flagHeight);
    std::size_t level = rightEdge.size();
    for (std::size_t i = 0; i < rightEdge.size(); ++i)
      if (x >= rightEdge[i] + kFlagGap) {
        level = i;
        break;
      }
    if (level == rightEdge.size()) {
      level = static_cast<std::size_t>(std::min_element(rightEdge.begin(), rightEdge.end()) - rightEdge.begin());
      width = iconOnlyWidth(flagHeight);
      mark->caption.clear();
      mark->replies = 0;
    }
    const float y = baseline - flagHeight - static_cast<float>(level) * (flagHeight + 2.0f);
    mark->flag = {x, y, width, flagHeight};
    rightEdge[level] = x + width;
  }
}

}  // namespace

std::vector<CommentMark> laneCommentMarks(const Project& project, const UiState& state, juce::Point<int> size) {
  std::vector<CommentMark> marks;
  const int rowHeight = state.trackHeight();
  const float width = static_cast<float>(size.x);
  std::vector<int> rows;
  for (const auto& comment : project.comments) {
    if (!commentVisible(comment, state.showResolvedComments())) continue;
    const CommentPlace place = placeOf(project, comment);
    if (!place.onLane()) continue;
    const float top = static_cast<float>(place.trackIndex * rowHeight - state.scrollY());
    if (top + static_cast<float>(rowHeight) < 0.0f || top > static_cast<float>(size.y)) continue;
    CommentMark mark = baseMark(comment);
    const float laneTop = top + 1.0f;
    const float laneHeight = static_cast<float>(rowHeight) - 3.0f;
    if (place.timed) {
      const auto x0 = static_cast<float>(state.beatToX(place.start));
      const auto x1 = static_cast<float>(state.beatToX(place.end));
      if (x1 < -2.0f || x0 > width + 2.0f) continue;
      mark.point = place.isPoint();
      mark.band = mark.point ? juce::Rectangle<float>(x0 - 1.0f, laneTop, 2.0f, laneHeight)
                             : juce::Rectangle<float>(x0, laneTop, x1 - x0, laneHeight);
    } else {
      const auto ref = project.findClip(place.clipId);
      if (!ref) continue;
      const auto x0 = static_cast<float>(state.beatToX(ref.clip->start));
      const auto x1 = static_cast<float>(state.beatToX(ref.clip->end()));
      if (x1 < -2.0f || x0 > width + 2.0f) continue;
      mark.wholeClip = true;
      mark.band = {x0, laneTop, std::max(2.0f, x1 - x0), laneHeight};
    }
    marks.push_back(std::move(mark));
    rows.push_back(place.trackIndex);
  }

  const float flagHeight = juce::jlimit(11.0f, 16.0f, static_cast<float>(rowHeight) - 10.0f);
  const int levels = juce::jlimit(1, 3, static_cast<int>((static_cast<float>(rowHeight) - 20.0f) / (flagHeight + 2.0f)));
  std::map<int, std::vector<CommentMark*>> byRow;
  for (std::size_t i = 0; i < marks.size(); ++i) byRow[rows[i]].push_back(&marks[i]);
  for (auto& [row, members] : byRow) {
    const float bottom = static_cast<float>((row + 1) * rowHeight - state.scrollY()) - 4.0f;
    placeFlags(members, bottom, flagHeight, levels, width);
  }
  return marks;
}

std::vector<CommentMark> stripCommentMarks(const Project& project, const UiState& state, juce::Point<int> size) {
  std::vector<CommentMark> marks;
  const float width = static_cast<float>(size.x);
  const float height = static_cast<float>(size.y);
  for (const auto& comment : project.comments) {
    if (!commentVisible(comment, state.showResolvedComments())) continue;
    const CommentPlace place = placeOf(project, comment);
    if (!place.onStrip()) continue;
    const auto x0 = static_cast<float>(state.beatToX(place.start));
    const auto x1 = static_cast<float>(state.beatToX(place.end));
    if (x1 < -2.0f || x0 > width + 2.0f) continue;
    CommentMark mark = baseMark(comment);
    mark.bar = true;
    mark.point = place.isPoint();
    mark.band = mark.point ? juce::Rectangle<float>(x0 - 1.0f, 0.0f, 2.0f, height)
                           : juce::Rectangle<float>(x0, height - 3.0f, x1 - x0, 3.0f);
    marks.push_back(std::move(mark));
  }
  std::vector<CommentMark*> row;
  for (auto& mark : marks) row.push_back(&mark);
  placeFlags(row, height - 3.0f, height - 4.0f, 1, width);
  return marks;
}

void paintCommentBand(juce::Graphics& g, const CommentMark& mark) {
  const float strength = mark.resolved ? 0.55f : 1.0f;
  const juce::Colour colour = mark.colour;
  if (mark.wholeClip) {
    g.setColour(colour.withAlpha(0.95f * strength));
    g.drawRoundedRectangle(mark.band.reduced(0.5f), 3.0f, 2.0f);
    return;
  }
  if (mark.point) {
    g.setColour(colour.withAlpha(0.9f * strength));
    g.fillRect(mark.band);
    return;
  }
  if (mark.bar) {
    g.setColour(colour.withAlpha(0.85f * strength));
    g.fillRect(mark.band);
    return;
  }
  const auto band = mark.band;
  g.setColour(colour.withAlpha(0.13f * strength));
  g.fillRect(band);
  g.setColour(colour.withAlpha(0.9f * strength));
  g.fillRect(band.withHeight(2.0f));
  g.fillRect(band.withWidth(std::min(2.0f, band.getWidth())));
  g.setColour(colour.withAlpha(0.55f * strength));
  g.fillRect(band.withLeft(std::max(band.getX(), band.getRight() - 1.0f)));
}

void paintCommentFlag(juce::Graphics& g, const CommentMark& mark, bool hovered) {
  const auto flag = mark.flag;
  if (flag.isEmpty()) return;
  juce::Colour fill = mark.colour;
  if (hovered) fill = fill.brighter(0.3f);
  g.setColour(juce::Colours::black.withAlpha(0.35f));
  g.fillRoundedRectangle(flag.translated(0.0f, 1.0f), 3.0f);
  g.setColour(fill);
  g.fillRoundedRectangle(flag, 3.0f);
  if (hovered) {
    g.setColour(juce::Colours::white.withAlpha(0.9f));
    g.drawRoundedRectangle(flag.reduced(0.5f), 3.0f, 1.0f);
  }

  const float height = flag.getHeight();
  const float glyph = glyphWidth(height);
  paintBubbleGlyph(g, juce::Rectangle<float>(flag.getX() + 5.0f, flag.getY() + height * 0.2f, glyph, height * 0.64f),
                   kInk.withAlpha(0.85f));
  auto text = flag.withTrimmedLeft(5.0f + glyph + 3.0f).withTrimmedRight(3.0f);
  if (mark.replies > 0) {
    const auto pill = text.removeFromRight(repliesWidth(mark.replies) - 3.0f).reduced(0.0f, 2.5f);
    g.setColour(kInk.withAlpha(0.7f));
    g.fillRoundedRectangle(pill, pill.getHeight() * 0.5f);
    g.setColour(fill);
    g.setFont(theme::font(std::max(8.0f, pill.getHeight() - 1.0f), true));
    g.drawText(juce::String(mark.replies), pill, juce::Justification::centred, false);
    text.removeFromRight(2.0f);
  }
  if (mark.caption.isNotEmpty() && text.getWidth() > 8.0f) {
    g.setColour(kInk);
    g.setFont(flagFont(height));
    g.drawText(mark.caption, text, juce::Justification::centredLeft, true);
  }
}

const CommentMark* commentMarkAt(const std::vector<CommentMark>& marks, juce::Point<float> point) {
  for (auto it = marks.rbegin(); it != marks.rend(); ++it)
    if (it->flag.expanded(1.0f).contains(point)) return &*it;
  return nullptr;
}

void paintTimeSelection(juce::Graphics& g, const Project& project, const UiState& state, juce::Rectangle<int> area,
                        bool rowsAreTracks) {
  const TimeSelection& selection = state.timeSelection();
  if (selection.empty()) return;
  const auto x0 = static_cast<float>(state.beatToX(selection.start));
  const auto x1 = static_cast<float>(state.beatToX(selection.end));
  if (x1 < 0.0f || x0 > static_cast<float>(area.getRight())) return;
  const auto top = static_cast<float>(area.getY());
  const auto height = static_cast<float>(area.getHeight());
  g.setColour(theme::timeSelection.withAlpha(0.07f));
  g.fillRect(juce::Rectangle<float>(x0, top, x1 - x0, height));
  if (rowsAreTracks) {
    const int rowHeight = state.trackHeight();
    for (const auto& id : selection.tracks) {
      const int row = project.trackIndex(id);
      if (row < 0) continue;
      const auto y = static_cast<float>(row * rowHeight - state.scrollY());
      g.setColour(theme::timeSelection.withAlpha(0.2f));
      g.fillRect(juce::Rectangle<float>(x0, y, x1 - x0, static_cast<float>(rowHeight - 1)));
      g.setColour(theme::timeSelection.withAlpha(0.45f));
      g.fillRect(juce::Rectangle<float>(x0, y, x1 - x0, 1.0f));
      g.fillRect(juce::Rectangle<float>(x0, y + static_cast<float>(rowHeight - 2), x1 - x0, 1.0f));
    }
  }
  g.setColour(theme::timeSelection.withAlpha(0.8f));
  g.fillRect(juce::Rectangle<float>(x0, top, 1.0f, height));
  g.fillRect(juce::Rectangle<float>(x1 - 1.0f, top, 1.0f, height));
}

}  // namespace maxdaw::ui
