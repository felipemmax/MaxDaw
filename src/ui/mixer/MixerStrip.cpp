#include "ui/mixer/MixerStrip.h"

#include "ui/Theme.h"
#include "ui/arrange/FxChainPanel.h"
#include "ui/comments/CommentModel.h"
#include "ui/util/PluginRoutes.h"
#include "ui/util/UiText.h"

namespace maxdaw::ui {

namespace {

constexpr int kNameHeight = 20;

void styleCaption(juce::Label& label, const juce::String& text) {
  label.setText(text, juce::dontSendNotification);
  label.setFont(theme::font(9.5f));
  label.setColour(juce::Label::textColourId, theme::textDim);
  label.setBorderSize(juce::BorderSize<int>(0));
  label.setInterceptsMouseClicks(false, false);
}

void styleValue(juce::Label& label) {
  label.setFont(theme::font(11.0f));
  label.setJustificationType(juce::Justification::centred);
  label.setBorderSize(juce::BorderSize<int>(0));
  label.setMinimumHorizontalScale(1.0f);
  label.setInterceptsMouseClicks(false, false);
}

}  // namespace

MixerStrip::MixerStrip(Shell& shell, std::string id) : shell_(shell), id_(std::move(id)) {
  output_.setTooltip("Where this track's audio goes");
  output_.setWantsKeyboardFocus(false);
  output_.onChange = [this] {
    const int index = output_.getSelectedItemIndex();
    const Track* t = track();
    if (t == nullptr || index < 0 || index >= static_cast<int>(outputIds_.size())) return;
    const std::string& target = outputIds_[static_cast<std::size_t>(index)];
    if (target != t->output) shell_.runner.run("track.set", json{{"id", id_}, {"output", target}});
    refresh();
  };
  if (!isMaster()) addAndMakeVisible(output_);

  styleCaption(fxCaption_, "FX");
  styleCaption(sendCaption_, "SENDS");
  addAndMakeVisible(fxCaption_);
  addAndMakeVisible(fx_);
  fx_.onRowClicked = [this](int index, const juce::MouseEvent& e) { fxRowClicked(index, e); };
  if (!isMaster()) {
    addAndMakeVisible(sendCaption_);
    addAndMakeVisible(sends_);
    sends_.onRowClicked = [this](int index, const juce::MouseEvent& e) { sendRowClicked(index, e); };

    configurePanSlider(pan_);
    pan_.onDragStart = [this] { gesture_ = shell_.runner.newGesture(); };
    pan_.onDragEnd = [this] { endGesture(); };
    pan_.onValueChange = [this] { commit("track.set", json{{"id", id_}, {"pan", pan_.getValue()}}); };
    addAndMakeVisible(pan_);

    mute_.setTooltip("Mute");
    solo_.setTooltip("Solo");
    arm_.setTooltip("Arm for recording");
    mute_.onClick = [this] { setFlag("mute", !mute_.isActive()); };
    solo_.onClick = [this] { setFlag("solo", !solo_.isActive()); };
    arm_.onClick = [this] { setFlag("arm", !arm_.isActive()); };
    for (auto* chip : {&mute_, &solo_, &arm_}) addAndMakeVisible(chip);
  }

  configureVolumeSlider(fader_, juce::Slider::LinearVertical);
  fader_.setTooltip("Volume (double-click: 0 dB)");
  fader_.onDragStart = [this] { gesture_ = shell_.runner.newGesture(); };
  fader_.onDragEnd = [this] { endGesture(); };
  fader_.onValueChange = [this] { commitVolume(); };
  addAndMakeVisible(fader_);
  addAndMakeVisible(meter_);
  styleValue(volumeText_);
  volumeText_.setColour(juce::Label::backgroundColourId, theme::background);
  addAndMakeVisible(volumeText_);
  refresh();
}

void MixerStrip::setFlag(const char* key, bool value) { shell_.runner.run("track.set", json{{"id", id_}, {key, value}}); }

void MixerStrip::commitVolume() {
  const double db = faderToDb(fader_.getValue());
  if (isMaster())
    commit("master.set", json{{"volumeDb", db}});
  else
    commit("track.set", json{{"id", id_}, {"volumeDb", db}});
}

void MixerStrip::commit(const char* command, json params) {
  if (!gesture_.empty()) params["gesture"] = gesture_;
  // Refused (an export has just begun): the control goes back to what the project has.
  if (!shell_.runner.run(command, params)) refresh();
}

void MixerStrip::endGesture() {
  gesture_.clear();
  refresh();  // which leaves a control alone while the mouse holds it
}

void MixerStrip::rebuildOutputChoices() {
  const Project& project = shell_.project();
  const Track* t = track();
  if (t == nullptr) return;
  outputIds_.clear();
  output_.clear(juce::dontSendNotification);
  outputIds_.push_back(kMasterId);
  output_.addItem("Master", 1);
  int selected = 0;
  for (const auto& other : project.tracks) {
    if (other.id == id_) continue;
    outputIds_.push_back(other.id);
    output_.addItem(juce::String::fromUTF8("\xe2\x86\x92 ") + toJuce(other.name), static_cast<int>(outputIds_.size()));
    if (other.id == t->output) selected = static_cast<int>(outputIds_.size()) - 1;
  }
  output_.setSelectedItemIndex(selected, juce::dontSendNotification);
}

void MixerStrip::refresh() {
  const Project& project = shell_.project();
  const std::vector<PluginSlot>* chain = nullptr;
  double volumeDb = 0;
  if (isMaster()) {
    name_ = "MASTER";
    colour_ = theme::textDim;
    chain = &project.master.fx;
    volumeDb = project.master.volumeDb;
  } else {
    const Track* t = track();
    if (t == nullptr) return;
    name_ = toJuce(t->name);
    colour_ = theme::trackColour(toJuce(t->color));
    chain = &t->fx;
    volumeDb = t->volumeDb;
    mute_.setActive(t->mute);
    solo_.setActive(t->solo);
    arm_.setActive(t->arm);
    if (!pan_.isMouseButtonDown()) pan_.setValue(t->pan, juce::dontSendNotification);
    pan_.setTooltip("Pan: " + formatPan(t->pan));
    if (!output_.isPopupActive()) rebuildOutputChoices();

    std::vector<StripRows::Row> sendRows;
    for (const auto& send : t->sends) {
      const Track* target = project.findTrack(send.to);
      const juce::String targetName = target != nullptr ? toJuce(target->name) : toJuce(send.to);
      sendRows.push_back({juce::String::fromUTF8("\xe2\x86\x92 ") + targetName + "  " + formatDb(send.gainDb) + (send.pre ? " pre" : ""),
                          false, false});
    }
    if (t->instrument)
      for (const auto& route : t->instrument->outputs) {
        const Track* target = project.findTrack(route.to);
        sendRows.push_back({"Out " + juce::String(route.output) + juce::String::fromUTF8(" \xe2\x86\x92 ") +
                                (target != nullptr ? toJuce(target->name) : toJuce(route.to)),
                            false, false});
      }
    sendRows.push_back({"+ Send", true, true});
    sends_.setRows(std::move(sendRows));
  }

  std::vector<StripRows::Row> fxRows;
  const auto slotRow = [&](const PluginSlot& slot, const juce::String& text) {
    const auto comments = openCommentsOnSlot(project, slot.id);
    return StripRows::Row{text, slot.bypass, false, static_cast<int>(comments.size()), badgeColour(comments),
                          slot.sidechain.empty() ? juce::String() : juce::String("SC")};
  };
  if (!isMaster()) {
    if (const Track* t = track(); t != nullptr && t->instrument)
      fxRows.push_back(slotRow(*t->instrument, juce::String::fromUTF8("\xe2\x99\xaa ") + slotDisplayName(*t->instrument)));
  }
  for (const auto& slot : *chain) fxRows.push_back(slotRow(slot, slotDisplayName(slot)));
  fxRows.push_back({"+ FX", true, true});
  fx_.setRows(std::move(fxRows));

  std::vector<const Comment*> comments;
  if (isMaster()) {
    for (const auto& comment : project.comments)
      if (comment.isOpen() && placeOf(project, comment).master) comments.push_back(&comment);
  } else {
    comments = openCommentsOnTrack(project, id_);
  }
  commentCount_ = static_cast<int>(comments.size());
  commentColour_ = badgeColour(comments);

  if (!fader_.isMouseButtonDown()) fader_.setValue(dbToFader(volumeDb), juce::dontSendNotification);
  volumeText_.setText(formatDb(volumeDb), juce::dontSendNotification);
  repaint();
}

void MixerStrip::paint(juce::Graphics& g) {
  const bool selected = !isMaster() && shell_.state.isTrackSelected(id_);
  g.fillAll(selected ? theme::panelRaised : theme::panel);
  const auto nameBar = juce::Rectangle<int>(0, 0, getWidth() - 1, kNameHeight);
  g.setColour(colour_);
  g.fillRect(nameBar);
  g.setColour(colour_.getPerceivedBrightness() > 0.55f ? juce::Colour(0xff14161a) : juce::Colours::white);
  g.setFont(theme::font(11.5f, true));
  auto nameArea = nameBar.reduced(4, 0);
  if (commentCount_ > 0) {
    const int width = commentCount_ > 1 ? 26 : 18;
    const auto badge = nameArea.removeFromRight(width).toFloat().withSizeKeepingCentre(static_cast<float>(width), 13.0f);
    g.setColour(juce::Colour(0xff1b1d21).withAlpha(0.6f));
    g.fillRoundedRectangle(badge.expanded(1.0f), 7.5f);
    paintCommentBadge(g, badge, commentCount_, commentColour_);
    g.setColour(colour_.getPerceivedBrightness() > 0.55f ? juce::Colour(0xff14161a) : juce::Colours::white);
  }
  g.drawText(name_, nameArea, juce::Justification::centred, true);
  g.setColour(theme::background);
  g.fillRect(getWidth() - 1, 0, 1, getHeight());
}

void MixerStrip::resized() {
  auto area = getLocalBounds().withTrimmedRight(1);
  area.removeFromTop(kNameHeight + 3);
  area.reduce(5, 0);
  area.removeFromBottom(4);

  // A taller mixer shows more FX and send rows; the fader keeps what is left.
  const bool compact = getHeight() < 270;
  const int extraRows = juce::jlimit(0, 3, (getHeight() - 330) / (StripRows::kRowHeight * 2));
  const int fxRows = compact ? 2 : 3 + extraRows;
  const int sendRows = compact ? 1 : 2 + extraRows;
  if (!isMaster()) {
    output_.setBounds(area.removeFromTop(20));
    area.removeFromTop(3);
  }
  fxCaption_.setBounds(area.removeFromTop(11));
  fx_.setBounds(area.removeFromTop(StripRows::kRowHeight * fxRows));
  area.removeFromTop(3);
  if (!isMaster()) {
    sendCaption_.setBounds(area.removeFromTop(11));
    sends_.setBounds(area.removeFromTop(StripRows::kRowHeight * sendRows));
    area.removeFromTop(5);
    auto chips = area.removeFromTop(22);
    pan_.setBounds(chips.removeFromLeft(24));
    chips.removeFromLeft(4);
    chips.reduce(0, 1);
    const int chipWidth = (chips.getWidth() - 6) / 3;
    mute_.setBounds(chips.removeFromLeft(chipWidth));
    chips.removeFromLeft(3);
    solo_.setBounds(chips.removeFromLeft(chipWidth));
    chips.removeFromLeft(3);
    arm_.setBounds(chips);
    area.removeFromTop(4);
  }
  volumeText_.setBounds(area.removeFromBottom(16));
  area.removeFromBottom(3);
  meter_.setBounds(area.removeFromRight(18));
  area.removeFromRight(4);
  fader_.setBounds(area);
}

void MixerStrip::mouseDown(const juce::MouseEvent& e) {
  if (isMaster()) return;
  if (e.mods.isCommandDown())
    shell_.state.toggleTrack(id_);
  else
    shell_.state.selectTrack(id_, e.mods.isShiftDown());
}

void MixerStrip::fxRowClicked(int index, const juce::MouseEvent& e) {
  const Project& project = shell_.project();
  // The rows are: [instrument] + fx chain + "+ FX" (see refresh).
  std::vector<const PluginSlot*> slots;
  if (isMaster()) {
    for (const auto& slot : project.master.fx) slots.push_back(&slot);
  } else if (const Track* t = track()) {
    if (t->instrument) slots.push_back(&*t->instrument);
    for (const auto& slot : t->fx) slots.push_back(&slot);
  }
  if (index < 0) {
    FxChainPanel::show(shell_, id_, &fx_);
    return;
  }
  if (index >= static_cast<int>(slots.size())) {
    actions::showAddFxMenu(shell_, id_, &fx_);
    return;
  }
  const PluginSlot& slot = *slots[static_cast<std::size_t>(index)];
  const std::string slotId = slot.id;
  const bool isInstrument = !isMaster() && track() != nullptr && track()->instrument && track()->instrument->id == slotId;
  if (!e.mods.isPopupMenu()) {
    actions::openEditor(shell_, slotId);
    return;
  }
  Shell* s = &shell_;
  const std::string owner = id_;
  juce::Component::SafePointer<StripRows> target(&fx_);
  juce::PopupMenu menu;
  menu.addItem("Open editor", [s, slotId] { actions::openEditor(*s, slotId); });
  CommentDraft draft;
  draft.anchor.track = owner;
  draft.anchor.slot = slotId;
  menu.addItem(isInstrument ? "Comment on this instrument..." : "Comment on this effect...",
               [s, draft] { actions::newComment(*s, draft); });
  if (const auto open = openCommentsOnSlot(project, slotId); !open.empty()) {
    juce::PopupMenu list;
    actions::addCommentItems(shell_, list, open, &fx_);
    menu.addSubMenu("Open comments (" + juce::String(static_cast<int>(open.size())) + ")", list);
  }
  menu.addSeparator();
  if (isInstrument) {
    menu.addItem("Choose instrument...", [s, owner, target] {
      if (target != nullptr) actions::showInstrumentMenu(*s, owner, target.getComponent());
    });
    menu.addItem("Save to instrument library...", [s, slotId] {
      if (s->saveInstrumentAs) s->saveInstrumentAs(slotId);
    });
    addBusesSubMenu(shell_, menu, slotId);
  } else {
    addBusesSubMenu(shell_, menu, slotId);
    const bool bypassed = slot.bypass;
    menu.addItem("Bypass", true, bypassed, [s, slotId, bypassed] { s->runner.run("fx.set", json{{"slot", slotId}, {"bypass", !bypassed}}); });
    menu.addItem("Remove", [s, slotId] { s->runner.run("fx.remove", json{{"slot", slotId}}); });
    menu.addItem("FX chain...", [s, owner, target] {
      if (target != nullptr) FxChainPanel::show(*s, owner, target.getComponent());
    });
  }
  menu.showMenuAsync(juce::PopupMenu::Options());
}

void MixerStrip::showAddSendMenu() {
  Shell* s = &shell_;
  const std::string from = id_;
  juce::PopupMenu menu;
  menu.addSectionHeader("Send to");
  int count = 0;
  for (const auto& other : shell_.project().tracks) {
    if (other.id == id_) continue;
    const std::string to = other.id;
    menu.addItem(toJuce(other.name), [s, from, to] { s->runner.run("send.add", json{{"track", from}, {"to", to}}); });
    ++count;
  }
  if (count == 0) menu.addItem("(add another track to send to)", false, false, [] {});
  menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&sends_));
}

void MixerStrip::sendRowClicked(int index, const juce::MouseEvent&) {
  const Track* t = track();
  if (t == nullptr) return;
  // The rows are: sends + routed outputs of the instrument + "+ Send" (see refresh).
  const int sends = static_cast<int>(t->sends.size());
  const int outputs = t->instrument ? static_cast<int>(t->instrument->outputs.size()) : 0;
  if (index >= sends && index < sends + outputs) {
    const int output = t->instrument->outputs[static_cast<std::size_t>(index - sends)].output;
    juce::PopupMenu menu;
    menu.addSectionHeader("Output " + juce::String(output) + " of " + slotDisplayName(*t->instrument));
    addOutputItems(shell_, menu, t->instrument->id, output);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&sends_));
    return;
  }
  if (index < 0 || index >= sends) {
    showAddSendMenu();
    return;
  }
  const Send& send = t->sends[static_cast<std::size_t>(index)];
  const std::string sendId = send.id;
  const bool pre = send.pre;
  Shell* s = &shell_;
  juce::PopupMenu menu;
  menu.addSectionHeader("Send level");
  for (const double db : {6.0, 0.0, -3.0, -6.0, -9.0, -12.0, -18.0, -24.0})
    menu.addItem(formatDb(db) + " dB", true, std::abs(send.gainDb - db) < 0.05,
                 [s, sendId, db] { s->runner.run("send.set", json{{"send", sendId}, {"gainDb", db}}); });
  menu.addSeparator();
  menu.addItem("Pre-fader", true, pre, [s, sendId, pre] { s->runner.run("send.set", json{{"send", sendId}, {"pre", !pre}}); });
  menu.addItem("Remove send", [s, sendId] { s->runner.run("send.remove", json{{"send", sendId}}); });
  menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&sends_));
}

}  // namespace maxdaw::ui
