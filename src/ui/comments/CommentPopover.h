#pragma once

#include <memory>
#include <string>

#include <juce_gui_basics/juce_gui_basics.h>

#include "ui/util/Shell.h"
#include "ui/util/Widgets.h"

namespace maxdaw::ui {

// One comment's thread in a call-out box: the request, the replies, the resolution,
// a reply box and the actions (resolve, won't do, reopen, assign, edit, delete). It
// is live: an agent replying or resolving while it is open shows up at once.
class CommentPopover final : public juce::Component,
                             private Session::Listener,
                             private juce::AsyncUpdater,
                             private juce::KeyListener {
 public:
  CommentPopover(Shell& shell, std::string commentId);
  ~CommentPopover() override;

  const std::string& commentId() const { return id_; }

  void paint(juce::Graphics&) override;
  void resized() override;

  static constexpr int kWidth = 460;

 private:
  class Thread;

  void projectChanged(const ChangeSet& changes, const Project& before) override;
  void handleAsyncUpdate() override { refresh(); }
  bool keyPressed(const juce::KeyPress& key, juce::Component* origin) override;
  void parentHierarchyChanged() override;

  void refresh();
  void submit();  // reply, or save the edited text
  void resolve(const char* status);
  void reopen();
  void reassign();
  void toggleEdit();
  void confirmRemove();
  void close();
  std::string typedText() const;
  // Empty `text`: the hint for the current state (what Ctrl+Enter and the typed text do).
  void showHint(const juce::String& text, bool error);

  Shell& shell_;
  std::string id_;
  juce::String title_, where_, author_;
  juce::Colour colour_;
  bool gone_ = false;
  bool editing_ = false;
  bool hintIsError_ = false;
  std::size_t shownEntries_ = 0;
  std::unique_ptr<Thread> thread_;
  juce::Viewport viewport_;
  juce::TextEditor input_;
  juce::Label hint_;
  FlatButton submit_{"Reply"};
  FlatButton resolve_{"Resolve"};
  FlatButton wontdo_{"Won't do"};
  FlatButton reopen_{"Reopen"};
  FlatButton assign_;
  FlatButton edit_{"Edit"};
  FlatButton remove_{"Delete"};
};

}  // namespace maxdaw::ui
