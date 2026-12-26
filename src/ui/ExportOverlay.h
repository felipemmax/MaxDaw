#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <utility>
#include <vector>

#include <juce_gui_basics/juce_gui_basics.h>

#include "ui/util/Shell.h"
#include "ui/util/TaskbarProgress.h"
#include "ui/util/Widgets.h"

namespace maxdaw::ui {

// What the window shows while an audio export runs, whoever started it (this window, the
// CLI, an agent): the whole window darkens and takes no input but Cancel, because the
// project is locked (CommandSpec::lockedByExport), and a card tells how far it is. An
// export of the human's has the window from the moment it is asked for, also while it
// waits for the render of somebody else to end; an agent's only while it runs. When one of
// the human's ends, the card stays with the result until it is closed, whatever is exported
// after it; an agent's leaves a line in the status bar.
//
// It only watches the RenderService, so it is right for an export started before the
// window existed, and for one whose window was hidden meanwhile. It is modal only
// while it is on the screen: a hidden window must not block the others of the process.
class ExportOverlay final : public juce::Component, private juce::Timer {
 public:
  explicit ExportOverlay(Shell& shell);
  ~ExportOverlay() override;

  // An export runs, or one of the human's waits for its turn. Asks the engine, so it is
  // right between two looks at the status too.
  bool exportRunning() const;
  // The same for an export of the human's only: it is theirs to lose.
  bool ownExportRunning() const;
  // An export runs, or the card of the last one waits to be closed.
  bool isUp() const { return isVisible() || exportRunning(); }
  // Looks at the status now instead of at the next tick.
  void refresh();
  // Closes the card of an export that has ended.
  void dismiss();
  // The card lights up: what was tried does not work now.
  void flash();
  // "Exporting 42% - " while one runs, for the window's title.
  juce::String titlePrefix() const;
  // What the card shows: "waiting", "running", "finished", "failed", or "" without one.
  const char* cardName() const;
  // The sentence below the progress: what the human can count on meanwhile.
  juce::String footnote() const;
  juce::Rectangle<int> cardArea() const { return cardArea_; }

  std::function<void()> onTitleChanged;
  // The overlay has come up, or has gone: other windows of ours step aside and return.
  std::function<void(bool up)> onUpChanged;

  void paint(juce::Graphics& g) override;
  void resized() override;
  void mouseDown(const juce::MouseEvent& event) override;
  bool keyPressed(const juce::KeyPress& key) override;
  bool keyStateChanged(bool isKeyDown) override;
  bool canModalEventBeSentToComponent(const juce::Component* target) override;
  void inputAttemptWhenModal() override;

 private:
  enum class Card { None, Running, Finished, Failed };
  struct Note {
    juce::String text;
    juce::Colour colour;
  };

  void timerCallback() override;
  // The export the window is about: the human's, also while it waits, else the one that
  // runs, else the last one.
  ExportStatus current() const;
  // Not over: it runs, or waits for its turn.
  static bool isUnderWay(const ExportStatus& status) { return status.active || isWaiting(status); }
  static bool isWaiting(const ExportStatus& status);
  void begin();
  void ended(const ExportStatus& status);
  void updateRemaining();
  void showCard(Card card);
  void keepModal();
  double fraction() const;
  void cancel();
  juce::File file() const;

  int cardHeight() const;
  void paintRunning(juce::Graphics& g, juce::Rectangle<int> area);
  void paintFinished(juce::Graphics& g, juce::Rectangle<int> area);
  void paintFailed(juce::Graphics& g, juce::Rectangle<int> area);
  void paintFile(juce::Graphics& g, juce::Rectangle<int>& area) const;
  juce::String problemText() const;              // red: what is wrong with the file
  std::vector<Note> noteLines(int width) const;  // stems, the previous version, warnings
  juce::String reasonText(int width) const;      // why it failed

  Shell& shell_;
  ExportStatus status_;  // current(), at the last look
  std::uint64_t lastEnded_ = 0;  // see RenderService::endedExports
  std::optional<ExportStatus>
      kept_;  // an export of the human's that ended, until its card is closed
  Card card_ = Card::None;
  juce::Rectangle<int> cardArea_;
  double shownFraction_ = 0;  // eases towards the real one, which comes in steps
  std::deque<std::pair<double, double>>
      pace_;  // (elapsed seconds, fraction) of the last few seconds
  juce::String remaining_;
  double remainingAt_ = 0;  // when it was worked out, in elapsed seconds
  juce::uint32 lingerUntil_ = 0;
  juce::uint32 flashUntil_ = 0;
  juce::uint32 failedUntil_ = 0;  // the taskbar button stays red until then
  juce::String shownTitle_;

  TaskbarProgress taskbar_;
  FlatButton cancel_{"Cancel"};
  FlatButton close_{"Close"};
  FlatButton reveal_{"Show in folder"};
  FlatButton play_{"Play"};
};

}  // namespace maxdaw::ui
