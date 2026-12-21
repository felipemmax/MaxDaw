#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <juce_gui_basics/juce_gui_basics.h>

#include "ui/Theme.h"
#include "ui/comments/CommentModel.h"
#include "ui/util/Shell.h"
#include "ui/util/Widgets.h"

namespace maxdaw::ui {

// "New comment": the request (multi-line), who should act on it (the agent by
// default), quick tags, and where it will be anchored, shown before saving. Saving
// runs comment.add; Ctrl+Enter saves, Escape closes.
class CommentDialog final : public juce::Component, private juce::KeyListener {
 public:
  CommentDialog(Shell& shell, CommentDraft draft);
  ~CommentDialog() override;

  // Called after a successful save or Cancel, so the owner can close the window.
  std::function<void()> onClose;

  void paint(juce::Graphics&) override;
  void resized() override;

 private:
  bool keyPressed(const juce::KeyPress& key, juce::Component* origin) override;
  void parentHierarchyChanged() override;
  void updateWhere();
  void setAssignee(const std::string& assignee);
  std::vector<std::string> chosenTags() const;
  void save();

  Shell& shell_;
  CommentDraft draft_;
  std::vector<std::string> scopeTracks_;  // per scope_ item; "" = the whole project
  juce::Label whereCaption_, where_, textCaption_, forCaption_, tagsCaption_, status_;
  juce::ComboBox scope_;
  juce::TextEditor text_;
  ToggleChip forAgent_{"Agent", theme::commentAgent};
  ToggleChip forHuman_{"Human", theme::commentHuman};
  ToggleChip forAny_{"Anyone", theme::commentAny};
  std::vector<std::unique_ptr<ToggleChip>> tagChips_;
  juce::TextEditor moreTags_;
  FlatButton save_{"Add comment"};
  FlatButton cancel_{"Cancel"};
};

}  // namespace maxdaw::ui
