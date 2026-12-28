#pragma once

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <juce_gui_basics/juce_gui_basics.h>

#include "core/live/LiveView.h"
#include "ui/live/LiveLook.h"
#include "ui/live/LiveModel.h"
#include "ui/live/SongLines.h"
#include "ui/live/SongWaves.h"
#include "ui/live/TakePlayer.h"

namespace maxdaw::ui {

// What is heard at this moment, on the clock of the song.
struct Playback {
  std::string id;      // of what plays; empty: nothing
  bool placed = false;  // `at` is a place in the song
  double at = 0;        // seconds
  std::map<std::string, float> levels;  // of each line: SongLine::line, or the id of its take
};

// A recording that is being made, on the same clock.
struct Sweep {
  long long pid = 0;
  std::optional<std::vector<std::string>> sounding;  // as in live::Doing
  std::string by;
  live::Take take;  // with a picture of its own that grows; without an id there is none
  double from = 0;  // seconds
  double to = 0;
  double at = 0;
  double shown = 0;  // moves towards `at`

  // Nothing, when it is none, has not begun or nobody knows its project.
  static std::optional<Sweep> of(const live::Doing& doing, const LiveModel::Snapshot& snapshot);
  // Goes on from where the one before has come, when it is the same.
  void follow(const Sweep& before);
  void move() { shown += (at - shown) * 0.25; }
};

// The instruments of the song at a glance, one lane for each, whichever of the agents' hosts works
// on it: its notes, or how it sounds, what the agent has just changed lighting up, and the
// recording that grows while it is made, with the agent's name where it is at work. What is made of
// the song as a whole is not here but in the SongStrip. In front of each lane are its name and the
// buttons that mute it, let it be heard alone among the others, and play it by itself.
//
// Dragging over the lanes selects a stretch to talk about.
class LivePicture final : public juce::Component, public juce::TooltipClient, private juce::Timer {
 public:
  using Lane = SongLine;

  // `waves`: where the pictures of audio come from; nullptr: from nowhere.
  explicit LivePicture(const SongWaves* waves = nullptr);

  void show(const live::Song* song, const LiveModel::Snapshot& snapshot);
  void setPlayback(const Playback& playback);
  void setHearing(const TakePlayer::Hearing& hearing);
  void wavesChanged();
  // How high it wants to be so that every lane can be read.
  int heightNeeded() const;
  // What the human has selected: "Violas, bars 5-8". Empty: nothing.
  juce::String about() const;
  void clearSelection();
  bool isDragging() const { return anchor_.has_value(); }
  const SongLines& song() const { return song_; }
  const std::vector<Lane>& lanes() const { return song_.lines; }
  // The lane where an agent records or writes at this moment (Lane::key); empty: nowhere.
  std::string laneAtWork() const { return hand_ ? hand_->lane : std::string(); }
  // The time that is shown, and where; the same for what is above it.
  look::TimeScale scale() const;
  // Of whose sound it needs a picture, what matters most first.
  std::vector<SongWaves::Wanted> wavesWanted() const;

  juce::Rectangle<int> boundsOf(int lane) const;
  juce::Rectangle<int> muteOf(int lane) const;
  juce::Rectangle<int> soloOf(int lane) const;
  juce::Rectangle<int> playOf(int lane) const;  // empty: there is nothing to hear

  std::function<void()> onSelection;
  std::function<void(const std::string& line)> onPlay;
  std::function<void(const std::string& line)> onMute;
  std::function<void(const std::string& line)> onSolo;

  juce::String getTooltip() override;
  void paint(juce::Graphics&) override;
  void paintOverChildren(juce::Graphics&) override;
  void resized() override;
  void mouseDown(const juce::MouseEvent&) override;
  void mouseDrag(const juce::MouseEvent&) override;
  void mouseUp(const juce::MouseEvent&) override;
  void mouseMove(const juce::MouseEvent&) override;

 private:
  // The part that changes seldom, kept as an image.
  class Notes final : public juce::Component {
   public:
    explicit Notes(LivePicture& owner) : owner_(owner) { setInterceptsMouseClicks(false, false); }
    void paint(juce::Graphics&) override;

   private:
    LivePicture& owner_;
  };
  // Lanes come and go while the human points at some, and their tempo changes: the bars they
  // meant stay the same.
  struct Selection {
    std::vector<std::string> lanes;  // Lane::key
    std::string of;                  // the one where it began, whose beats these are
    std::shared_ptr<const Project> project;  // that lane's
    double from = 0;                 // the same as `to`: all of the lanes
    double to = 0;
  };
  struct Glow {
    long long pid = 0;
    std::vector<std::string> tracks;
    std::vector<std::string> clips;
    std::int64_t at = 0;
    std::string by;
  };
  // Where the agent is at work: it goes from one place to the next.
  struct Hand {
    std::string lane;  // Lane::key
    juce::Point<float> at;
    juce::Point<float> to;
    juce::String by;
    juce::Colour colour;
  };

  void timerCallback() override;
  void layOut();
  int laneAt(int y) const;
  int laneOf(const std::string& key) const;  // -1: it is gone
  // The bar lines around a moment, in beats of the lane's own project.
  juce::Range<double> barAround(int lane, double seconds) const;
  // Finds in `lanes`, which are to be shown now, what `selection` had among those before.
  void carryOver(Selection& selection, const std::vector<Lane>& lanes) const;
  void select(juce::Point<int> to);
  bool isSwept(const Lane& lane, const Sweep& sweep) const;
  bool isAudible(const Lane& lane) const;
  bool isMuted(const Lane& lane) const { return hearing_.muted.count(lane.line) != 0; }
  bool isAlone(const Lane& lane) const { return hearing_.soloed.count(lane.line) != 0; }
  void placeHand();
  bool isMoving() const;
  void paintLane(juce::Graphics&, int index) const;
  void paintNames(juce::Graphics&, const Lane& lane, int index) const;
  void paintNotes(juce::Graphics&, const Lane& lane, const Clip& clip, juce::Rectangle<float> box, juce::Colour ink) const;
  // `from`: seconds into the file, where `box` begins. False: there is no picture of it yet.
  bool paintWave(juce::Graphics&, const std::string& wave, juce::Rectangle<float> box, double from, double seconds, juce::Colour ink, float loudest) const;

  const SongWaves* const waves_;
  Notes notes_{*this};
  SongLines song_;
  std::vector<juce::Rectangle<int>> places_;  // of the lanes
  std::vector<std::pair<int, juce::String>> families_;  // the captions between them: y
  std::map<std::string, live::Take> takes_;  // that lanes without a track show
  std::vector<Glow> glows_;
  std::vector<Sweep> sweeps_;  // of single instruments
  std::set<std::string> mixing_;  // agents who are at work on the song itself, in the SongStrip
  std::optional<Hand> hand_;
  Playback playback_;
  TakePlayer::Hearing hearing_;
  double length_ = 0;  // seconds
  std::string shown_;  // what notes_ has painted
  std::optional<Selection> selection_;
  std::optional<Selection> anchor_;  // where the mouse went down: one lane
  juce::Point<int> pressed_;
};

}  // namespace maxdaw::ui
