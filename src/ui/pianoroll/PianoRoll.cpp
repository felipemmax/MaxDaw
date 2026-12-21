#include "ui/pianoroll/PianoRoll.h"

#include <algorithm>
#include <cmath>

#include "core/music/CommandSupport.h"
#include "ui/pianoroll/PianoRollEditor.h"
#include "ui/util/Shell.h"

namespace maxdaw {

std::unique_ptr<PianoRoll> createPianoRoll(const UiContext& context, ui::Shell* shell) {
  return std::make_unique<pianoroll::Editor>(context, shell);
}

namespace pianoroll {

namespace {

constexpr int kToolbarHeight = 30;
constexpr int kScrollBarSize = 10;
constexpr int kDividerHeight = 4;
// The comment strip under the ruler: one row of flags, two once the clip has two
// comments (flags at one spot, like several on the whole clip, then stay readable).
constexpr int kCommentStripShort = 22;
constexpr int kCommentStripTall = 38;
constexpr int kMinRowHeight = 4;
constexpr int kMaxRowHeight = 40;
constexpr double kMinPixelsPerBeat = 0.02;
constexpr double kMaxPixelsPerBeat = 1200;
constexpr int kGridDivisions[] = {1, 2, 4, 8, 16, 32, 64};

bool containsId(const std::vector<std::string>& ids, const std::string& id) {
  return std::find(ids.begin(), ids.end(), id) != ids.end();
}

// The two tool buttons: a flat toggle with a drawn glyph instead of a caption.
class IconButton final : public juce::Button {
 public:
  IconButton(const juce::String& name, juce::Path glyph) : juce::Button(name), glyph_(std::move(glyph)) {
    setWantsKeyboardFocus(false);
  }

  void paintButton(juce::Graphics& g, bool over, bool down) override {
    const auto bounds = getLocalBounds().toFloat().reduced(0.5f);
    juce::Colour fill = getToggleState() ? theme::accent : theme::panelRaised;
    if (down || over) fill = fill.brighter(down ? 0.2f : 0.1f);
    g.setColour(fill);
    g.fillRoundedRectangle(bounds, 3.0f);
    g.setColour(getToggleState() ? juce::Colours::white : theme::text);
    const auto box = glyph_.getBounds();
    g.fillPath(glyph_, juce::AffineTransform::translation(bounds.getCentreX() - box.getCentreX(),
                                                         bounds.getCentreY() - box.getCentreY()));
  }

 private:
  juce::Path glyph_;
};

juce::Path pointerGlyph() {
  juce::Path path;
  path.startNewSubPath(0.0f, 0.0f);
  path.lineTo(0.0f, 13.0f);
  path.lineTo(3.6f, 9.8f);
  path.lineTo(6.2f, 15.0f);
  path.lineTo(8.2f, 14.0f);
  path.lineTo(5.7f, 9.0f);
  path.lineTo(10.0f, 9.0f);
  path.closeSubPath();
  return path;
}

juce::Path pencilGlyph() {
  juce::Path path;
  path.startNewSubPath(0.0f, 14.0f);
  path.lineTo(1.2f, 9.8f);
  path.lineTo(4.2f, 12.8f);
  path.closeSubPath();
  path.startNewSubPath(2.2f, 8.8f);
  path.lineTo(9.8f, 1.2f);
  path.lineTo(12.8f, 4.2f);
  path.lineTo(5.2f, 11.8f);
  path.closeSubPath();
  return path;
}

}  // namespace

// Flat controls in the shared palette, so the toolbar looks the same whatever
// look-and-feel the rest of the window uses.
class ToolbarLook final : public juce::LookAndFeel_V4 {
 public:
  ToolbarLook() {
    setColour(juce::TextButton::buttonColourId, theme::panelRaised);
    setColour(juce::TextButton::buttonOnColourId, theme::accent);
    setColour(juce::TextButton::textColourOffId, theme::text);
    setColour(juce::TextButton::textColourOnId, juce::Colours::white);
    setColour(juce::ComboBox::backgroundColourId, theme::panelRaised);
    setColour(juce::ComboBox::textColourId, theme::text);
    setColour(juce::ComboBox::outlineColourId, juce::Colours::transparentBlack);
    setColour(juce::ComboBox::arrowColourId, theme::textDim);
    setColour(juce::PopupMenu::backgroundColourId, theme::panel);
    setColour(juce::PopupMenu::textColourId, theme::text);
    setColour(juce::PopupMenu::highlightedBackgroundColourId, theme::accent);
    setColour(juce::PopupMenu::highlightedTextColourId, juce::Colours::white);
    setColour(juce::TextEditor::backgroundColourId, theme::background);
    setColour(juce::TextEditor::textColourId, theme::text);
    setColour(juce::TextEditor::outlineColourId, theme::gridBeat);
    setColour(juce::TextEditor::focusedOutlineColourId, theme::accent);
    setColour(juce::TextEditor::highlightColourId, theme::accent.withAlpha(0.45f));
    setColour(juce::TextEditor::highlightedTextColourId, juce::Colours::white);
    setColour(juce::CaretComponent::caretColourId, theme::text);
    setColour(juce::Label::textColourId, theme::textDim);
    setColour(juce::ScrollBar::thumbColourId, theme::gridBar);
    setColour(juce::ScrollBar::trackColourId, theme::background);
  }

  juce::Font getTextButtonFont(juce::TextButton&, int) override { return theme::font(12.0f); }
  // The lane selector sits in the narrow header left of the lane.
  juce::Font getComboBoxFont(juce::ComboBox& box) override {
    return theme::font(box.getComponentID() == kLaneSelectorId ? 11.0f : 12.0f);
  }
  juce::Font getPopupMenuFont() override { return theme::font(13.0f); }
  juce::Font getLabelFont(juce::Label&) override { return theme::font(12.0f); }

  void drawButtonBackground(juce::Graphics& g, juce::Button& button, const juce::Colour&, bool over,
                            bool down) override {
    juce::Colour fill = button.getToggleState() ? theme::accent : theme::panelRaised;
    if (down || over) fill = fill.brighter(down ? 0.2f : 0.1f);
    if (!button.isEnabled()) fill = fill.withMultipliedAlpha(0.5f);
    g.setColour(fill);
    g.fillRoundedRectangle(button.getLocalBounds().toFloat().reduced(0.5f), 3.0f);
  }

  void drawComboBox(juce::Graphics& g, int width, int height, bool, int, int, int, int, juce::ComboBox& box) override {
    g.setColour(theme::panelRaised.withMultipliedAlpha(box.isEnabled() ? 1.0f : 0.5f));
    g.fillRoundedRectangle(0.5f, 0.5f, static_cast<float>(width) - 1.0f, static_cast<float>(height) - 1.0f, 3.0f);
    juce::Path arrow;
    const float x = static_cast<float>(width) - 11.0f;
    const float y = static_cast<float>(height) * 0.5f - 2.0f;
    arrow.addTriangle(x, y, x + 7.0f, y, x + 3.5f, y + 4.5f);
    g.setColour(theme::textDim);
    g.fillPath(arrow);
  }

  void positionComboBoxText(juce::ComboBox& box, juce::Label& label) override {
    label.setBounds(1, 0, box.getWidth() - 12, box.getHeight());
    label.setFont(getComboBoxFont(box));
  }

  static constexpr const char* kLaneSelectorId = "laneSelector";
};

// --- panes -------------------------------------------------------------------------

PaneComponent::PaneComponent(Editor& editor, Pane pane) : editor_(editor), pane_(pane) {
  setOpaque(true);
  setWantsKeyboardFocus(false);
  if (pane == Pane::Divider) setMouseCursor(juce::MouseCursor::UpDownResizeCursor);
}

void PaneComponent::paint(juce::Graphics& g) { editor_.paintPane(pane_, g); }
void PaneComponent::mouseDown(const juce::MouseEvent& e) { editor_.paneMouseDown(pane_, e); }
void PaneComponent::mouseDrag(const juce::MouseEvent& e) { editor_.paneMouseDrag(pane_, e); }
void PaneComponent::mouseUp(const juce::MouseEvent& e) { editor_.paneMouseUp(pane_, e); }
void PaneComponent::mouseMove(const juce::MouseEvent& e) { editor_.paneMouseMove(pane_, e); }
void PaneComponent::mouseExit(const juce::MouseEvent&) { editor_.paneMouseExit(pane_); }
void PaneComponent::mouseDoubleClick(const juce::MouseEvent& e) { editor_.paneDoubleClick(pane_, e); }
void PaneComponent::mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) {
  editor_.paneWheel(pane_, e, wheel);
}
juce::String PaneComponent::getTooltip() { return editor_.paneTooltip(pane_); }

// --- construction ------------------------------------------------------------------

Editor::Editor(const UiContext& context, ui::Shell* shell)
    : context_(context), shell_(shell), look_(std::make_unique<ToolbarLook>()) {
  setOpaque(true);
  setWantsKeyboardFocus(true);
  setLookAndFeel(look_.get());

  for (const Pane p : {Pane::Corner, Pane::Ruler, Pane::Keys, Pane::Grid, Pane::Divider, Pane::LaneHeader, Pane::Lane,
                       Pane::Comments}) {
    panes_.push_back(std::make_unique<PaneComponent>(*this, p));
    addChildComponent(*panes_.back());
  }
  commentButton_.setTooltip("Comments on this clip. Click: comment on the selected notes (Ctrl+Alt+M), or open one");
  commentButton_.onClick = [this] {
    showCommentMenu(Pane::Comments, {-1.0f, -1.0f});
  };
  addChildComponent(commentButton_);
  for (juce::ScrollBar* bar : {&horizontalBar_, &verticalBar_}) {
    bar->setAutoHide(false);
    bar->addListener(this);
    bar->setWantsKeyboardFocus(false);
    addChildComponent(*bar);
  }
  buildToolbar();
  addChildComponent(playhead_);

  context_.session.addListener(this);
  if (shell_ != nullptr) {
    shell_->state.addListener(this);
    shownResolved_ = shell_->state.showResolvedComments();
    shownTimeSelection_ = shell_->state.timeSelection();
  }
  refreshFromProject(true);
  startTimerHz(30);
}

Editor::~Editor() {
  stopTimer();
  if (shell_ != nullptr) shell_->state.removeListener(this);
  context_.session.removeListener(this);
  horizontalBar_.removeListener(this);
  verticalBar_.removeListener(this);
  setLookAndFeel(nullptr);
}

void Editor::buildToolbar() {
  selectTool_ = std::make_unique<IconButton>("Select", pointerGlyph());
  drawTool_ = std::make_unique<IconButton>("Draw", pencilGlyph());
  selectTool_->setTooltip("Select tool: click, Shift-click or drag a box; drag notes to move, edges to resize");
  drawTool_->setTooltip("Draw tool: click-drag draws a note; right-click erases");
  selectTool_->onClick = [this] { setTool(Tool::Select); };
  drawTool_->onClick = [this] { setTool(Tool::Draw); };
  addAndMakeVisible(*selectTool_);
  addAndMakeVisible(*drawTool_);

  gridBox_.addItem("Snap off", 1);
  int id = 2;
  for (const int division : kGridDivisions) gridBox_.addItem("1/" + juce::String(division), id++);
  gridBox_.setSelectedId(6, juce::dontSendNotification);
  gridBox_.setTooltip("Grid and snap (hold Shift while dragging to bypass snap)");
  gridBox_.onChange = [this] {
    const int selected = gridBox_.getSelectedId();
    grid_.snap = selected != 1;
    if (selected >= 2) grid_.division = kGridDivisions[selected - 2];
    repaintContent();
  };

  tripletButton_.setClickingTogglesState(true);
  dottedButton_.setClickingTogglesState(true);
  tripletButton_.setTooltip("Triplet grid");
  dottedButton_.setTooltip("Dotted grid");
  tripletButton_.onClick = [this] {
    grid_.triplet = tripletButton_.getToggleState();
    if (grid_.triplet) {
      grid_.dotted = false;
      dottedButton_.setToggleState(false, juce::dontSendNotification);
    }
    repaintContent();
  };
  dottedButton_.onClick = [this] {
    grid_.dotted = dottedButton_.getToggleState();
    if (grid_.dotted) {
      grid_.triplet = false;
      tripletButton_.setToggleState(false, juce::dontSendNotification);
    }
    repaintContent();
  };

  lengthBox_.addItem("Len: grid", 1);
  id = 2;
  for (const int division : kGridDivisions) lengthBox_.addItem("Len: 1/" + juce::String(division), id++);
  lengthBox_.addItem("Len: last", 20);
  lengthBox_.setSelectedId(1, juce::dontSendNotification);
  lengthBox_.setTooltip("Length of a new note (a click-drag with the draw tool sets its own length)");
  lengthBox_.onChange = [this] {
    const int selected = lengthBox_.getSelectedId();
    defaultLengthDivision_ = selected == 20 ? -1 : (selected >= 2 ? kGridDivisions[selected - 2] : 0);
  };

  quantizeButton_.setTooltip("Quantize the selected notes (all notes when nothing is selected) to the grid  [Q]");
  quantizeButton_.onClick = [this] { quantize(); };
  strengthLabel_.setText("%", juce::dontSendNotification);
  strengthLabel_.setBorderSize(juce::BorderSize<int>(0, 2, 0, 0));
  velocityLabel_.setBorderSize(juce::BorderSize<int>(0, 0, 0, 3));
  strengthField_.setText("100", false);
  strengthField_.setTooltip("Quantize strength in percent");

  static const int kSteps[4] = {-12, -1, 1, 12};
  static const char* const kStepNames[4] = {"-12", "-1", "+1", "+12"};
  for (int i = 0; i < 4; ++i) {
    transposeButtons_[i].setButtonText(kStepNames[i]);
    transposeButtons_[i].setTooltip("Transpose the selected notes (all notes when nothing is selected)");
    transposeButtons_[i].onClick = [this, step = kSteps[i]] { transpose(step); };
  }

  humanizeButton_.setTooltip("Humanize timing and velocity of the selected notes (all when nothing is selected)");
  humanizeButton_.onClick = [this] { humanize(); };

  velocityLabel_.setText("Vel", juce::dontSendNotification);
  velocityLabel_.setJustificationType(juce::Justification::centredRight);
  velocityField_.setText("100", false);
  velocityField_.setTooltip("Velocity of the selected notes; with no selection, of the next drawn note");

  for (juce::TextEditor* field : {&strengthField_, &velocityField_}) {
    field->setInputRestrictions(3, "0123456789");
    field->applyFontToAllText(theme::font(12.0f));
    field->setJustification(juce::Justification::centred);
    field->setSelectAllWhenFocused(true);
    field->setIndents(2, 0);
    // Enter and Escape hand the keyboard back to the grid, so shortcuts work again.
    field->onReturnKey = [this] { grabKeyboardFocus(); };
    field->onEscapeKey = [this, field] {
      if (field == &velocityField_) velocityEdited_ = false;
      grabKeyboardFocus();
      updateToolbarState();
    };
  }
  velocityField_.onTextChange = [this] { velocityEdited_ = true; };
  velocityField_.onFocusLost = [this] { applyVelocityField(); };
  strengthField_.onFocusLost = [this] {
    strengthField_.setText(juce::String(juce::jlimit(0, 100, strengthField_.getText().getIntValue())), false);
  };

  auditionButton_.setClickingTogglesState(true);
  auditionButton_.setToggleState(audition_, juce::dontSendNotification);
  auditionButton_.setTooltip("Play a note when it is clicked, drawn or moved to another pitch");
  auditionButton_.onClick = [this] { audition_ = auditionButton_.getToggleState(); };
  followButton_.setClickingTogglesState(true);
  followButton_.setToggleState(follow_, juce::dontSendNotification);
  followButton_.setTooltip("Scroll with the playhead during playback");
  followButton_.onClick = [this] { follow_ = followButton_.getToggleState(); };
  fitButton_.setTooltip("Zoom to fit the clip and its notes");
  fitButton_.onClick = [this] { zoomToFit(); };

  // Short names: the selector is only as wide as the keyboard. Item ids follow LaneKind.
  laneBox_.setComponentID(ToolbarLook::kLaneSelectorId);
  laneBox_.addItem("Velocity", 1);
  laneBox_.addItem("Mod", 2);
  laneBox_.addItem("Sustain", 3);
  laneBox_.addItem("Expr", 4);
  laneBox_.addItem("Bend", 5);
  laneBox_.setSelectedId(1, juce::dontSendNotification);
  laneBox_.setTooltip("What the bottom lane shows and edits: velocity, CC1 mod wheel, CC64 sustain pedal, "
                      "CC11 expression or pitch bend");
  laneBox_.onChange = [this] {
    lane_ = static_cast<LaneKind>(juce::jlimit(0, 4, laneBox_.getSelectedId() - 1));
    pane(Pane::Lane).repaint();
    pane(Pane::LaneHeader).repaint();
  };

  statusLabel_.setJustificationType(juce::Justification::centredRight);
  statusLabel_.setMinimumHorizontalScale(1.0f);

  for (juce::Component* widget : std::initializer_list<juce::Component*>{
           &gridBox_, &tripletButton_, &dottedButton_, &lengthBox_, &quantizeButton_, &strengthField_, &strengthLabel_,
           &transposeButtons_[0], &transposeButtons_[1], &transposeButtons_[2], &transposeButtons_[3], &humanizeButton_,
           &velocityLabel_, &velocityField_, &auditionButton_, &followButton_, &fitButton_, &statusLabel_}) {
    addAndMakeVisible(*widget);
  }
  addChildComponent(laneBox_);
  // Buttons and boxes never take the keyboard: after a click on one of them the
  // shortcuts still go to the editor. Only the two text fields do, while typing.
  for (juce::Component* widget : std::initializer_list<juce::Component*>{
           &gridBox_, &tripletButton_, &dottedButton_, &lengthBox_, &quantizeButton_, &transposeButtons_[0],
           &transposeButtons_[1], &transposeButtons_[2], &transposeButtons_[3], &humanizeButton_, &auditionButton_,
           &followButton_, &fitButton_, &laneBox_}) {
    widget->setWantsKeyboardFocus(false);
    widget->setMouseClickGrabsKeyboardFocus(false);
  }
  setTool(tool_);
}

void Editor::setTool(Tool tool) {
  tool_ = tool;
  selectTool_->setToggleState(tool == Tool::Select, juce::dontSendNotification);
  drawTool_->setToggleState(tool == Tool::Draw, juce::dontSendNotification);
  pane(Pane::Grid).setMouseCursor(tool == Tool::Draw ? juce::MouseCursor::CrosshairCursor
                                                    : juce::MouseCursor::NormalCursor);
}

void Editor::layoutToolbar(juce::Rectangle<int> area) {
  area = area.reduced(4, 4);
  const auto place = [&area](juce::Component& widget, int width, int gap = 2) {
    widget.setBounds(area.removeFromLeft(width));
    area.removeFromLeft(gap);
  };
  // Below ~1000 px the captions get shorter instead of the controls disappearing.
  const bool compact = getWidth() < 1000;
  quantizeButton_.setButtonText(compact ? "Quant" : "Quantize");
  humanizeButton_.setButtonText(compact ? "Human" : "Humanize");
  auditionButton_.setButtonText(compact ? "Aud" : "Audition");
  const int group = compact ? 6 : 10;

  place(*selectTool_, 24);
  place(*drawTool_, 24, group);
  place(gridBox_, compact ? 64 : 76);
  place(tripletButton_, 20);
  place(dottedButton_, 20, group);
  place(lengthBox_, compact ? 78 : 86, group);
  place(quantizeButton_, compact ? 44 : 60);
  place(strengthField_, 32, 0);
  place(strengthLabel_, 16, group);
  for (auto& button : transposeButtons_) place(button, 32);
  area.removeFromLeft(group - 2);
  place(humanizeButton_, compact ? 46 : 64, group - 4);
  place(velocityLabel_, 26, 2);
  place(velocityField_, 32, group);
  place(auditionButton_, compact ? 34 : 58);
  place(followButton_, 48);
  place(fitButton_, 30, group);
  statusLabel_.setBounds(area);
}

// --- model access --------------------------------------------------------------------

ConstClipRef Editor::clip() const {
  if (clipId_.empty()) return {};
  const ConstClipRef ref = context_.session.project().findClip(clipId_);
  if (!ref || ref.clip->type != ClipType::Midi) return {};
  return ref;
}

void Editor::setClip(const std::string& clipId) {
  gesture_ = {};
  clipId_ = clipId;
  selection_.clear();
  errorText_.clear();
  auditionErrorShown_ = false;
  refreshFromProject(true);
  if (const ConstClipRef ref = clip()) editCursor_ = ref.clip->start;
  initialViewPending_ = true;
  resized();
  repaint();
}

void Editor::projectChanged(const ChangeSet& changes, const Project&) {
  if (clipId_.empty()) return;
  // Another project: its clip with this id, if any, is not the one that was open. A
  // clip deleted by an edit stays open (empty state) so that undo brings it back.
  if (changes.reset && !context_.session.project().findClip(clipId_)) {
    setClip({});
    if (shell_ != nullptr) shell_->state.forgetOpenClip();
    return;
  }
  const bool clipTouched = changes.reset || changes.structure || containsId(changes.clips, clipId_);
  if (!clipTouched && !changes.tempo && !containsId(changes.tracks, trackId_)) {
    if (changes.comments) repaintComments();
    return;
  }
  // A listener must not throw: the edit is already committed.
  try {
    refreshFromProject(clipTouched);
  } catch (const std::exception& e) {
    juce::Logger::writeToLog("piano roll: " + juce::String::fromUTF8(e.what()));
  }
}

void Editor::refreshFromProject(bool notesChanged) {
  const ConstClipRef ref = clip();
  const bool visible = static_cast<bool>(ref);
  const bool wasVisible = pane(Pane::Grid).isVisible();
  for (auto& p : panes_) p->setVisible(visible);
  horizontalBar_.setVisible(visible);
  verticalBar_.setVisible(visible);
  laneBox_.setVisible(visible);
  commentButton_.setVisible(visible);

  if (!ref) {
    index_.rebuild({});
    selection_.clear();
    selected_.clear();
    hidden_.clear();
    gesture_ = {};
    trackId_.clear();
    hoveredComment_.clear();
    playhead_.setVisible(false);
    updateToolbarState();
    repaint();
    return;
  }

  trackId_ = ref.track->id;
  if (notesChanged) index_.rebuild(ref.clip->notes);
  refreshSelection();
  if (gesture_.mode != Mode::None && !gesture_.originals.empty()) {
    if (auto indices = resolveIndices(ref.clip->notes, gesture_.originals))
      gesture_.indices = std::move(*indices);
    else
      cancelGesture("The clip was changed while you were editing; the edit was cancelled");
  }
  rebuildHidden();
  rebuildNoteColours();
  if (!wasVisible) resized();
  updateTimeRange();
  clampView();
  updateScrollBars();
  updateToolbarState();
  updateCommentButton();
  repaintContent();
  if (!wasVisible) repaint();
}

void Editor::setSelection(std::vector<Note> notes) {
  selection_ = std::move(notes);
  refreshSelection();
  updateToolbarState();
  repaintNotes();
}

void Editor::refreshSelection() {
  const ConstClipRef ref = clip();
  if (!ref) {
    selection_.clear();
    selected_.clear();
    return;
  }
  selected_ = markSelected(ref.clip->notes, selection_);
}

void Editor::rebuildHidden() {
  hidden_.clear();
  const bool hides = (gesture_.mode == Mode::Move && !gesture_.copy && gesture_.moved) ||
                     gesture_.mode == Mode::ResizeLeft || gesture_.mode == Mode::ResizeRight ||
                     gesture_.mode == Mode::Erase;
  const ConstClipRef ref = clip();
  if (!hides || !ref) return;
  hidden_.assign(ref.clip->notes.size(), 0);
  for (const int index : gesture_.indices)
    if (index >= 0 && static_cast<std::size_t>(index) < hidden_.size()) hidden_[static_cast<std::size_t>(index)] = 1;
}

bool Editor::drumNames() const {
  const ConstClipRef ref = clip();
  return ref && cmdsupport::isDrumTrack(*ref.track);
}

juce::Colour Editor::trackColour() const {
  const ConstClipRef ref = clip();
  return ref ? theme::trackColour(juce::String::fromUTF8(ref.track->color.c_str())) : theme::accent;
}

// --- view ----------------------------------------------------------------------------

int Editor::yToPitch(float y) const {
  const int row = static_cast<int>(std::floor((static_cast<double>(y) + scrollY_) / rowHeight_));
  return juce::jlimit(0, 127, 127 - row);
}

double Editor::snapped(double projectBeat, bool bypass) const {
  if (!grid_.snap || bypass) return std::max(0.0, projectBeat);
  return snapToGrid(context_.session.project(), projectBeat, gridStep());
}

// How far a point at `from` (project beats) moves when the mouse dragged it by
// `offset`: onto the grid line nearest to where the mouse took it, but not at all
// while that is still the line nearest to where it was. An off-grid note therefore
// keeps its timing when it is only dragged to another pitch.
double Editor::snappedOffset(double from, double offset, bool bypass) const {
  if (!grid_.snap || bypass) return offset;
  const double target = snapped(from + offset, false);
  if (std::abs(target - snapped(from, false)) < 1e-9) return 0.0;
  return target - from;
}

void Editor::updateTimeRange() {
  const ConstClipRef ref = clip();
  if (!ref) return;
  const Project& project = context_.session.project();
  const std::vector<BarInfo> bars = barsInRange(project, ref.clip->start, ref.clip->start + 1e-6);
  const double barStart = bars.empty() ? ref.clip->start : bars.front().start;
  const double barLength = bars.empty() ? 4.0 : std::max(1.0, bars.front().end - bars.front().start);
  timeMin_ = std::max(0.0, barStart - barLength);
  timeMax_ = std::max(ref.clip->end(), ref.clip->start + index_.endBeat()) + 2.0 * barLength;
}

void Editor::clampView() {
  const int gridHeight = gridPane().getHeight();
  const int gridWidth = gridPane().getWidth();
  // The 128 rows always fill the grid: there is nothing below pitch 0 to show.
  const int minRow = std::max(kMinRowHeight, (gridHeight + 127) / 128);
  rowHeight_ = juce::jlimit(minRow, std::max(minRow, kMaxRowHeight), rowHeight_);
  scrollY_ = juce::jlimit(0, std::max(0, 128 * rowHeight_ - gridHeight), scrollY_);
  pixelsPerBeat_ = juce::jlimit(kMinPixelsPerBeat, kMaxPixelsPerBeat, pixelsPerBeat_);
  const double visible = gridWidth / pixelsPerBeat_;
  scrollBeat_ = juce::jlimit(timeMin_, std::max(timeMin_, timeMax_ - visible), scrollBeat_);
}

void Editor::updateScrollBars() {
  const double visible = visibleBeats();
  horizontalBar_.setRangeLimits(timeMin_, std::max(timeMax_, scrollBeat_ + visible), juce::dontSendNotification);
  horizontalBar_.setCurrentRange(scrollBeat_, visible, juce::dontSendNotification);
  verticalBar_.setRangeLimits(0.0, 128.0 * rowHeight_, juce::dontSendNotification);
  verticalBar_.setCurrentRange(scrollY_, gridPane().getHeight(), juce::dontSendNotification);
}

void Editor::scrollBarMoved(juce::ScrollBar* bar, double newRangeStart) {
  if (bar == &horizontalBar_)
    scrollBeat_ = newRangeStart;
  else
    scrollY_ = static_cast<int>(std::lround(newRangeStart));
  clampView();
  repaintContent();
}

void Editor::zoomTime(double factor, float anchorX) {
  const double anchorBeat = xToBeat(anchorX);
  pixelsPerBeat_ = juce::jlimit(kMinPixelsPerBeat, kMaxPixelsPerBeat, pixelsPerBeat_ * factor);
  scrollBeat_ = anchorBeat - static_cast<double>(anchorX) / pixelsPerBeat_;
  clampView();
  updateScrollBars();
  repaintContent();
}

void Editor::zoomPitch(int delta, float anchorY) {
  const double anchorRow = (static_cast<double>(anchorY) + scrollY_) / rowHeight_;
  rowHeight_ += delta;
  clampView();
  scrollY_ = static_cast<int>(std::lround(anchorRow * rowHeight_ - static_cast<double>(anchorY)));
  clampView();
  updateScrollBars();
  repaintContent();
}

void Editor::zoomToFit() {
  const ConstClipRef ref = clip();
  const int width = gridPane().getWidth();
  const int height = gridPane().getHeight();
  if (!ref || width <= 0 || height <= 0) return;
  const double from = ref.clip->start;
  const double to = std::max(ref.clip->end(), ref.clip->start + index_.endBeat());
  const double span = std::max(0.25, to - from);
  pixelsPerBeat_ = width / (span * 1.04);
  scrollBeat_ = from - span * 0.02;
  if (!index_.empty()) {
    const int rows = index_.maxPitch() - index_.minPitch() + 5;
    rowHeight_ = juce::jlimit(6, 22, height / rows);
    clampView();
    const double centre = 127.5 - (index_.minPitch() + index_.maxPitch()) * 0.5;
    scrollY_ = static_cast<int>(std::lround(centre * rowHeight_ - height * 0.5));
  }
  clampView();
  updateScrollBars();
  repaintContent();
}

// The view a clip opens with: the start of the clip at a readable zoom (a short
// clip is shown whole), rows centred on its notes, or on C4 when it is empty.
void Editor::applyInitialView() {
  const ConstClipRef ref = clip();
  const int width = gridPane().getWidth();
  const int height = gridPane().getHeight();
  if (!initialViewPending_ || !ref || width <= 0 || height <= 0) return;
  initialViewPending_ = false;
  updateTimeRange();
  const double span = std::max(1.0, std::max(ref.clip->end(), ref.clip->start + index_.endBeat()) - ref.clip->start);
  pixelsPerBeat_ = juce::jlimit(16.0, 160.0, (width - 24) / span);
  scrollBeat_ = ref.clip->start - 8.0 / pixelsPerBeat_;
  const int low = index_.empty() ? 55 : index_.minPitch();
  const int high = index_.empty() ? 67 : index_.maxPitch();
  rowHeight_ = juce::jlimit(6, 16, height / (high - low + 7));
  clampView();
  scrollY_ = static_cast<int>(std::lround((127.5 - (low + high) * 0.5) * rowHeight_ - height * 0.5));
  clampView();
  updateScrollBars();
}

void Editor::repaintContent() {
  for (auto& p : panes_) p->repaint();
  updatePlayhead();
}

void Editor::repaintNotes() {
  pane(Pane::Grid).repaint();
  pane(Pane::Lane).repaint();
}

void Editor::timerCallback() {
  // Not isShowing(): a window an agent keeps hidden is still captured by
  // ui.screenshot, and moving the playhead costs nothing when nothing is painted.
  if (!isVisible()) return;
  if (errorUntil_ != 0 && juce::Time::getMillisecondCounter() > errorUntil_) {
    errorUntil_ = 0;
    errorText_.clear();
    pane(Pane::Grid).repaint();
  }
  updatePlayhead();
}

// The playhead is a one-pixel child component: moving it repaints two pixel
// columns, never the notes of the whole grid.
void Editor::updatePlayhead() {
  TransportService* transport = context_.engine.transport();
  if (transport == nullptr || !pane(Pane::Grid).isVisible()) {
    playhead_.setVisible(false);
    return;
  }
  const double beat = transport->positionBeats();
  const juce::Rectangle<int> grid = pane(Pane::Grid).getBounds();
  if (follow_ && gesture_.mode == Mode::None && transport->isPlaying() && beat != playheadBeat_) {
    const float x = beatToX(beat);
    if (x < 0.0f || x > static_cast<float>(grid.getWidth()) - 12.0f) {
      const double before = scrollBeat_;
      scrollBeat_ = beat - 24.0 / pixelsPerBeat_;
      clampView();
      if (scrollBeat_ != before) {
        updateScrollBars();
        for (auto& p : panes_) p->repaint();
      }
    }
  }
  playheadBeat_ = beat;
  const int x = static_cast<int>(std::lround(beatToX(beat)));
  if (x < 0 || x >= grid.getWidth()) {
    playhead_.setVisible(false);
    return;
  }
  const int top = pane(Pane::Ruler).getY();
  playhead_.setBounds(grid.getX() + x, top, 1, pane(Pane::Lane).getBottom() - top);
  playhead_.setVisible(true);
}

// --- layout --------------------------------------------------------------------------

void Editor::resized() {
  juce::Rectangle<int> area = getLocalBounds();
  toolbarArea_ = area.removeFromTop(kToolbarHeight);
  layoutToolbar(toolbarArea_);
  if (!hasClip()) return;

  const int keysWidth = theme::pianoKeyWidth;
  const int rulerHeight = getHeight() < 380 ? 20 : 24;
  const juce::Rectangle<int> bottomBar = area.removeFromBottom(kScrollBarSize);
  const juce::Rectangle<int> rightBar = area.removeFromRight(kScrollBarSize);
  // The lane never takes more than a third of the editor (a quarter when it is
  // short), so the notes keep most of the room.
  const int laneLimit = area.getHeight() / (area.getHeight() < 330 ? 4 : 3);
  const int laneHeight = juce::jlimit(30, std::max(30, laneLimit), laneHeight_);
  juce::Rectangle<int> laneArea = area.removeFromBottom(laneHeight);
  pane(Pane::Divider).setBounds(area.removeFromBottom(kDividerHeight));
  juce::Rectangle<int> rulerArea = area.removeFromTop(rulerHeight);
  pane(Pane::Corner).setBounds(rulerArea.removeFromLeft(keysWidth));
  pane(Pane::Ruler).setBounds(rulerArea);
  juce::Rectangle<int> stripArea = area.removeFromTop(stripLevels_ > 1 ? kCommentStripTall : kCommentStripShort);
  commentCorner_ = stripArea.removeFromLeft(keysWidth);
  commentButton_.setBounds(commentCorner_.withTrimmedRight(1).withSizeKeepingCentre(
      std::min(keysWidth - 10, 38), std::min(commentCorner_.getHeight() - 2, 22)));
  pane(Pane::Comments).setBounds(stripArea);
  pane(Pane::Keys).setBounds(area.removeFromLeft(keysWidth));
  pane(Pane::Grid).setBounds(area);
  const juce::Rectangle<int> laneHeader = laneArea.removeFromLeft(keysWidth);
  pane(Pane::LaneHeader).setBounds(laneHeader);
  pane(Pane::Lane).setBounds(laneArea);
  laneBox_.setBounds(laneHeader.getX() + 3, laneHeader.getY() + 3, keysWidth - 7, 18);
  horizontalBar_.setBounds(bottomBar.withTrimmedLeft(keysWidth).withTrimmedRight(kScrollBarSize));
  verticalBar_.setBounds(rightBar.withTop(area.getY()).withBottom(area.getBottom()));

  applyInitialView();
  clampView();
  updateScrollBars();
  updatePlayhead();
}

void Editor::paint(juce::Graphics& g) {
  g.fillAll(theme::background);
  g.setColour(theme::panel);
  g.fillRect(toolbarArea_);
  if (hasClip()) {
    g.fillRect(commentCorner_);
    g.setColour(theme::gridBar);
    g.fillRect(commentCorner_.withLeft(commentCorner_.getRight() - 1));
    g.fillRect(commentCorner_.withTop(commentCorner_.getBottom() - 1));
    return;
  }
  g.setColour(theme::textDim);
  g.setFont(theme::font(14.0f));
  juce::String message = "No MIDI clip open";
  juce::String hint = "Double-click a MIDI clip in the arrange view to edit its notes here.";
  if (!clipId_.empty()) {
    const ConstClipRef ref = context_.session.project().findClip(clipId_);
    message = ref ? "Clip " + juce::String(clipId_) + " is an audio clip" : "Clip " + juce::String(clipId_) + " no longer exists";
    hint = ref ? "The piano roll edits MIDI clips." : "It was deleted; undo brings it back, or open another clip.";
  }
  const juce::Rectangle<int> area = getLocalBounds().withTrimmedTop(kToolbarHeight);
  g.drawText(message, area.withTrimmedBottom(area.getHeight() / 2 + 2), juce::Justification::centredBottom, true);
  g.setFont(theme::font(12.0f));
  g.drawText(hint, area.withTrimmedTop(area.getHeight() / 2 + 2), juce::Justification::centredTop, true);
}

// --- toolbar state and status line -----------------------------------------------------

void Editor::updateToolbarState() {
  const ConstClipRef ref = clip();
  const bool enabled = static_cast<bool>(ref);
  for (juce::Component* widget : std::initializer_list<juce::Component*>{
           selectTool_.get(), drawTool_.get(), &gridBox_, &tripletButton_, &dottedButton_, &lengthBox_,
           &quantizeButton_, &strengthField_, &transposeButtons_[0], &transposeButtons_[1], &transposeButtons_[2],
           &transposeButtons_[3], &humanizeButton_, &velocityField_, &auditionButton_, &followButton_, &fitButton_}) {
    widget->setEnabled(enabled);
  }
  if (!velocityField_.hasKeyboardFocus(true)) {
    const int shown = selection_.empty() ? defaultVelocity_ : selection_.front().velocity;
    velocityField_.setText(juce::String(shown), false);
  }
  showStatus({});
}

// The status line: what is under the mouse, or a summary of the clip.
void Editor::showStatus(const juce::String& text) {
  juce::String shown = text;
  if (shown.isEmpty()) {
    if (const ConstClipRef ref = clip()) {
      shown = juce::String(ref.clip->notes.size()) + " notes";
      if (!selection_.empty()) shown += ", " + juce::String(selection_.size()) + " selected";
    }
  }
  statusLabel_.setText(shown, juce::dontSendNotification);
}

// A failed command: shown in a strip over the bottom of the grid for a few seconds,
// never a dialog.
void Editor::showError(const juce::String& text) {
  errorText_ = text;
  errorUntil_ = juce::Time::getMillisecondCounter() + 6000;
  pane(Pane::Grid).repaint();
}

void Editor::updateHoverStatus(Pane which, juce::Point<float> position) {
  const ConstClipRef ref = clip();
  if (!ref) return;
  const Project& project = context_.session.project();
  juce::String text;
  int pitch = -1;
  if (which == Pane::Grid || which == Pane::Keys) {
    pitch = yToPitch(position.y);
    text = juce::String(pitchName(pitch));
    if (drumNames() && gmDrumName(pitch)[0] != 0) text += " " + juce::String(gmDrumName(pitch));
    if (which == Pane::Grid) {
      text += "  " + juce::String(barBeatText(project, xToBeat(position.x)));
      const int index = noteAt(position, nullptr);
      if (index >= 0) {
        const Note& note = ref.clip->notes[static_cast<std::size_t>(index)];
        text += "  vel " + juce::String(note.velocity) + "  len " + juce::String(note.length, 3);
      } else if (const std::string id = commentInGrid(position); !id.empty()) {
        if (const Comment* comment = project.findComment(id))
          text += "  |  " + juce::String(id) + ": " + ui::firstLine(comment->text, 40);
      }
    }
  } else if (which == Pane::Lane) {
    text = laneName() + " " + juce::String(laneValueAt(position.y)) + "  " +
           juce::String(barBeatText(project, xToBeat(position.x)));
  } else if (which == Pane::Ruler || which == Pane::Comments) {
    text = juce::String(barBeatText(project, xToBeat(position.x)));
    const Comment* comment = which == Pane::Comments ? project.findComment(hoveredComment_) : nullptr;
    if (comment != nullptr)
      text += "  |  " + juce::String(comment->id) + ": " + ui::firstLine(comment->text, 40);
    else if (shell_ != nullptr)
      text += "  drag: time range to comment on";
  }
  if (!selection_.empty()) text += "  |  " + juce::String(selection_.size()) + " sel";
  showStatus(text);
  setHoverPitch(pitch);
}

// The row under the mouse is lit in the keyboard and the grid.
void Editor::setHoverPitch(int pitch) {
  if (pitch == hoverPitch_) return;
  repaintRow(hoverPitch_);
  hoverPitch_ = pitch;
  repaintRow(hoverPitch_);
}

void Editor::repaintRow(int pitch) {
  if (pitch < 0 || pitch > 127) return;
  const int y = static_cast<int>(pitchToY(pitch));
  for (const Pane p : {Pane::Keys, Pane::Grid}) pane(p).repaint(0, y, pane(p).getWidth(), rowHeight_);
}

}  // namespace pianoroll

}  // namespace maxdaw
