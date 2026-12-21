#include "ui/arrange/ArrangeView.h"

#include <cmath>

#include "ui/Theme.h"
#include "ui/comments/CommentMarks.h"
#include "ui/comments/CommentModel.h"

namespace maxdaw::ui {

namespace {
constexpr int kScrollBarSize = 14;
const Snap kSnapChoices[] = {Snap::Bar,       Snap::Half,          Snap::Quarter,          Snap::Eighth,
                             Snap::Sixteenth, Snap::EighthTriplet, Snap::SixteenthTriplet, Snap::Off};
}  // namespace

// A one-pixel line over the ruler and the canvas. It is its own component so that
// moving it 30 times a second repaints two thin strips and not the clips.
class ArrangeView::Playhead final : public juce::Component {
 public:
  Playhead() { setInterceptsMouseClicks(false, false); }
  void paint(juce::Graphics& g) override {
    g.setColour(theme::playhead);
    g.fillRect(getWidth() / 2, 0, 1, getHeight());
    juce::Path head;
    const float centre = static_cast<float>(getWidth()) * 0.5f + 0.5f;
    head.addTriangle(centre - 5.0f, 0.0f, centre + 5.0f, 0.0f, centre, 7.0f);
    g.fillPath(head);
  }
};

ArrangeView::ArrangeView(Shell& shell)
    : shell_(shell), ruler_(shell), commentStrip_(shell), headers_(shell), canvas_(shell) {
  snapCaption_.setText("Snap", juce::dontSendNotification);
  snapCaption_.setFont(theme::font(11.0f));
  snapCaption_.setColour(juce::Label::textColourId, theme::textDim);
  addAndMakeVisible(snapCaption_);

  int itemId = 1;
  for (const Snap choice : kSnapChoices) snap_.addItem(snapName(choice), itemId++);
  snap_.setTooltip("Grid that clips and the cursor snap to (hold Alt to bypass)");
  snap_.setWantsKeyboardFocus(false);
  snap_.onChange = [this] {
    const int index = snap_.getSelectedItemIndex();
    if (index >= 0) shell_.state.setSnap(kSnapChoices[index]);
  };
  addAndMakeVisible(snap_);

  addTrack_.setTooltip("Add a track (Ctrl+T)");
  addTrack_.onClick = [this] { shell_.runner.run("track.add"); };
  addAndMakeVisible(addTrack_);

  comments_.setTooltip("Open the comments panel");
  comments_.onClick = [this] { shell_.state.setLowerPane(Pane::Comments); };
  addAndMakeVisible(comments_);
  addComment_.setTooltip("Comment on the selection: the time selection, the selected clip or track (Ctrl+Alt+M)");
  addComment_.onClick = [this] { actions::newComment(shell_, draftFromSelection(shell_)); };
  addAndMakeVisible(addComment_);
  updateCommentSummary();

  addAndMakeVisible(ruler_);
  addAndMakeVisible(commentStrip_);
  addAndMakeVisible(headers_);
  addAndMakeVisible(canvas_);
  horizontal_.setAutoHide(false);
  vertical_.setAutoHide(false);
  horizontal_.addListener(this);
  vertical_.addListener(this);
  addAndMakeVisible(horizontal_);
  addAndMakeVisible(vertical_);
  playhead_ = std::make_unique<Playhead>();
  addAndMakeVisible(*playhead_);

  shell_.session().addListener(this);
  shell_.state.addListener(this);
  shell_.monitor.addListener(this);
  viewChanged();
}

ArrangeView::~ArrangeView() {
  shell_.monitor.removeListener(this);
  shell_.state.removeListener(this);
  shell_.session().removeListener(this);
  horizontal_.removeListener(this);
  vertical_.removeListener(this);
}

void ArrangeView::paint(juce::Graphics& g) {
  g.fillAll(theme::background);
  g.setColour(theme::panel);
  g.fillRect(0, 0, theme::trackHeaderWidth, theme::rulerHeight);
  g.setColour(theme::background.darker(0.15f));
  g.fillRect(0, theme::rulerHeight, theme::trackHeaderWidth, theme::commentStripHeight);
  g.setColour(theme::background);
  g.fillRect(0, theme::rulerHeight - 1, theme::trackHeaderWidth, 1);
  g.fillRect(0, theme::rulerHeight + theme::commentStripHeight - 1, theme::trackHeaderWidth, 1);
  g.fillRect(theme::trackHeaderWidth - 1, 0, 1, getHeight());
}

void ArrangeView::updateCommentSummary() {
  const Project& project = shell_.project();
  int open = 0;
  int forHuman = 0;
  for (const auto& comment : project.comments) {
    if (!comment.isOpen()) continue;
    ++open;
    if (comment.assignee != "agent") ++forHuman;
  }
  juce::String text = open == 0 ? juce::String("No open comments") : juce::String(open) + (open == 1 ? " open comment" : " open comments");
  if (forHuman > 0) text += juce::String::fromUTF8(" \xc2\xb7 ") + juce::String(forHuman) + " for you";
  comments_.setButtonText(text);
  comments_.setColour(juce::TextButton::textColourOffId, forHuman > 0 ? theme::commentHuman.brighter(0.3f)
                                                                     : (open > 0 ? theme::commentAgent : theme::textDim));
}

juce::Rectangle<int> ArrangeView::timelineArea() const {
  return getLocalBounds().withTrimmedLeft(theme::trackHeaderWidth).withTrimmedRight(kScrollBarSize).withTrimmedBottom(kScrollBarSize);
}

void ArrangeView::resized() {
  const auto timeline = timelineArea();
  auto corner = juce::Rectangle<int>(0, 0, theme::trackHeaderWidth - 1, theme::rulerHeight - 1).reduced(6, 3);
  addTrack_.setBounds(corner.removeFromLeft(64));
  snap_.setBounds(corner.removeFromRight(74));
  snapCaption_.setBounds(corner.removeFromRight(36));

  constexpr int top = theme::rulerHeight + theme::commentStripHeight;
  auto commentRow = juce::Rectangle<int>(0, theme::rulerHeight, theme::trackHeaderWidth - 1, theme::commentStripHeight - 1);
  addComment_.setBounds(commentRow.removeFromRight(72).reduced(2, 1));
  comments_.setBounds(commentRow.reduced(4, 1));

  ruler_.setBounds(timeline.withHeight(theme::rulerHeight));
  commentStrip_.setBounds(timeline.getX(), theme::rulerHeight, timeline.getWidth(), theme::commentStripHeight);
  canvas_.setBounds(timeline.withTrimmedTop(top));
  headers_.setBounds(0, top, theme::trackHeaderWidth - 1, timeline.getHeight() - top);
  horizontal_.setBounds(timeline.getX(), timeline.getBottom(), timeline.getWidth(), kScrollBarSize);
  vertical_.setBounds(timeline.getRight(), top, kScrollBarSize, timeline.getHeight() - top);
  updateScrollBars();
  updatePlayhead(false);
}

double ArrangeView::contentBeats() const {
  // Room to work past the end of the song: at least one more screen, at least 32 bars.
  const double visible = canvas_.getWidth() / shell_.state.pixelsPerBeat();
  const double used = std::max({shell_.project().lengthBeats(), shell_.monitor.positionBeats(), shell_.project().loop.end});
  return std::max(128.0, used + visible);
}

void ArrangeView::updateScrollBars() {
  const UiState& state = shell_.state;
  updatingScrollBars_ = true;
  const double visibleBeats = canvas_.getWidth() / state.pixelsPerBeat();
  horizontal_.setRangeLimits(0.0, std::max(contentBeats(), state.scrollBeats() + visibleBeats));
  horizontal_.setCurrentRange(state.scrollBeats(), visibleBeats, juce::dontSendNotification);
  horizontal_.setSingleStepSize(std::max(1.0, visibleBeats / 16.0));

  const int trackCount = static_cast<int>(shell_.project().tracks.size());
  const double contentHeight = (trackCount + 1) * state.trackHeight();
  const double visibleHeight = canvas_.getHeight();
  vertical_.setRangeLimits(0.0, std::max(contentHeight, visibleHeight));
  vertical_.setCurrentRange(state.scrollY(), visibleHeight, juce::dontSendNotification);
  vertical_.setSingleStepSize(state.trackHeight() / 2.0);
  updatingScrollBars_ = false;

  // The content got shorter (tracks removed, zoomed out): do not leave the view past its end.
  const int maxScrollY = std::max(0, static_cast<int>(contentHeight - visibleHeight));
  if (state.scrollY() > maxScrollY) shell_.state.setScrollY(maxScrollY);
}

void ArrangeView::scrollBarMoved(juce::ScrollBar* bar, double newRangeStart) {
  if (updatingScrollBars_) return;
  if (bar == &horizontal_)
    shell_.state.setScrollBeats(newRangeStart);
  else
    shell_.state.setScrollY(juce::roundToInt(newRangeStart));
}

void ArrangeView::projectChanged(const ChangeSet& changes, const Project&) {
  if (changes.reset) {
    shell_.state.setScrollBeats(0);
    shell_.state.setScrollY(0);
  }
  if (changes.reset || changes.structure || !changes.clips.empty() || changes.transport) updateScrollBars();
  if (changes.reset || changes.tempo) updatePlayhead(false);
  if (changes.reset || changes.comments) updateCommentSummary();
}

void ArrangeView::reveal(double beat, int trackIndex) {
  UiState& state = shell_.state;
  const int width = canvas_.getWidth();
  if (beat >= 0.0 && width > 0) {
    const double x = state.beatToX(beat);
    if (x < 0.0 || x > width - 40.0) state.setScrollBeats(std::max(0.0, beat - (width * 0.2) / state.pixelsPerBeat()));
  }
  const int height = canvas_.getHeight();
  if (trackIndex >= 0 && height > 0) {
    const int rowHeight = state.trackHeight();
    const int rowTop = trackIndex * rowHeight;
    if (rowTop < state.scrollY() || rowTop + rowHeight > state.scrollY() + height)
      state.setScrollY(std::max(0, rowTop - std::max(0, height - rowHeight) / 2));
  }
}

juce::Rectangle<int> ArrangeView::commentArea(const std::string& commentId) const {
  const Project& project = shell_.project();
  const UiState& state = shell_.state;
  const auto find = [&commentId](const std::vector<CommentMark>& marks) {
    for (const auto& mark : marks)
      if (mark.id == commentId) return mark.flag.getSmallestIntegerContainer();
    return juce::Rectangle<int>();
  };
  if (auto area = find(laneCommentMarks(project, state, {canvas_.getWidth(), canvas_.getHeight()}));
      !area.isEmpty() && area.intersects(canvas_.getLocalBounds()))
    return area.getIntersection(canvas_.getLocalBounds()) + canvas_.getPosition();
  if (auto area = find(stripCommentMarks(project, state, {commentStrip_.getWidth(), commentStrip_.getHeight()}));
      !area.isEmpty() && area.intersects(commentStrip_.getLocalBounds()))
    return area.getIntersection(commentStrip_.getLocalBounds()) + commentStrip_.getPosition();
  // A remark about a whole track or one of its plugins: its header.
  if (const Comment* comment = project.findComment(commentId)) {
    const CommentPlace place = placeOf(project, *comment);
    if (place.trackIndex >= 0 && !place.orphaned) {
      const int rowHeight = state.trackHeight();
      const juce::Rectangle<int> row(headers_.getX(), headers_.getY() + place.trackIndex * rowHeight - state.scrollY(),
                                     headers_.getWidth(), rowHeight);
      return row.getIntersection(headers_.getBounds());
    }
  }
  return {};
}

void ArrangeView::viewChanged() {
  for (int i = 0; i < static_cast<int>(std::size(kSnapChoices)); ++i)
    if (kSnapChoices[i] == shell_.state.snap()) snap_.setSelectedItemIndex(i, juce::dontSendNotification);
  updateScrollBars();
  updatePlayhead(false);
}

void ArrangeView::positionChanged(double) { updatePlayhead(shell_.monitor.isPlaying()); }

void ArrangeView::transportStateChanged() { updatePlayhead(shell_.monitor.isPlaying()); }

void ArrangeView::updatePlayhead(bool follow) {
  const auto timeline = timelineArea();
  UiState& state = shell_.state;
  const double beat = shell_.monitor.positionBeats();
  double x = state.beatToX(beat);
  // Page the view when playback runs off the right edge (or was moved out of sight).
  if (follow && timeline.getWidth() > 80 && !juce::ModifierKeys::currentModifiers.isAnyMouseButtonDown() &&
      (x > timeline.getWidth() - 24 || x < 0)) {
    state.setScrollBeats(std::max(0.0, beat - 48.0 / state.pixelsPerBeat()));
    x = state.beatToX(beat);
  }
  const int pixel = static_cast<int>(std::floor(x));
  const bool visible = pixel >= 0 && pixel < timeline.getWidth();
  playhead_->setVisible(visible);
  if (visible) playhead_->setBounds(timeline.getX() + pixel - 5, timeline.getY(), 11, timeline.getHeight());
}

void ArrangeView::mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) {
  UiState& state = shell_.state;
  const auto timeline = timelineArea();
  const double amount = std::abs(wheel.deltaY) > std::abs(wheel.deltaX) ? wheel.deltaY : wheel.deltaX;
  if (amount == 0.0) return;
  if (e.mods.isCommandDown()) {
    const double anchorX = juce::jlimit(0, timeline.getWidth(), e.x - timeline.getX());
    state.setPixelsPerBeat(state.pixelsPerBeat() * std::pow(1.25, amount * 4.0), state.xToBeat(anchorX), anchorX);
  } else if (e.mods.isAltDown()) {
    zoomVertically(juce::roundToInt(amount * 48.0));
  } else if (e.mods.isShiftDown() || std::abs(wheel.deltaX) > std::abs(wheel.deltaY)) {
    state.setScrollBeats(state.scrollBeats() - amount * 240.0 / state.pixelsPerBeat());
  } else {
    const int maxScroll = std::max(0, juce::roundToInt(vertical_.getMaximumRangeLimit() - vertical_.getCurrentRangeSize()));
    state.setScrollY(juce::jlimit(0, maxScroll, state.scrollY() - juce::roundToInt(amount * 160.0)));
  }
}

void ArrangeView::zoomHorizontally(double factor) {
  UiState& state = shell_.state;
  const int width = canvas_.getWidth();
  const double playheadX = state.beatToX(shell_.monitor.positionBeats());
  const double anchorX = (playheadX >= 0 && playheadX <= width) ? playheadX : width * 0.5;
  state.setPixelsPerBeat(state.pixelsPerBeat() * factor, state.xToBeat(anchorX), anchorX);
}

void ArrangeView::zoomVertically(int deltaPixels) {
  UiState& state = shell_.state;
  if (deltaPixels == 0) return;
  // Keep the same track at the top while its height changes.
  const double topRow = static_cast<double>(state.scrollY()) / state.trackHeight();
  state.setTrackHeight(state.trackHeight() + deltaPixels);
  state.setScrollY(juce::roundToInt(topRow * state.trackHeight()));
}

void ArrangeView::zoomToFit() {
  UiState& state = shell_.state;
  const double length = std::max(16.0, shell_.project().lengthBeats());
  const int width = std::max(100, canvas_.getWidth() - 40);
  state.setPixelsPerBeat(width / length, 0.0, UiState::kTimelinePad);
  state.setScrollBeats(0.0);
}

void ArrangeView::showRange(double start, double end) {
  UiState& state = shell_.state;
  const int width = std::max(100, canvas_.getWidth() - 40);
  state.setPixelsPerBeat(width / std::max(1.0, end - start), start, UiState::kTimelinePad);
  state.setScrollBeats(std::max(0.0, start));
}

void ArrangeView::fitTrackHeights() {
  UiState& state = shell_.state;
  const int rows = std::max<int>(1, static_cast<int>(shell_.project().tracks.size()));
  if (canvas_.getHeight() > 0) state.setTrackHeight(canvas_.getHeight() / rows);
  state.setScrollY(0);
}

std::pair<int, int> ArrangeView::rowsInView() const {
  const UiState& state = shell_.state;
  const int tracks = static_cast<int>(shell_.project().tracks.size());
  const int height = std::max(1, state.trackHeight());
  const int first = (state.scrollY() + height - 1) / height;
  const int last = std::min(tracks - 1, (state.scrollY() + canvas_.getHeight()) / height - 1);
  if (tracks == 0 || last < first) return {0, -1};
  return {first, last};
}

}  // namespace maxdaw::ui
