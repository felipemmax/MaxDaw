#include "ui/comments/CommentDialog.h"

#include <algorithm>

#include "ui/dialogs/ToolWindow.h"
#include "ui/util/UiText.h"

namespace maxdaw::ui {

namespace {
const char* const kQuickTags[] = {"todo", "question", "idea", "mix", "arrangement", "sound", "timing"};
constexpr int kCaptionWidth = 78;
}  // namespace

CommentDialog::CommentDialog(Shell& shell, CommentDraft draft) : shell_(shell), draft_(std::move(draft)) {
  styleDialogCaption(whereCaption_, "Where");
  styleDialogCaption(textCaption_, "Comment");
  styleDialogCaption(forCaption_, "For");
  styleDialogCaption(tagsCaption_, "Tags");
  styleDialogStatus(status_);
  where_.setFont(theme::font(13.5f, true));
  where_.setColour(juce::Label::textColourId, theme::text);
  where_.setMinimumHorizontalScale(0.8f);

  const Project& project = shell_.project();
  if (!draft_.trackChoices.empty()) {
    int itemId = 1;
    for (const auto& id : draft_.trackChoices) {
      const Track* track = project.findTrack(id);
      if (track == nullptr) continue;
      scopeTracks_.push_back(id);
      scope_.addItem("Track " + toJuce(track->name) + " (" + toJuce(id) + ")", itemId++);
    }
    scopeTracks_.emplace_back();
    scope_.addItem("No track: the whole project", itemId);
    scope_.setSelectedItemIndex(0, juce::dontSendNotification);
    scope_.onChange = [this] {
      const int index = scope_.getSelectedItemIndex();
      if (index >= 0 && index < static_cast<int>(scopeTracks_.size())) draft_.anchor.track = scopeTracks_[static_cast<std::size_t>(index)];
      updateWhere();
    };
    if (!scopeTracks_.empty()) draft_.anchor.track = scopeTracks_.front();
    scope_.setTooltip("The selection covers several tracks: choose the one the comment is about");
  }
  scope_.setVisible(!draft_.trackChoices.empty());

  text_.setMultiLine(true, true);
  text_.setReturnKeyStartsNewLine(true);
  text_.setFont(theme::font(14.0f));
  text_.setTextToShowWhenEmpty("What should change here? e.g. \"fill mais agressivo\", \"too much reverb\"", theme::textDim);
  text_.addKeyListener(this);

  forAgent_.setTooltip("The agent should act on it (the usual request)");
  forHuman_.setTooltip("A note or a question for a human");
  forAny_.setTooltip("Whoever gets to it first");
  forAgent_.onClick = [this] { setAssignee("agent"); };
  forHuman_.onClick = [this] { setAssignee("human"); };
  forAny_.onClick = [this] { setAssignee("any"); };
  setAssignee(draft_.assignee.empty() ? std::string("agent") : draft_.assignee);

  for (const char* tag : kQuickTags) {
    auto chip = std::make_unique<ToggleChip>(tag, theme::accent);
    ToggleChip* raw = chip.get();
    chip->setActive(std::find(draft_.tags.begin(), draft_.tags.end(), tag) != draft_.tags.end());
    chip->onClick = [raw] { raw->setActive(!raw->isActive()); };
    addAndMakeVisible(*chip);
    tagChips_.push_back(std::move(chip));
  }
  moreTags_.setTextToShowWhenEmpty("more tags, comma separated", theme::textDim);
  moreTags_.addKeyListener(this);

  save_.setTooltip("Save the comment (Ctrl+Enter)");
  save_.onClick = [this] { save(); };
  cancel_.onClick = [this] {
    if (onClose) onClose();
  };

  for (juce::Component* c :
       {static_cast<juce::Component*>(&whereCaption_), static_cast<juce::Component*>(&where_),
        static_cast<juce::Component*>(&scope_), static_cast<juce::Component*>(&textCaption_),
        static_cast<juce::Component*>(&text_), static_cast<juce::Component*>(&forCaption_),
        static_cast<juce::Component*>(&forAgent_), static_cast<juce::Component*>(&forHuman_),
        static_cast<juce::Component*>(&forAny_), static_cast<juce::Component*>(&tagsCaption_),
        static_cast<juce::Component*>(&moreTags_), static_cast<juce::Component*>(&status_),
        static_cast<juce::Component*>(&save_), static_cast<juce::Component*>(&cancel_)})
    addChildComponent(c);
  for (juce::Component* c : getChildren())
    if (c != &scope_ || !draft_.trackChoices.empty()) c->setVisible(true);

  updateWhere();
  setSize(560, draft_.trackChoices.empty() ? 356 : 390);
}

CommentDialog::~CommentDialog() {
  text_.removeKeyListener(this);
  moreTags_.removeKeyListener(this);
}

void CommentDialog::parentHierarchyChanged() {
  juce::Component::SafePointer<juce::TextEditor> editor(&text_);
  juce::MessageManager::callAsync([editor] {
    if (editor != nullptr && editor->isShowing()) editor->grabKeyboardFocus();
  });
}

void CommentDialog::updateWhere() {
  where_.setText(anchorLabel(shell_.project(), draft_.anchor), juce::dontSendNotification);
  where_.setTooltip("The comment will be anchored here: " + where_.getText());
}

void CommentDialog::setAssignee(const std::string& assignee) {
  draft_.assignee = assignee;
  forAgent_.setActive(assignee == "agent");
  forHuman_.setActive(assignee == "human");
  forAny_.setActive(assignee == "any");
}

std::vector<std::string> CommentDialog::chosenTags() const {
  std::vector<std::string> tags;
  for (const auto& chip : tagChips_)
    if (chip->isActive()) tags.push_back(toStd(chip->getButtonText()));
  for (const auto& token : juce::StringArray::fromTokens(moreTags_.getText(), ",;", "")) {
    const std::string tag = toStd(token.trim().toLowerCase().replaceCharacter(' ', '-'));
    if (!tag.empty() && std::find(tags.begin(), tags.end(), tag) == tags.end()) tags.push_back(tag);
  }
  return tags;
}

void CommentDialog::paint(juce::Graphics& g) { g.fillAll(theme::panel); }

void CommentDialog::resized() {
  auto area = getLocalBounds().reduced(14, 12);
  auto whereRow = area.removeFromTop(24);
  whereCaption_.setBounds(whereRow.removeFromLeft(kCaptionWidth));
  where_.setBounds(whereRow);
  if (scope_.isVisible()) {
    area.removeFromTop(6);
    scope_.setBounds(area.removeFromTop(26).withTrimmedLeft(kCaptionWidth).removeFromLeft(300));
  }
  area.removeFromTop(10);

  auto bottom = area.removeFromBottom(28);
  save_.setBounds(bottom.removeFromRight(116));
  bottom.removeFromRight(8);
  cancel_.setBounds(bottom.removeFromRight(80));
  bottom.removeFromRight(10);
  status_.setBounds(bottom);
  area.removeFromBottom(12);

  auto moreRow = area.removeFromBottom(24);
  moreTags_.setBounds(moreRow.withTrimmedLeft(kCaptionWidth));
  area.removeFromBottom(5);
  auto tagsRow = area.removeFromBottom(24);
  tagsCaption_.setBounds(tagsRow.removeFromLeft(kCaptionWidth));
  for (auto& chip : tagChips_) {
    const int width = juce::GlyphArrangement::getStringWidthInt(theme::font(12.0f, true), chip->getButtonText()) + 16;
    chip->setBounds(tagsRow.removeFromLeft(width).reduced(0, 1));
    tagsRow.removeFromLeft(4);
  }
  area.removeFromBottom(10);
  auto forRow = area.removeFromBottom(24);
  forCaption_.setBounds(forRow.removeFromLeft(kCaptionWidth));
  for (auto* chip : {&forAgent_, &forHuman_, &forAny_}) {
    chip->setBounds(forRow.removeFromLeft(78).reduced(0, 1));
    forRow.removeFromLeft(4);
  }
  area.removeFromBottom(10);

  textCaption_.setBounds(area.removeFromLeft(kCaptionWidth).removeFromTop(24));
  text_.setBounds(area);
}

bool CommentDialog::keyPressed(const juce::KeyPress& key, juce::Component*) {
  if (key.getKeyCode() == juce::KeyPress::returnKey && key.getModifiers().isCommandDown()) {
    save();
    return true;
  }
  return false;
}

void CommentDialog::save() {
  const std::string text = toStd(text_.getText().trim());
  if (text.empty()) {
    status_.setText("Write the comment first.", juce::dontSendNotification);
    text_.grabKeyboardFocus();
    return;
  }
  draft_.tags = chosenTags();
  json params = draftParams(shell_.project(), draft_);
  params["message"] = text;
  const auto result = shell_.runner.run("comment.add", params);
  if (!result) {
    const auto& log = shell_.runner.log();
    status_.setText(log.empty() ? juce::String("Could not add the comment.") : log.back().text, juce::dontSendNotification);
    status_.setColour(juce::Label::textColourId, theme::record.brighter(0.3f));
    return;
  }
  const juce::String id = textOf(*result, "id");
  const juce::String label = textOf(*result, "label");
  shell_.runner.report("Comment " + id + " added" + (label.isEmpty() ? juce::String() : " (" + label + ")"));
  if (onClose) onClose();
}

}  // namespace maxdaw::ui
