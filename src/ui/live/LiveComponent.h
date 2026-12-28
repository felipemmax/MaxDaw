#pragma once

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <juce_gui_basics/juce_gui_basics.h>

#include "ui/live/LiveFeed.h"
#include "ui/live/LiveLook.h"
#include "ui/live/LiveModel.h"
#include "ui/live/LivePicture.h"
#include "ui/live/LiveThought.h"
#include "ui/live/LiveWidgets.h"
#include "ui/live/NowRenderer.h"
#include "ui/live/SongStrip.h"
#include "ui/live/SongWaves.h"
#include "ui/live/TakePlayer.h"
#include "ui/util/Widgets.h"

namespace maxdaw::ui {

// The content of the live window: the human follows the agents at work, listens to what they
// have made so far and talks to them, and none of it costs an agent anything. All it knows
// comes from the live folder (core/live), all it tells an agent goes there.
//
// The song and its instruments are on one side, whichever hosts they are made in; the agent, what it
// thinks and what one tells it, on the other.
class LiveComponent final : public juce::Component, private juce::Timer {
 public:
  struct Options {
    juce::File program;  // that renders the version of now (NowRenderer)
    // The icon with which the human opens the window, and what it starts. Empty: none is offered.
    std::filesystem::path shortcut = {};
    std::filesystem::path opener = {};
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
  void listenToLine(const std::string& line);  // an instrument by itself, or stop it
  void listenToNow();                       // a copy of the open project, rendered
  void listenFrom(double seconds);          // the song, from there
  void mute(const std::string& line);       // or hear it again: SongLine::line
  void hearAlone(const std::string& line);  // among the lines of the song, or with the others again
  void hearAll();
  void setRecordingsHeard(bool heard);      // "Live": while they are made
  void setWithSong(bool with);              // and the rest of the song with them
  void send(bool stop);                     // without words: stop, and wait for me
  void setShortcut(bool there);             // an icon on the desktop that opens the window

  // For tests.
  juce::TextEditor& messageField() { return message_; }
  const LiveFeed& feed() const { return feed_; }
  LivePicture& picture() { return picture_; }
  SongStrip& strip() { return strip_; }
  const LiveThought& thought() const { return thought_; }
  TakePlayer::Hearing hearing() const;
  NoticeBar& notice() { return notice_; }
  TakePlayer& player() { return player_; }
  const live::Song* song() const { return song_; }
  const live::Settings& settings() const { return settings_; }
  void update();  // what LiveModel::onChange does
  // The last version of now that was rendered, and of what.
  struct Rendered {
    live::Take take;
    std::vector<std::string> keys;
    long long pid = 0;
    std::uint64_t revision = 0;
    std::map<std::string, live::Take> tracks = {};  // of it, by themselves
    std::filesystem::path directory = {};           // of the project
    int number = 0;                                 // HostSeen::number
    std::map<std::string, std::string> names = {};  // of its tracks
  };
  void rendered(Rendered ready);  // what happens then
  // Some instrument has no recording of its own: the version of now is rendered with each by itself.
  bool lacksInstruments() const;

 private:
  // Enter sends, Shift+Enter begins a new line. The window's own keys go on to the window.
  class MessageField final : public juce::TextEditor {
   public:
    bool keyPressed(const juce::KeyPress&) override;
    std::function<void()> onSend;
  };
  using Change = std::function<void(live::Settings&)>;
  struct Pending {
    std::string key;
    juce::String text;
    std::vector<NoticeBar::Action> actions;
    std::vector<std::string> song = {};  // about this one only: gone when another is shown
    std::int64_t at = 0;
  };
  // What somebody wants to hear of the song.
  struct Wish {
    bool now = false;  // its version of now
    std::vector<std::string> only = {};  // names of instruments, as an agent says them
    std::vector<std::string> without = {};
    std::int64_t at = 0;  // since when it waits for the projects of the song to be read
  };
  // The song that was played last, as the player has it. Without an id something else was.
  struct Played {
    std::string id;
    std::optional<live::Take> mix;
    std::set<std::string> lines;
    std::map<std::string, std::string> with;  // SongLines::Voices
    bool chosen = false;  // some recordings: only what is in `with` can be muted, whatever else there is
  };
  // A recording that was offered while it was made.
  struct Followed {
    live::Doing doing;
    std::vector<std::string> song;
  };

  void timerCallback() override;
  void request(const json& what);
  void followSong();
  void choose(const std::vector<std::string>& keys);  // the human wants to see that song
  void hearNewRecordings();
  void followWork();
  void showPlayback();
  void showSong();
  // The song as an agent mixes it at this moment.
  std::optional<Sweep> mixInWork() const;
  void setHearing(TakePlayer::Hearing hearing);
  void keepHearing(TakePlayer::Hearing hearing);
  void toggle(std::set<std::string> TakePlayer::Hearing::*which, const std::string& line);
  // The lines that are heard together with this one, itself among them; empty: it is only in the mix.
  static std::set<std::string> heardWith(const std::string& line, const SongLines::Voices& voices);
  // "Cordas", when one recording has that and other lines.
  juce::String nameWith(const SongLine& line, const SongLines::Voices& voices) const;
  void sayNotAlone(const std::string& line);
  void sayUnknown(const juce::StringArray& names);
  void offerLive(const live::Doing& doing);
  TakePlayer::Item liveItem(const live::Doing& doing);  // and what of the song plays along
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
  void hear(Wish wish);  // at once, or as soon as it can be told what there is
  void begin(const Wish& wish);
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
  // The song: `mix`, with the lines that take its place when one is muted, or the lines alone.
  void playSongOf(std::optional<live::Take> mix, juce::String label);
  TakePlayer::Item partsOf(std::vector<live::Take> parts) const;
  void hearSong();  // from its beginning
  void playParts(TakePlayer::Item parts);  // of partsOf()
  // Leaves of what is muted and heard alone only what can be in that, and says what got lost.
  std::string fitHearing(const SongLines::Voices& own);
  void playItem(TakePlayer::Item song);  // the song, from where it was asked for
  void playOther(TakePlayer::Item item);  // a recording by itself, or another song
  bool isSong(const TakePlayer::State& state) const;  // what plays is the one that is shown, not a recording of it
  std::optional<live::Take> newestMix() const;  // of the song that is shown, the version of now too
  std::optional<live::Take> shownMix() const;   // the one that plays, else the newest
  // The lines as they are in that mix, or as they were recorded; and those of what plays, or would.
  SongLines::Voices voicesOf(const std::optional<live::Take>& mix) const;
  SongLines::Rendered tracksOf(const Rendered& version) const;
  SongLines::Voices voices() const;
  juce::String heardNow() const;  // "Mix of 14:32", "only Violas"

  look::LiveLookAndFeel look_;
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
  std::map<std::string, Followed> followed_;  // by the ids of the recordings
  // Of each song, by its names, what is muted in it and what is heard alone.
  std::vector<std::pair<std::vector<std::string>, TakePlayer::Hearing>> hearings_;
  // Of the recordings that were offered while they were made: which lines they are of. None: of the
  // whole song.
  std::map<std::string, std::set<std::string>> liveLines_;
  Played played_;
  std::string stripShows_;       // the song that plays, as the strip was told last
  double startAt_ = 0;           // of the song, the next time it plays
  std::int64_t stoppedAt_ = 0;   // with "Stop and send"
  Pending pending_;
  std::optional<Wish> later_;
  std::set<std::string> silenced_;  // messages whose hint was waved away
  int ticks_ = 0;
  std::optional<Rendered> rendered_;
  Rendered rendering_;

  TakePlayer player_;
  NowRenderer renderer_;
  SongWaves waves_;

  juce::Label title_;
  juce::Label state_;
  ChipRow songs_;
  FlatButton open_;
  FlatButton more_;
  LiveThought thought_;
  SongStrip strip_{&waves_};
  juce::Viewport pictureView_;
  std::string followedLane_;  // LivePicture::laneAtWork() that was scrolled to
  juce::Rectangle<int> sizeThen_;
  LivePicture picture_{&waves_};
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
  LampButton live_;
  LampButton withSong_;
  juce::Slider volume_;
  juce::TooltipWindow tooltips_{this};
  juce::Rectangle<int> songCard_;
  juce::Rectangle<int> feedCard_;
  juce::Rectangle<int> soundCard_;
  LiveModel model_;  // last: its thread ends first
};

}  // namespace maxdaw::ui
