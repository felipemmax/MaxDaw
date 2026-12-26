#include "ui/arrange/TrackHeader.h"

#include "ui/Theme.h"
#include "ui/arrange/FxChainPanel.h"
#include "ui/comments/CommentModel.h"
#include "ui/util/PluginRoutes.h"
#include "ui/util/UiText.h"

namespace maxdaw::ui {

namespace {
constexpr int kStripWidth = 22;
constexpr int kMeterWidth = 11;
}  // namespace

TrackHeader::TrackHeader(Shell& shell, std::string trackId) : shell_(shell), trackId_(std::move(trackId)) {
  name_.setFont(theme::font(13.0f, true));
  name_.setEditable(false, true, false);
  name_.setMinimumHorizontalScale(1.0f);
  name_.setTooltip("Double-click to rename");
  name_.addMouseListener(this, false);
  name_.onTextChange = [this] {
    const Track* t = track();
    const std::string text = toStd(name_.getText().trim());
    if (t != nullptr && !text.empty() && text != t->name) shell_.runner.run("track.set", json{{"id", trackId_}, {"name", text}});
    refresh();
  };
  addAndMakeVisible(name_);

  mute_.setTooltip("Mute (M)");
  solo_.setTooltip("Solo");
  arm_.setTooltip("Arm for recording");
  mute_.onClick = [this] { setFlag("mute", !mute_.isActive()); };
  solo_.onClick = [this] { setFlag("solo", !solo_.isActive()); };
  arm_.onClick = [this] { setFlag("arm", !arm_.isActive()); };
  for (auto* chip : {&mute_, &solo_, &arm_}) addAndMakeVisible(chip);

  instrument_.setTooltip("Instrument: click to open its editor");
  instrument_.setConnectedEdges(juce::Button::ConnectedOnRight);
  instrument_.onClick = [this] {
    const Track* t = track();
    if (t != nullptr && t->instrument)
      actions::openEditor(shell_, t->instrument->id);
    else
      actions::showInstrumentMenu(shell_, trackId_, &instrument_);
  };
  addAndMakeVisible(instrument_);
  instrumentMenu_.setButtonText(juce::String::fromUTF8("\xe2\x96\xbe"));
  instrumentMenu_.setTooltip("Choose an instrument");
  instrumentMenu_.setConnectedEdges(juce::Button::ConnectedOnLeft);
  instrumentMenu_.onClick = [this] { actions::showInstrumentMenu(shell_, trackId_, &instrument_); };
  addAndMakeVisible(instrumentMenu_);

  fx_.setTooltip("FX chain");
  fx_.onClick = [this] { FxChainPanel::show(shell_, trackId_, &fx_); };
  addAndMakeVisible(fx_);

  configureVolumeSlider(volume_, juce::Slider::LinearHorizontal);
  volume_.setTooltip("Volume");
  volume_.onDragStart = [this] { gesture_ = shell_.runner.newGesture(); };
  volume_.onDragEnd = [this] { endGesture(); };
  volume_.onValueChange = [this] { commit("volumeDb", faderToDb(volume_.getValue())); };
  addAndMakeVisible(volume_);

  configurePanSlider(pan_);
  pan_.setTooltip("Pan");
  pan_.onDragStart = [this] { gesture_ = shell_.runner.newGesture(); };
  pan_.onDragEnd = [this] { endGesture(); };
  pan_.onValueChange = [this] { commit("pan", pan_.getValue()); };
  addAndMakeVisible(pan_);

  volumeText_.setFont(theme::font(11.0f));
  volumeText_.setColour(juce::Label::textColourId, theme::textDim);
  volumeText_.setJustificationType(juce::Justification::centredRight);
  volumeText_.setInterceptsMouseClicks(false, false);
  volumeText_.setMinimumHorizontalScale(1.0f);
  volumeText_.setBorderSize(juce::BorderSize<int>(0));
  addAndMakeVisible(volumeText_);

  addAndMakeVisible(meter_);
  refresh();
}

void TrackHeader::setFlag(const char* key, bool value) {
  shell_.runner.run("track.set", json{{"id", trackId_}, {key, value}});
}

void TrackHeader::commit(const char* key, double value) {
  json params = {{"id", trackId_}, {key, value}};
  if (!gesture_.empty()) params["gesture"] = gesture_;
  // Refused (an export has just begun): the control goes back to what the project has.
  if (!shell_.runner.run("track.set", params)) refresh();
}

void TrackHeader::endGesture() {
  gesture_.clear();
  refresh();  // which leaves a control alone while the mouse holds it
}

void TrackHeader::refresh() {
  const Project& project = shell_.project();
  const Track* t = project.findTrack(trackId_);
  if (t == nullptr) return;
  index_ = project.trackIndex(trackId_);
  colour_ = theme::trackColour(toJuce(t->color));
  if (!name_.isBeingEdited()) name_.setText(toJuce(t->name), juce::dontSendNotification);
  mute_.setActive(t->mute);
  solo_.setActive(t->solo);
  arm_.setActive(t->arm);
  // A track without an instrument may still have one playing into it.
  const juce::String incoming = incomingOutputsText(project, trackId_);
  const juce::String noInstrument = incoming.isEmpty() ? juce::String("No instrument") : juce::String::fromUTF8("\xe2\x86\x90 ") + incoming;
  instrument_.setButtonText(t->instrument ? slotDisplayName(*t->instrument) : noInstrument);
  instrument_.setColour(juce::TextButton::textColourOffId, t->instrument ? theme::text : theme::textDim);
  fx_.setButtonText(t->fx.empty() ? juce::String("FX") : "FX " + juce::String(static_cast<int>(t->fx.size())));
  fx_.setColour(juce::TextButton::buttonColourId, t->fx.empty() ? theme::panelRaised : theme::meterLow.darker(0.6f));
  if (!volume_.isMouseButtonDown()) volume_.setValue(dbToFader(t->volumeDb), juce::dontSendNotification);
  if (!pan_.isMouseButtonDown()) pan_.setValue(t->pan, juce::dontSendNotification);
  volumeText_.setText(formatDb(t->volumeDb), juce::dontSendNotification);
  pan_.setTooltip("Pan: " + formatPan(t->pan));

  const auto onTrack = openCommentsOnTrack(project, trackId_);
  const auto onInstrument = t->instrument ? openCommentsOnSlot(project, t->instrument->id) : std::vector<const Comment*>{};
  std::vector<const Comment*> onFx;
  for (const auto& slot : t->fx)
    for (const Comment* comment : openCommentsOnSlot(project, slot.id)) onFx.push_back(comment);
  const auto badge = [](const std::vector<const Comment*>& comments) {
    return Badge{static_cast<int>(comments.size()), badgeColour(comments)};
  };
  const bool hadTrackBadge = trackBadge_.count > 0;
  trackBadge_ = badge(onTrack);
  instrumentBadge_ = badge(onInstrument);
  fxBadge_ = badge(onFx);
  juce::String instrumentTip = t->instrument || incoming.isEmpty() ? "Instrument: click to open its editor" : "Click to choose an instrument";
  if (instrumentBadge_.count > 0) instrumentTip += "\n" + juce::String(instrumentBadge_.count) + " open comment(s) about it";
  if (incoming.isNotEmpty()) instrumentTip += "\nAlso plays here: " + incoming;
  instrument_.setTooltip(instrumentTip);
  fx_.setTooltip(fxBadge_.count > 0 ? "FX chain\n" + juce::String(fxBadge_.count) + " open comment(s) about its effects"
                                    : juce::String("FX chain"));
  if (hadTrackBadge != (trackBadge_.count > 0)) resized();
  repaint();
}

void TrackHeader::paint(juce::Graphics& g) {
  const bool selected = shell_.state.isTrackSelected(trackId_);
  g.fillAll(selected ? theme::panelRaised : theme::panel);
  g.setColour(colour_);
  g.fillRect(0, 0, kStripWidth, getHeight() - 1);
  g.setColour(colour_.getPerceivedBrightness() > 0.6f ? juce::Colour(0xff1b1d21) : juce::Colours::white);
  g.setFont(theme::font(11.0f, true));
  g.drawText(juce::String(index_ + 1), 0, 0, kStripWidth, std::min(getHeight() - 1, 24), juce::Justification::centred, false);
  g.setColour(theme::background);
  g.fillRect(0, getHeight() - 1, getWidth(), 1);
  if (selected) {
    g.setColour(theme::accent);
    g.fillRect(kStripWidth, 0, 2, getHeight() - 1);
  }
}

void TrackHeader::resized() {
  auto area = getLocalBounds();
  area.removeFromBottom(1);
  area.removeFromLeft(kStripWidth + 6);
  meter_.setBounds(area.removeFromRight(kMeterWidth).reduced(0, 3));
  area.removeFromRight(5);
  area.reduce(0, 3);

  // Rows disappear from the bottom as the track gets shorter (vertical zoom).
  const int rows = area.getHeight() >= 62 ? 3 : (area.getHeight() >= 40 ? 2 : 1);
  const int rowHeight = std::min(22, area.getHeight() / rows);
  const int gap = rows > 1 ? std::min(4, (area.getHeight() - rows * rowHeight) / (rows - 1)) : 0;

  auto top = area.removeFromTop(rowHeight);
  for (auto* chip : {&arm_, &solo_, &mute_}) {
    chip->setBounds(top.removeFromRight(22).reduced(0, 1));
    top.removeFromRight(3);
  }
  trackBadgeArea_ = {};
  if (trackBadge_.count > 0) {
    trackBadgeArea_ = top.removeFromRight(trackBadge_.count > 9 ? 36 : 30).withSizeKeepingCentre(trackBadge_.count > 9 ? 34 : 28, 15);
    top.removeFromRight(3);
  }
  name_.setBounds(top);

  const bool showSecond = rows >= 2;
  const bool showThird = rows >= 3;
  for (juce::Component* c : {static_cast<juce::Component*>(&instrument_), static_cast<juce::Component*>(&instrumentMenu_),
                             static_cast<juce::Component*>(&fx_)})
    c->setVisible(showSecond);
  for (juce::Component* c : {static_cast<juce::Component*>(&volume_), static_cast<juce::Component*>(&pan_),
                             static_cast<juce::Component*>(&volumeText_)})
    c->setVisible(showThird);

  if (showSecond) {
    area.removeFromTop(gap);
    auto row = area.removeFromTop(rowHeight).reduced(0, 1);
    fx_.setBounds(row.removeFromRight(44));
    row.removeFromRight(4);
    instrumentMenu_.setBounds(row.removeFromRight(18));
    instrument_.setBounds(row);
  }
  if (showThird) {
    area.removeFromTop(gap);
    auto row = area.removeFromTop(rowHeight);
    volumeText_.setBounds(row.removeFromRight(36));
    row.removeFromRight(2);
    pan_.setBounds(row.removeFromRight(rowHeight));
    row.removeFromRight(4);
    volume_.setBounds(row);
  }
}

void TrackHeader::paintOverChildren(juce::Graphics& g) {
  if (trackBadge_.count > 0 && !trackBadgeArea_.isEmpty())
    paintCommentBadge(g, trackBadgeArea_.toFloat(), trackBadge_.count, trackBadge_.colour);
  // Slot badges sit on the top-right corner of their buttons.
  const auto corner = [&](const juce::Component& button, const Badge& badge) {
    if (badge.count == 0 || !button.isVisible()) return;
    const auto bounds = button.getBounds().toFloat();
    const float width = badge.count > 1 ? 22.0f : 15.0f;
    paintCommentBadge(g, juce::Rectangle<float>(bounds.getRight() - width + 3.0f, bounds.getY() - 4.0f, width, 12.0f), badge.count,
                      badge.colour);
  };
  corner(instrument_, instrumentBadge_);
  corner(fx_, fxBadge_);
}

void TrackHeader::showTrackComments() {
  juce::PopupMenu menu;
  menu.addSectionHeader("Open comments on this track");
  actions::addCommentItems(shell_, menu, openCommentsOnTrack(shell_.project(), trackId_), this);
  menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this));
}

void TrackHeader::addCommentItems(juce::PopupMenu& menu) {
  Shell* s = &shell_;
  const Track* t = track();
  if (t == nullptr) return;
  CommentDraft onTrack;
  onTrack.anchor.track = trackId_;
  menu.addItem("Comment on track...", [s, onTrack] { actions::newComment(*s, onTrack); });
  if (t->instrument) {
    CommentDraft onInstrument;
    onInstrument.anchor.track = trackId_;
    onInstrument.anchor.slot = t->instrument->id;
    menu.addItem("Comment on instrument (" + slotDisplayName(*t->instrument) + ")...",
                 [s, onInstrument] { actions::newComment(*s, onInstrument); });
  }
  if (!t->fx.empty()) {
    juce::PopupMenu effects;
    for (const auto& slot : t->fx) {
      CommentDraft onEffect;
      onEffect.anchor.track = trackId_;
      onEffect.anchor.slot = slot.id;
      effects.addItem(slotDisplayName(slot), [s, onEffect] { actions::newComment(*s, onEffect); });
    }
    menu.addSubMenu("Comment on effect", effects);
  }
  const auto open = openCommentsOnTrack(shell_.project(), trackId_);
  if (!open.empty()) {
    juce::PopupMenu list;
    actions::addCommentItems(shell_, list, open, this);
    menu.addSubMenu("Open comments (" + juce::String(static_cast<int>(open.size())) + ")", list);
  }
}

void TrackHeader::mouseDown(const juce::MouseEvent& e) {
  dragging_ = false;
  if (!trackBadgeArea_.isEmpty() && e.eventComponent == this && trackBadgeArea_.contains(e.getPosition())) {
    shell_.state.selectTrack(trackId_);
    showTrackComments();
    return;
  }
  if (e.mods.isCommandDown())
    shell_.state.toggleTrack(trackId_);
  else if (!shell_.state.isTrackSelected(trackId_) || !e.mods.isPopupMenu())
    shell_.state.selectTrack(trackId_, e.mods.isShiftDown());
  shell_.state.setFocus(UiState::Focus::Tracks);
  if (e.mods.isPopupMenu()) showContextMenu();
}

void TrackHeader::mouseDrag(const juce::MouseEvent& e) {
  if (e.mods.isPopupMenu() || name_.isBeingEdited()) return;
  if (!dragging_ && e.getDistanceFromDragStart() < 6) return;
  dragging_ = true;
  if (onReorderDrag) onReorderDrag(*this, e.getEventRelativeTo(this));
}

void TrackHeader::mouseUp(const juce::MouseEvent& e) {
  if (dragging_ && onReorderEnd) onReorderEnd(*this, e.getEventRelativeTo(this));
  dragging_ = false;
}

void TrackHeader::showContextMenu() {
  Shell* s = &shell_;
  const std::string id = trackId_;
  juce::Component::SafePointer<TrackHeader> self(this);
  juce::PopupMenu menu;
  menu.addItem("Rename", [self] {
    if (self != nullptr) self->name_.showEditor();
  });
  menu.addItem("Colour...", [self, s, id] {
    if (self != nullptr) actions::showColourMenu(*s, id, self.getComponent());
  });
  menu.addSeparator();
  menu.addItem("Choose instrument...", [self, s, id] {
    if (self != nullptr) actions::showInstrumentMenu(*s, id, &self->instrument_);
  });
  menu.addItem("FX chain...", [self, s, id] {
    if (self != nullptr) FxChainPanel::show(*s, id, &self->fx_);
  });
  menu.addSeparator();
  addCommentItems(menu);
  menu.addSeparator();
  menu.addItem("Duplicate track", [s, id] { s->runner.run("track.duplicate", json{{"id", id}}); });
  menu.addItem("Remove track", [s, id] { s->runner.run("track.remove", json{{"id", id}}); });
  menu.showMenuAsync(juce::PopupMenu::Options());
}

}  // namespace maxdaw::ui
