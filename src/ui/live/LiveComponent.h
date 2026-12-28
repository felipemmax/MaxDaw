#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <juce_gui_basics/juce_gui_basics.h>

#include "ui/live/LiveFeed.h"
#include "ui/live/LiveModel.h"
#include "ui/live/LivePicture.h"
#include "ui/live/LiveWidgets.h"
#include "ui/live/NowRenderer.h"
#include "ui/live/TakePlayer.h"
#include "ui/util/LookAndFeel.h"
#include "ui/util/Widgets.h"

namespace maxdaw::ui {

// The content of the live window: the human follows the agents at work, listens to what they
// have made so far and talks to them, and none of it costs an agent anything. All it knows
// comes from the live folder (core/live), all it tells an agent goes there.
class LiveComponent final : public juce::Component, private juce::Timer {
 public:
  struct Options {
    juce::File program;  // that renders the version of now (NowRenderer)
    bool sound = true;   // false: no audio device is opened
    // Something fills the screen, a game or a presentation: nothing plays by itself.
    std::function<bool()> quiet;
  };
  explicit LiveComponent(Options options);
  ~LiveComponent() override;

  std::function<void()> onShow;              // another program asks for the window
  std::function<void(const juce::String&)> onTitle;
  std::function<void(bool)> onAlwaysOnTop;

  void paint(juce::Graphics&) override;
  void resized() override;
  bool keyPressed(const juce::KeyPress&) override;

  // What the buttons do.
  void listen();                            // "Hear the song", or "Stop"
  void listenTo(const std::string& take);
  void listenToNow();                       // a copy of the open project, rendered
  void setRecordingsHeard(bool heard);
  void send(bool stop);                     // without words: stop, and wait for me

  // For tests.
  juce::TextEditor& messageField() { return message_; }
  const LiveFeed& feed() const { return feed_; }
  LivePicture& picture() { return picture_; }
  const NowPanel& now() const { return now_; }
  NoticeBar& notice() { return notice_; }
  TakePlayer& player() { return player_; }
  const live::Song* song() const { return song_; }
  void update();  // what LiveModel::onChange does
  // What happens when the version of now of a song is ready.
  void rendered(live::Take take, const std::vector<std::string>& song);

 private:
  // Enter sends, Shift+Enter begins a new line. The window's own keys go on to the window.
  class MessageField final : public juce::TextEditor {
   public:
    bool keyPressed(const juce::KeyPress&) override;
    std::function<void()> onSend;
  };
  using Change = std::function<void(live::Settings&)>;
  // The last version of now that was rendered, and of what.
  struct Rendered {
    live::Take take;
    std::vector<std::string> keys;
    long long pid = 0;
    std::uint64_t revision = 0;
  };
  struct Pending {
    std::string key;
    juce::String text;
    std::vector<NoticeBar::Action> actions;
    std::vector<std::string> song = {};  // about this one only: gone when another is shown
    std::int64_t at = 0;
  };
  // What to hear once the projects of the song have been read.
  struct Later {
    bool now = false;  // its version of now
    std::int64_t at = 0;
  };

  void timerCallback() override;
  void request(const json& what);
  void followSong();
  void choose(const std::vector<std::string>& keys);  // the human wants to see that song
  void hearNewRecordings();
  void showPlayback();
  void showParts();
  void updateNotice();
  void updateSettings();
  void changeSettings(Change change);
  void ask(Pending pending);
  void askAboutSong(Pending pending);
  void askNothing() { ask({}); }
  void fail(const juce::String& text);
  NoticeBar::Action closing();
  NoticeBar::Action closing(const juce::String& text);
  void goOn();
  void showAbout();
  bool say(const juce::String& text, const juce::String& about, bool stop, bool hold);
  void showListenMenu();
  void showOptions();
  void openProject();
  void hear(bool now);  // playSong() or renderNow(), at once or as soon as that can be told
  void playSong();
  void renderNow();
  void startNow(const live::HostSeen& host);
  bool isShown(const std::vector<std::string>& song) const { return song_ != nullptr && snapshot_->view.find(song) == song_; }
  bool isListening() const;       // to the song that is shown, or about to
  // Of a song that is not the one that is shown, else empty: "Samuel", and "Samuel: ".
  juce::String otherTitle(const std::vector<std::string>& song) const;
  juce::String songInFront(const std::vector<std::string>& song) const;
  bool playRendered();  // the version of now of this song, when its file is still there
  // The host whose project is the song, or a good deal of it; nullptr when there is none.
  const live::HostSeen* wholeSongHost() const;
  const live::HostSeen* openableHost() const;
  int noticeWidth() const;
  juce::String nameOf(const live::Take& take) const;
  TakePlayer::Item itemOf(std::vector<live::Take> takes, juce::String label) const;

  MaxDawLookAndFeel look_;
  const Options options_;
  live::Settings settings_;
  std::vector<Change> unsaved_;
  std::vector<std::string> chosen_;  // names of the song that is shown
  std::int64_t chosenAt_ = 0;        // by the human; 0 = it is the one the agents work on
  const live::Song* song_ = nullptr;  // in snapshot_
  std::shared_ptr<const LiveModel::Snapshot> snapshot_;
  std::vector<std::string> songOrder_;  // of the chips: they stay where they are
  std::int64_t heardUpTo_ = 0;
  live::Take offered_;           // the recording that was the last to play by itself
  std::int64_t stoppedAt_ = 0;   // with "Stop and send"
  Pending pending_;
  std::optional<Later> later_;
  std::set<std::string> silenced_;  // messages whose hint was waved away
  int ticks_ = 0;
  std::optional<Rendered> rendered_;
  Rendered rendering_;

  TakePlayer player_;
  NowRenderer renderer_;

  juce::Label title_;
  ChipRow songs_{false};
  FlatButton open_;
  FlatButton more_;
  NowPanel now_;
  juce::Viewport pictureView_;
  LivePicture picture_;
  ChipRow parts_{true};
  LiveFeed feed_;
  NoticeBar notice_;
  juce::Label about_;
  FlatButton aboutClear_;
  MessageField message_;
  FlatButton send_;
  FlatButton stopAndSend_;
  FlatButton listen_;
  FlatButton listenMenu_;
  PlayBar playBar_;
  FlatButton next_;
  SoundButton recordings_;
  juce::Slider volume_;
  juce::TooltipWindow tooltips_{this};
  LiveModel model_;  // last: its thread ends first
};

}  // namespace maxdaw::ui
