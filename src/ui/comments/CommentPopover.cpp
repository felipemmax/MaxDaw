#include "ui/comments/CommentPopover.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "ui/Theme.h"
#include "ui/comments/CommentModel.h"
#include "ui/util/UiText.h"

namespace maxdaw::ui {

namespace {

constexpr int kHeaderHeight = 54;
constexpr int kInputHeight = 54;
constexpr int kMaxThreadHeight = 300;
constexpr int kPad = 12;

juce::Colour authorColour(const std::string& kind) {
  return kind == "agent" ? theme::commentAgent.brighter(0.2f) : theme::commentHuman.brighter(0.25f);
}

}  // namespace

// The messages of the thread, painted one after another with wrapped text.
class CommentPopover::Thread final : public juce::Component {
 public:
  struct Entry {
    juce::String who;
    juce::String when;
    juce::String text;
    juce::Colour accent;
    bool resolution = false;
  };

  // Lays the entries out for `width` and returns the height they need.
  int setEntries(std::vector<Entry> entries, int width) {
    entries_ = std::move(entries);
    layouts_.clear();
    tops_.clear();
    int y = 2;
    for (const auto& entry : entries_) {
      juce::AttributedString text;
      text.setWordWrap(juce::AttributedString::byWord);
      text.append(entry.text.isEmpty() ? juce::String("(no text)") : entry.text, theme::font(13.5f),
                  entry.text.isEmpty() ? theme::textDim : theme::text);
      juce::TextLayout layout;
      layout.createLayout(text, static_cast<float>(width - kTextIndent - 4));
      tops_.push_back(y);
      y += kWhoHeight + static_cast<int>(std::ceil(layout.getHeight())) + kGap;
      layouts_.push_back(std::move(layout));
    }
    setSize(width, std::max(1, y));
    repaint();
    return y;
  }

  void paint(juce::Graphics& g) override {
    for (std::size_t i = 0; i < entries_.size(); ++i) {
      const Entry& entry = entries_[i];
      const int top = tops_[i];
      const int height = kWhoHeight + static_cast<int>(std::ceil(layouts_[i].getHeight()));
      if (entry.resolution) {
        g.setColour(entry.accent.withAlpha(0.12f));
        g.fillRoundedRectangle(juce::Rectangle<float>(0.0f, static_cast<float>(top) - 2.0f, static_cast<float>(getWidth()),
                                                      static_cast<float>(height) + 4.0f),
                               3.0f);
      }
      g.setColour(entry.accent);
      g.fillRect(0, top, 2, height);
      g.setFont(theme::font(12.0f, true));
      const int whoWidth = std::min(getWidth() - kTextIndent - 60,
                                    juce::GlyphArrangement::getStringWidthInt(theme::font(12.0f, true), entry.who) + 2);
      g.drawText(entry.who, kTextIndent, top, whoWidth, kWhoHeight - 2, juce::Justification::centredLeft, true);
      g.setColour(theme::textDim);
      g.setFont(theme::font(11.5f));
      g.drawText(entry.when, kTextIndent + whoWidth + 8, top, getWidth() - kTextIndent - whoWidth - 8, kWhoHeight - 2,
                 juce::Justification::centredLeft, true);
      layouts_[i].draw(g, juce::Rectangle<float>(static_cast<float>(kTextIndent), static_cast<float>(top + kWhoHeight),
                                                 static_cast<float>(getWidth() - kTextIndent - 4), layouts_[i].getHeight()));
    }
  }

 private:
  static constexpr int kTextIndent = 10;
  static constexpr int kWhoHeight = 18;
  static constexpr int kGap = 10;
  std::vector<Entry> entries_;
  std::vector<juce::TextLayout> layouts_;
  std::vector<int> tops_;
};

CommentPopover::CommentPopover(Shell& shell, std::string commentId)
    : shell_(shell), id_(std::move(commentId)), thread_(std::make_unique<Thread>()) {
  viewport_.setViewedComponent(thread_.get(), false);
  viewport_.setScrollBarsShown(true, false);
  viewport_.setScrollBarThickness(8);
  addAndMakeVisible(viewport_);

  input_.setMultiLine(true, true);
  input_.setReturnKeyStartsNewLine(true);
  input_.setFont(theme::font(13.5f));
  input_.setTextToShowWhenEmpty("Write a reply (Ctrl+Enter sends it)", theme::textDim);
  input_.addKeyListener(this);
  addAndMakeVisible(input_);

  hint_.setFont(theme::font(11.0f));
  hint_.setColour(juce::Label::textColourId, theme::textDim);
  hint_.setBorderSize(juce::BorderSize<int>(0));
  addAndMakeVisible(hint_);

  submit_.onClick = [this] { submit(); };
  resolve_.onClick = [this] { resolve("done"); };
  wontdo_.onClick = [this] { resolve("wontdo"); };
  reopen_.onClick = [this] { reopen(); };
  assign_.onClick = [this] { reassign(); };
  edit_.onClick = [this] { toggleEdit(); };
  remove_.onClick = [this] { confirmRemove(); };
  resolve_.setTooltip("Mark it done. What you typed above becomes the resolution.");
  wontdo_.setTooltip("Close it without doing it. What you typed above says why.");
  reopen_.setTooltip("Open it again. What you typed above is added as a reply.");
  edit_.setTooltip("Change the text of the request");
  remove_.setTooltip("Delete the comment and its thread (comments are not part of undo)");
  for (juce::Component* c : {static_cast<juce::Component*>(&submit_), static_cast<juce::Component*>(&resolve_),
                             static_cast<juce::Component*>(&wontdo_), static_cast<juce::Component*>(&reopen_),
                             static_cast<juce::Component*>(&assign_), static_cast<juce::Component*>(&edit_),
                             static_cast<juce::Component*>(&remove_)})
    addAndMakeVisible(c);

  shell_.session().addListener(this);
  refresh();
}

CommentPopover::~CommentPopover() {
  cancelPendingUpdate();
  input_.removeKeyListener(this);
  shell_.session().removeListener(this);
}

void CommentPopover::projectChanged(const ChangeSet& changes, const Project&) {
  if (changes.reset || changes.comments || changes.structure || !changes.clips.empty()) triggerAsyncUpdate();
}

void CommentPopover::parentHierarchyChanged() {
  // Ready to type a reply as soon as the box appears.
  juce::Component::SafePointer<juce::TextEditor> editor(&input_);
  juce::MessageManager::callAsync([editor] {
    if (editor != nullptr && editor->isShowing()) editor->grabKeyboardFocus();
  });
}

void CommentPopover::refresh() {
  const Project& project = shell_.project();
  const Comment* comment = project.findComment(id_);
  gone_ = comment == nullptr;
  std::vector<Thread::Entry> entries;
  if (gone_) {
    title_ = toJuce(id_);
    where_ = "This comment was removed.";
    colour_ = theme::commentDone;
  } else {
    colour_ = commentColour(*comment);
    title_ = toJuce(comment->id) + juce::String::fromUTF8("  \xc2\xb7  ") + statusText(*comment);
    where_ = commentWhere(project, *comment);
    juce::String tags;
    for (const auto& tag : comment->tags) tags += " #" + toJuce(tag);
    if (tags.isNotEmpty()) where_ += "  " + tags.trim();

    entries.push_back({authorText(comment->author, comment->authorKind), ageText(comment->createdAt), toJuce(comment->text),
                       authorColour(comment->authorKind), false});
    for (const auto& reply : comment->replies)
      entries.push_back({authorText(reply.author, reply.authorKind), ageText(reply.at), toJuce(reply.text),
                         authorColour(reply.authorKind), false});
    if (!comment->isOpen()) {
      const bool done = comment->status == "done";
      juce::String who = comment->resolvedBy.empty() ? juce::String("Resolved") : toJuce(comment->resolvedBy);
      who += done ? " resolved it" : " won't do it";
      entries.push_back({who, ageText(comment->updatedAt), toJuce(comment->resolution), done ? theme::meterLow : theme::commentDone,
                         true});
    }
  }

  const int threadWidth = kWidth - 2 * kPad - viewport_.getScrollBarThickness();
  const auto entryCount = entries.size();
  const int threadHeight = thread_->setEntries(std::move(entries), threadWidth);

  const bool open = !gone_ && comment->isOpen();
  submit_.setButtonText(editing_ ? "Save text" : "Reply");
  edit_.setButtonText(editing_ ? "Cancel edit" : "Edit");
  resolve_.setVisible(open);
  wontdo_.setVisible(open);
  reopen_.setVisible(!gone_ && !open);
  assign_.setVisible(open);
  if (!gone_)
    assign_.setButtonText(comment->assignee == "agent" ? "Assign to human" : "Assign to agent");
  for (juce::Component* c : {static_cast<juce::Component*>(&submit_), static_cast<juce::Component*>(&assign_),
                             static_cast<juce::Component*>(&edit_), static_cast<juce::Component*>(&remove_),
                             static_cast<juce::Component*>(&input_)})
    c->setEnabled(!gone_);
  if (gone_) editing_ = false;
  if (!hintIsError_) showHint({}, false);

  const int viewportHeight = juce::jlimit(30, kMaxThreadHeight, threadHeight);
  const int height = kHeaderHeight + viewportHeight + 8 + kInputHeight + 4 + 16 + 6 + 26 + 6 + 24 + kPad;
  if (getHeight() != height || getWidth() != kWidth)
    setSize(kWidth, height);
  else
    resized();
  // A long thread opens on its latest messages, and follows new ones.
  if (entryCount != shownEntries_) viewport_.setViewPosition(0, std::max(0, threadHeight - viewportHeight));
  shownEntries_ = entryCount;
  repaint();
}

void CommentPopover::paint(juce::Graphics& g) {
  // The call-out box itself is see-through; the thread must not be.
  g.setColour(theme::panel);
  g.fillRoundedRectangle(getLocalBounds().toFloat(), 4.0f);
  const auto dot = juce::Rectangle<float>(static_cast<float>(kPad), 12.0f, 11.0f, 11.0f);
  g.setColour(colour_);
  g.fillEllipse(dot);
  g.setColour(theme::text);
  g.setFont(theme::font(14.0f, true));
  g.drawText(title_, kPad + 18, 6, getWidth() - 2 * kPad - 18, 22, juce::Justification::centredLeft, true);
  g.setColour(theme::textDim);
  g.setFont(theme::font(12.5f));
  g.drawText(where_, kPad, 28, getWidth() - 2 * kPad, 18, juce::Justification::centredLeft, true);
  g.setColour(theme::gridBeat);
  g.fillRect(kPad, kHeaderHeight - 4, getWidth() - 2 * kPad, 1);
}

void CommentPopover::resized() {
  auto area = getLocalBounds().reduced(kPad, 0);
  area.removeFromTop(kHeaderHeight);
  area.removeFromBottom(kPad);
  auto row2 = area.removeFromBottom(24);
  area.removeFromBottom(6);
  auto row1 = area.removeFromBottom(26);
  area.removeFromBottom(6);
  hint_.setBounds(area.removeFromBottom(16));
  area.removeFromBottom(4);
  input_.setBounds(area.removeFromBottom(kInputHeight));
  area.removeFromBottom(8);
  viewport_.setBounds(area);
  thread_->setSize(area.getWidth() - viewport_.getScrollBarThickness(), thread_->getHeight());

  submit_.setBounds(row1.removeFromLeft(96));
  if (reopen_.isVisible()) {
    reopen_.setBounds(row1.removeFromRight(96));
  } else {
    wontdo_.setBounds(row1.removeFromRight(86));
    row1.removeFromRight(6);
    resolve_.setBounds(row1.removeFromRight(86));
  }
  assign_.setBounds(row2.removeFromLeft(128));
  row2.removeFromLeft(6);
  edit_.setBounds(row2.removeFromLeft(90));
  remove_.setBounds(row2.removeFromRight(70));
}

bool CommentPopover::keyPressed(const juce::KeyPress& key, juce::Component*) {
  if (key.getKeyCode() == juce::KeyPress::returnKey && key.getModifiers().isCommandDown()) {
    submit();
    return true;
  }
  return false;
}

std::string CommentPopover::typedText() const { return toStd(input_.getText().trim()); }

void CommentPopover::showHint(const juce::String& text, bool error) {
  hintIsError_ = error && text.isNotEmpty();
  if (hintIsError_) {
    hint_.setColour(juce::Label::textColourId, theme::record.brighter(0.3f));
    hint_.setText(text, juce::dontSendNotification);
    return;
  }
  hint_.setColour(juce::Label::textColourId, theme::textDim);
  const Comment* comment = shell_.project().findComment(id_);
  juce::String hint;
  if (comment == nullptr)
    hint = {};
  else if (editing_)
    hint = "Editing the request: Save text (Ctrl+Enter) or Cancel edit.";
  else if (comment->isOpen())
    hint = "Ctrl+Enter replies. Typed text also becomes the resolution of Resolve / Won't do.";
  else
    hint = "Ctrl+Enter replies. Typed text is also the reason given when you Reopen.";
  hint_.setText(text.isNotEmpty() ? text : hint, juce::dontSendNotification);
}

void CommentPopover::submit() {
  if (gone_) return;
  const std::string text = typedText();
  if (text.empty()) {
    showHint(editing_ ? "The text cannot be empty." : "Type a reply first.", true);
    return;
  }
  const bool ok = editing_ ? shell_.runner.run("comment.set", json{{"id", id_}, {"message", text}}).has_value()
                           : shell_.runner.run("comment.reply", json{{"id", id_}, {"message", text}}).has_value();
  if (!ok) {
    showHint("Failed - see the status bar.", true);
    return;
  }
  editing_ = false;
  input_.clear();
  showHint({}, false);
  refresh();
}

void CommentPopover::resolve(const char* status) {
  if (gone_ || editing_) return;
  std::string resolution = typedText();
  if (resolution.empty())
    resolution = std::string(status) == "done" ? "Marked done by " + shell_.settings.userName() + "."
                                               : "Dropped by " + shell_.settings.userName() + ".";
  if (!shell_.runner.run("comment.resolve", json{{"id", id_}, {"resolution", resolution}, {"status", status}})) {
    showHint("Failed - see the status bar.", true);
    return;
  }
  input_.clear();
  showHint({}, false);
}

void CommentPopover::reopen() {
  if (gone_) return;
  json params = {{"id", id_}};
  if (const std::string text = typedText(); !text.empty()) params["message"] = text;
  if (!shell_.runner.run("comment.reopen", params)) {
    showHint("Failed - see the status bar.", true);
    return;
  }
  input_.clear();
  showHint({}, false);
}

void CommentPopover::reassign() {
  const Comment* comment = shell_.project().findComment(id_);
  if (comment == nullptr) return;
  shell_.runner.run("comment.set", json{{"id", id_}, {"assignee", comment->assignee == "agent" ? "human" : "agent"}});
}

void CommentPopover::toggleEdit() {
  const Comment* comment = shell_.project().findComment(id_);
  if (comment == nullptr) return;
  editing_ = !editing_;
  input_.setText(editing_ ? toJuce(comment->text) : juce::String(), juce::dontSendNotification);
  showHint({}, false);
  refresh();
  input_.grabKeyboardFocus();
}

void CommentPopover::confirmRemove() {
  if (gone_) return;
  juce::Component::SafePointer<CommentPopover> self(this);
  const auto options = juce::MessageBoxOptions::makeOptionsOkCancel(
      juce::MessageBoxIconType::WarningIcon, "Delete comment " + toJuce(id_) + "?",
      "The comment and its replies are deleted for everyone. Comments are not part of undo, so this cannot be undone.\n\n"
      "To close a request instead, use Resolve or Won't do: it stays in the history.",
      "Delete", "Keep it", this);
  juce::AlertWindow::showAsync(options, [self](int choice) {
    if (self == nullptr || choice != 1) return;
    if (self->shell_.runner.run("comment.remove", json{{"id", self->id_}})) self->close();
  });
}

void CommentPopover::close() {
  if (auto* box = findParentComponentOfClass<juce::CallOutBox>()) box->dismiss();
}

}  // namespace maxdaw::ui
