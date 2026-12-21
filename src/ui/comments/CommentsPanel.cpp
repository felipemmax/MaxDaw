#include "ui/comments/CommentsPanel.h"

#include <algorithm>
#include <vector>

#include "ui/comments/CommentModel.h"
#include "ui/util/UiText.h"

namespace maxdaw::ui {

namespace {
constexpr int kToolbarHeight = 30;
}

// The list itself: one painted row per comment (no component per row).
class CommentsPanel::Rows final : public juce::Component, public juce::TooltipClient {
 public:
  struct Item {
    std::string id;
    juce::Colour colour;
    juce::String where, text, author, age;
    int replies = 0;
    bool open = true;
    bool orphaned = false;
  };

  static constexpr int kRowHeight = 44;

  explicit Rows(Shell& shell) : shell_(shell) {}

  void setItems(std::vector<Item> items) {
    items_ = std::move(items);
    hovered_ = -1;
    repaint();
  }
  bool empty() const { return items_.empty(); }
  int count() const { return static_cast<int>(items_.size()); }

  void paint(juce::Graphics& g) override {
    const auto visible = g.getClipBounds();
    for (int i = 0; i < count(); ++i) {
      const juce::Rectangle<int> row(0, i * kRowHeight, getWidth(), kRowHeight);
      if (!row.intersects(visible)) continue;
      const Item& item = items_[static_cast<std::size_t>(i)];
      if (item.id == selected_)
        g.setColour(theme::accent.withAlpha(0.22f));
      else if (i == hovered_)
        g.setColour(theme::panelRaised);
      else
        g.setColour(i % 2 == 0 ? theme::lane : theme::laneAlt);
      g.fillRect(row);
      g.setColour(theme::background);
      g.fillRect(row.getX(), row.getBottom() - 1, row.getWidth(), 1);

      auto area = row.reduced(10, 4);
      const auto dot = area.removeFromLeft(12).toFloat().withHeight(18.0f).withSizeKeepingCentre(9.0f, 9.0f);
      g.setColour(item.colour);
      if (item.open)
        g.fillEllipse(dot);
      else
        g.drawEllipse(dot.reduced(0.5f), 1.5f);
      area.removeFromLeft(6);

      auto top = area.removeFromTop(18);
      juce::String meta = item.author;
      if (item.age.isNotEmpty()) meta += juce::String::fromUTF8(" \xc2\xb7 ") + item.age;
      if (item.replies > 0)
        meta += juce::String::fromUTF8(" \xc2\xb7 ") + juce::String(item.replies) + (item.replies == 1 ? " reply" : " replies");
      g.setFont(theme::font(11.5f));
      const int metaWidth = std::min(top.getWidth() / 2, juce::GlyphArrangement::getStringWidthInt(theme::font(11.5f), meta) + 8);
      g.setColour(theme::textDim);
      g.drawText(meta, top.removeFromRight(metaWidth), juce::Justification::centredRight, true);
      g.setColour(item.orphaned ? theme::textDim : theme::text);
      g.setFont(theme::font(12.5f, true));
      g.drawText(item.where, top, juce::Justification::centredLeft, true);

      g.setFont(theme::font(13.0f));
      g.setColour(item.open ? theme::text.withAlpha(0.88f) : theme::textDim);
      g.drawText(item.text, area, juce::Justification::centredLeft, true);
    }
  }

  void mouseMove(const juce::MouseEvent& e) override { setHovered(rowAt(e.y)); }
  void mouseExit(const juce::MouseEvent&) override { setHovered(-1); }

  void mouseDown(const juce::MouseEvent& e) override {
    const int row = rowAt(e.y);
    if (row < 0) return;
    const std::string id = items_[static_cast<std::size_t>(row)].id;
    selected_ = id;
    repaint();
    if (e.mods.isPopupMenu()) {
      showMenu(id, row);
      return;
    }
    actions::revealComment(shell_, id);
  }

  void mouseDoubleClick(const juce::MouseEvent& e) override {
    const int row = rowAt(e.y);
    if (row < 0) return;
    actions::openComment(shell_, items_[static_cast<std::size_t>(row)].id, this, rowBounds(row));
  }

  juce::String getTooltip() override {
    if (hovered_ < 0 || hovered_ >= count()) return {};
    const Comment* comment = shell_.project().findComment(items_[static_cast<std::size_t>(hovered_)].id);
    if (comment == nullptr) return {};
    return commentTooltip(shell_.project(), *comment) + "\n\nClick: go there.  Double-click: open the thread.";
  }

 private:
  int rowAt(int y) const {
    const int row = y / kRowHeight;
    return y >= 0 && row < count() ? row : -1;
  }
  juce::Rectangle<int> rowBounds(int row) const { return {0, row * kRowHeight, getWidth(), kRowHeight}; }

  void setHovered(int row) {
    if (row == hovered_) return;
    hovered_ = row;
    repaint();
  }

  void showMenu(const std::string& id, int row) {
    const Comment* comment = shell_.project().findComment(id);
    if (comment == nullptr) return;
    Shell* s = &shell_;
    juce::Component::SafePointer<Rows> self(this);
    const auto area = rowBounds(row);
    juce::PopupMenu menu;
    menu.addItem("Open thread...", [s, id, self, area] {
      if (self != nullptr) actions::openComment(*s, id, self.getComponent(), area);
    });
    menu.addItem("Go there", [s, id] { actions::revealComment(*s, id); });
    menu.addSeparator();
    const std::string me = shell_.settings.userName();
    if (comment->isOpen()) {
      menu.addItem("Mark done", [s, id, me] {
        s->runner.run("comment.resolve", json{{"id", id}, {"resolution", "Marked done by " + me + "."}, {"status", "done"}});
      });
      menu.addItem("Won't do", [s, id, me] {
        s->runner.run("comment.resolve", json{{"id", id}, {"resolution", "Dropped by " + me + "."}, {"status", "wontdo"}});
      });
      const std::string other = comment->assignee == "agent" ? "human" : "agent";
      menu.addItem("Assign to " + toJuce(other), [s, id, other] { s->runner.run("comment.set", json{{"id", id}, {"assignee", other}}); });
    } else {
      menu.addItem("Reopen", [s, id] { s->runner.run("comment.reopen", json{{"id", id}}); });
    }
    menu.addSeparator();
    menu.addItem("Delete...", [s, id, self] {
      const auto options = juce::MessageBoxOptions::makeOptionsOkCancel(
          juce::MessageBoxIconType::WarningIcon, "Delete comment " + toJuce(id) + "?",
          "The comment and its replies are deleted for everyone. Comments are not part of undo, so this cannot be undone.",
          "Delete", "Keep it", self.getComponent());
      juce::AlertWindow::showAsync(options, [s, id](int choice) {
        if (choice == 1) s->runner.run("comment.remove", json{{"id", id}});
      });
    });
    menu.showMenuAsync(juce::PopupMenu::Options());
  }

  Shell& shell_;
  std::vector<Item> items_;
  int hovered_ = -1;
  std::string selected_;
};

CommentsPanel::CommentsPanel(Shell& shell) : shell_(shell), rows_(std::make_unique<Rows>(shell)) {
  open_.setTooltip("Only comments still to be acted on");
  all_.setTooltip("Also the resolved ones (done / won't do)");
  everyone_.setTooltip("Comments for anyone");
  forAgent_.setTooltip("Requests the agent should act on");
  forHuman_.setTooltip("Notes and questions for a human");
  mine_.setTooltip("Comments you wrote (Options > Your name)");
  showResolved_.setTooltip("Draw resolved comments (grey) in the arrange view too");
  newComment_.setTooltip("Comment on the selection: the time selection, the selected clip or track (Ctrl+Alt+M)");
  open_.onClick = [this] { setStatus(Status::Open); };
  all_.onClick = [this] { setStatus(Status::All); };
  everyone_.onClick = [this] { setWho(Who::Everyone); };
  forAgent_.onClick = [this] { setWho(Who::Agent); };
  forHuman_.onClick = [this] { setWho(Who::Human); };
  mine_.onClick = [this] { setWho(Who::Mine); };
  showResolved_.onClick = [this] { shell_.state.setShowResolvedComments(!shell_.state.showResolvedComments()); };
  newComment_.onClick = [this] { actions::newComment(shell_, draftFromSelection(shell_)); };
  summary_.setFont(theme::font(12.0f));
  summary_.setColour(juce::Label::textColourId, theme::textDim);
  summary_.setInterceptsMouseClicks(false, false);
  for (juce::Component* c : {static_cast<juce::Component*>(&open_), static_cast<juce::Component*>(&all_),
                             static_cast<juce::Component*>(&everyone_), static_cast<juce::Component*>(&forAgent_),
                             static_cast<juce::Component*>(&forHuman_), static_cast<juce::Component*>(&mine_),
                             static_cast<juce::Component*>(&showResolved_), static_cast<juce::Component*>(&newComment_),
                             static_cast<juce::Component*>(&summary_)})
    addAndMakeVisible(c);

  viewport_.setViewedComponent(rows_.get(), false);
  viewport_.setScrollBarsShown(true, false);
  viewport_.setScrollBarThickness(10);
  addAndMakeVisible(viewport_);

  shell_.session().addListener(this);
  shell_.state.addListener(this);
  setStatus(Status::Open);
  setWho(Who::Everyone);
  viewChanged();
}

CommentsPanel::~CommentsPanel() {
  stopTimer();
  shell_.state.removeListener(this);
  shell_.session().removeListener(this);
}

void CommentsPanel::projectChanged(const ChangeSet& changes, const Project&) {
  // Positions and labels follow clips, tracks and the tempo map as well.
  if (changes.reset || changes.comments || changes.structure || changes.tempo || !changes.clips.empty() ||
      !changes.tracks.empty())
    rebuild();
}

void CommentsPanel::viewChanged() { showResolved_.setActive(shell_.state.showResolvedComments()); }

void CommentsPanel::visibilityChanged() {
  // Ages ("5m") only need refreshing while somebody can read them.
  if (isVisible())
    startTimer(30000);
  else
    stopTimer();
}

void CommentsPanel::timerCallback() { rebuild(); }

void CommentsPanel::setStatus(Status status) {
  status_ = status;
  open_.setActive(status == Status::Open);
  all_.setActive(status == Status::All);
  rebuild();
}

void CommentsPanel::setWho(Who who) {
  who_ = who;
  everyone_.setActive(who == Who::Everyone);
  forAgent_.setActive(who == Who::Agent);
  forHuman_.setActive(who == Who::Human);
  mine_.setActive(who == Who::Mine);
  rebuild();
}

void CommentsPanel::rebuild() {
  const Project& project = shell_.project();
  const std::string me = shell_.settings.userName();
  struct Sorted {
    Rows::Item item;
    bool orphaned;
    double beat;
    int track;
    std::size_t order;
  };
  std::vector<Sorted> sorted;
  int open = 0;
  int forHuman = 0;
  for (std::size_t i = 0; i < project.comments.size(); ++i) {
    const Comment& comment = project.comments[i];
    if (comment.isOpen()) {
      ++open;
      if (comment.assignee != "agent") ++forHuman;
    }
    if (status_ == Status::Open && !comment.isOpen()) continue;
    if (who_ == Who::Agent && comment.assignee == "human") continue;
    if (who_ == Who::Human && comment.assignee == "agent") continue;
    if (who_ == Who::Mine && comment.author != me) continue;
    const CommentPlace place = placeOf(project, comment);
    double beat = place.timed ? place.start : -1.0;
    if (!place.timed && !place.clipId.empty())
      if (const auto ref = project.findClip(place.clipId)) beat = ref.clip->start;
    Rows::Item item;
    item.id = comment.id;
    item.colour = commentColour(comment);
    item.where = toJuce(comment.id) + "   " + commentWhere(project, comment);
    item.text = firstLine(comment.text, 220);
    if (!comment.isOpen())
      item.text = juce::String(comment.status == "wontdo" ? "[won't do] " : "[done] ") +
                  (comment.resolution.empty() ? item.text : firstLine(comment.resolution, 200) + "   <-   " + item.text);
    item.author = authorText(comment.author, comment.authorKind);
    item.age = ageText(comment.updatedAt.empty() ? comment.createdAt : comment.updatedAt);
    item.replies = static_cast<int>(comment.replies.size());
    item.open = comment.isOpen();
    item.orphaned = place.orphaned;
    sorted.push_back({std::move(item), place.orphaned, beat, place.trackIndex, i});
  }
  std::stable_sort(sorted.begin(), sorted.end(), [](const Sorted& a, const Sorted& b) {
    if (a.orphaned != b.orphaned) return !a.orphaned;
    if (a.beat != b.beat) return a.beat < b.beat;
    if (a.track != b.track) return a.track < b.track;
    return a.order < b.order;
  });
  std::vector<Rows::Item> items;
  for (auto& entry : sorted) items.push_back(std::move(entry.item));
  const int shown = static_cast<int>(items.size());
  rows_->setItems(std::move(items));

  juce::String summary = juce::String(open) + " open";
  if (forHuman > 0) summary += juce::String::fromUTF8(" \xc2\xb7 ") + juce::String(forHuman) + " for a human";
  summary += juce::String::fromUTF8(" \xc2\xb7 ") + juce::String(static_cast<int>(project.comments.size())) + " in all";
  if (shown != (status_ == Status::Open ? open : static_cast<int>(project.comments.size())))
    summary += "  (" + juce::String(shown) + " shown)";
  summary_.setText(summary, juce::dontSendNotification);
  resized();
  repaint();
}

void CommentsPanel::paint(juce::Graphics& g) {
  g.fillAll(theme::background);
  g.setColour(theme::panel);
  g.fillRect(0, 0, getWidth(), kToolbarHeight);
  if (rows_->empty()) {
    const bool none = shell_.project().comments.empty();
    g.setColour(theme::textDim);
    g.setFont(theme::font(13.0f));
    const juce::String text =
        none ? "No comments yet. Leave the agent a request at an exact place: drag over empty lanes in the arrange view to "
               "select a range (Shift+drag in the ruler for the whole project) and press Ctrl+Alt+M, or right-click a clip, "
               "a track header, an effect or the ruler."
             : "No comments match these filters.";
    g.drawFittedText(text, getLocalBounds().withTrimmedTop(kToolbarHeight).reduced(16, 12).removeFromTop(60),
                     juce::Justification::topLeft, 3);
  }
}

void CommentsPanel::resized() {
  auto bar = getLocalBounds().removeFromTop(kToolbarHeight).reduced(8, 4);
  const auto place = [&bar](juce::Component& c, int width) {
    c.setBounds(bar.removeFromLeft(width));
    bar.removeFromLeft(3);
  };
  place(open_, 50);
  place(all_, 36);
  bar.removeFromLeft(10);
  place(everyone_, 74);
  place(forAgent_, 74);
  place(forHuman_, 78);
  place(mine_, 46);
  newComment_.setBounds(bar.removeFromRight(110));
  bar.removeFromRight(6);
  showResolved_.setBounds(bar.removeFromRight(170));
  bar.removeFromRight(6);
  bar.removeFromLeft(10);
  summary_.setBounds(bar);

  viewport_.setBounds(getLocalBounds().withTrimmedTop(kToolbarHeight));
  rows_->setSize(std::max(1, viewport_.getWidth() - viewport_.getScrollBarThickness()),
                 std::max(1, rows_->count() * Rows::kRowHeight));
}

}  // namespace maxdaw::ui
