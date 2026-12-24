#include "ui/arrange/FxChainPanel.h"

#include "ui/Theme.h"
#include "ui/comments/CommentButton.h"
#include "ui/comments/CommentModel.h"
#include "ui/util/PluginRoutes.h"
#include "ui/util/UiText.h"
#include "ui/util/Widgets.h"

namespace maxdaw::ui {

namespace {
constexpr int kRowHeight = 26;
constexpr int kPanelWidth = 320;
}  // namespace

class FxChainPanel::Row final : public juce::Component {
 public:
  Row(Shell& shell, const PluginSlot& slot, int index, int count)
      : shell_(shell), slotId_(slot.id), bypass_("ON", theme::meterLow), name_(slotDisplayName(slot)), sidechain_("SC", theme::accent) {
    bypass_.setActive(!slot.bypass);
    bypass_.setTooltip("Bypass");
    bypass_.onClick = [this, bypassed = slot.bypass] {
      shell_.runner.run("fx.set", json{{"slot", slotId_}, {"bypass", !bypassed}});
    };
    name_.setTooltip("Open the plugin editor");
    name_.onClick = [this] { actions::openEditor(shell_, slotId_); };
    up_.setButtonText(juce::String::fromUTF8("\xe2\x96\xb2"));
    down_.setButtonText(juce::String::fromUTF8("\xe2\x96\xbc"));
    remove_.setButtonText(juce::String::fromUTF8("\xc3\x97"));
    up_.setEnabled(index > 0);
    down_.setEnabled(index < count - 1);
    up_.onClick = [this, index] { shell_.runner.run("fx.move", json{{"slot", slotId_}, {"index", index - 1}}); };
    down_.onClick = [this, index] { shell_.runner.run("fx.move", json{{"slot", slotId_}, {"index", index + 1}}); };
    remove_.setTooltip("Remove");
    remove_.onClick = [this] { shell_.runner.run("fx.remove", json{{"slot", slotId_}}); };
    const auto open = openCommentsOnSlot(shell_.project(), slotId_);
    comment_.setComments(static_cast<int>(open.size()), badgeColour(open));
    comment_.setTooltip(open.empty() ? juce::String("Comment on this effect...")
                                     : juce::String(static_cast<int>(open.size())) + " open comment(s) about this effect");
    comment_.onClick = [this] { commentClicked(); };
    for (juce::Component* child : {static_cast<juce::Component*>(&bypass_), static_cast<juce::Component*>(&name_),
                                   static_cast<juce::Component*>(&comment_), static_cast<juce::Component*>(&up_),
                                   static_cast<juce::Component*>(&down_), static_cast<juce::Component*>(&remove_)})
      addAndMakeVisible(child);
    // Only effects with a sidechain input get the button.
    if (offersSidechain(shell_, slot)) {
      const juce::String source = sidechainSourceName(shell_.project(), slot);
      sidechain_.setActive(source.isNotEmpty());
      sidechain_.setTooltip(source.isEmpty() ? juce::String("Sidechain: drive this effect from another track")
                                             : "Sidechain from " + source);
      sidechain_.onClick = [this] {
        juce::PopupMenu menu;
        menu.addSectionHeader("Sidechain from");
        addSidechainItems(shell_, menu, slotId_);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&sidechain_));
      };
      addAndMakeVisible(sidechain_);
    }
  }

  void resized() override {
    auto area = getLocalBounds().reduced(0, 2);
    bypass_.setBounds(area.removeFromLeft(34));
    area.removeFromLeft(4);
    remove_.setBounds(area.removeFromRight(24));
    area.removeFromRight(2);
    comment_.setBounds(area.removeFromRight(30));
    area.removeFromRight(2);
    if (sidechain_.isVisible()) {
      sidechain_.setBounds(area.removeFromRight(26));
      area.removeFromRight(2);
    }
    down_.setBounds(area.removeFromRight(24));
    area.removeFromRight(2);
    up_.setBounds(area.removeFromRight(24));
    area.removeFromRight(4);
    name_.setBounds(area);
  }

 private:
  void commentClicked() {
    const auto ref = shell_.project().findSlot(slotId_);
    if (!ref) return;
    CommentDraft draft;
    draft.anchor.track = ref.track != nullptr ? ref.track->id : std::string(kMasterId);
    draft.anchor.slot = slotId_;
    const auto open = openCommentsOnSlot(shell_.project(), slotId_);
    Shell* s = &shell_;
    // The panel is a call-out box, which closes when another window takes the focus.
    auto* box = findParentComponentOfClass<juce::CallOutBox>();
    if (open.empty()) {
      if (box != nullptr) box->dismiss();
      actions::newComment(shell_, draft);
      return;
    }
    juce::PopupMenu menu;
    juce::Component::SafePointer<juce::CallOutBox> safeBox(box);
    menu.addItem("New comment on this effect...", [s, draft, safeBox] {
      if (safeBox != nullptr) safeBox->dismiss();
      actions::newComment(*s, draft);
    });
    menu.addSeparator();
    for (const Comment* comment : open) {
      const std::string id = comment->id;
      juce::PopupMenu::Item item;
      item.text = toJuce(id) + "  " + firstLine(comment->text, 60);
      item.colour = commentColour(*comment);
      item.action = [s, id, safeBox] {
        if (safeBox != nullptr) safeBox->dismiss();
        actions::openComment(*s, id, nullptr, {});
      };
      menu.addItem(item);
    }
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&comment_));
  }

  Shell& shell_;
  std::string slotId_;
  ToggleChip bypass_;
  FlatButton name_;
  ToggleChip sidechain_;
  CommentButton comment_;
  FlatButton up_, down_, remove_;
};

FxChainPanel::FxChainPanel(Shell& shell, std::string owner) : shell_(shell), owner_(std::move(owner)) {
  title_.setFont(theme::font(13.0f, true));
  title_.setColour(juce::Label::textColourId, theme::text);
  addAndMakeVisible(title_);
  add_ = std::make_unique<FlatButton>("Add effect...");
  add_->onClick = [this] { actions::showAddFxMenu(shell_, owner_, add_.get()); };
  addAndMakeVisible(*add_);
  shell_.session().addListener(this);
  rebuild();
}

FxChainPanel::~FxChainPanel() {
  cancelPendingUpdate();
  shell_.session().removeListener(this);
}

void FxChainPanel::show(Shell& shell, const std::string& owner, juce::Component* target) {
  if (target == nullptr) return;
  juce::Component* top = target->getTopLevelComponent();
  auto panel = std::make_unique<FxChainPanel>(shell, owner);
  juce::CallOutBox::launchAsynchronously(std::move(panel), top->getLocalArea(target, target->getLocalBounds()), top);
}

const std::vector<PluginSlot>* FxChainPanel::chain() const {
  const Project& project = shell_.project();
  if (owner_ == kMasterId) return &project.master.fx;
  const Track* track = project.findTrack(owner_);
  return track != nullptr ? &track->fx : nullptr;
}

void FxChainPanel::projectChanged(const ChangeSet& changes, const Project&) {
  if (changes.reset || changes.structure || !changes.slots.empty() || !changes.tracks.empty() || changes.comments)
    triggerAsyncUpdate();
}

void FxChainPanel::rebuild() {
  rows_.clear();
  const Project& project = shell_.project();
  const auto* slots = chain();
  juce::String name = "Master";
  if (owner_ != kMasterId) {
    const Track* track = project.findTrack(owner_);
    name = track != nullptr ? toJuce(track->name) : juce::String("(track removed)");
  }
  title_.setText("FX: " + name, juce::dontSendNotification);
  add_->setEnabled(slots != nullptr);
  if (slots != nullptr) {
    const int count = static_cast<int>(slots->size());
    for (int i = 0; i < count; ++i) {
      rows_.push_back(std::make_unique<Row>(shell_, (*slots)[static_cast<std::size_t>(i)], i, count));
      addAndMakeVisible(*rows_.back());
    }
  }
  setSize(kPanelWidth, 28 + std::max(1, static_cast<int>(rows_.size())) * kRowHeight + 36);
  resized();
  repaint();
}

void FxChainPanel::paint(juce::Graphics& g) {
  if (rows_.empty()) {
    g.setColour(theme::textDim);
    g.setFont(theme::font(12.0f));
    g.drawText("No effects on this chain", juce::Rectangle<int>(8, 28, getWidth() - 16, kRowHeight),
               juce::Justification::centredLeft, true);
  }
}

void FxChainPanel::resized() {
  auto area = getLocalBounds().reduced(8, 4);
  title_.setBounds(area.removeFromTop(22));
  area.removeFromTop(2);
  for (auto& row : rows_) row->setBounds(area.removeFromTop(kRowHeight));
  if (rows_.empty()) area.removeFromTop(kRowHeight);
  area.removeFromTop(6);
  add_->setBounds(area.removeFromTop(24).removeFromLeft(120));
}

}  // namespace maxdaw::ui
