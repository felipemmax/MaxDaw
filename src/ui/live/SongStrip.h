#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>

#include <juce_gui_basics/juce_gui_basics.h>

#include "core/live/LiveView.h"
#include "ui/live/LiveLook.h"
#include "ui/live/LivePicture.h"
#include "ui/live/SongLines.h"
#include "ui/live/SongWaves.h"

namespace maxdaw::ui {

// The song itself, above its instruments and on the same time: the button that plays it, how its
// newest mix sounds from beginning to end (or, before there is one, all its instruments in one),
// and the ruler. A mix that is being made grows over it. A click goes to that place, and plays
// from there.
class SongStrip final : public juce::Component, public juce::TooltipClient, private juce::Timer {
 public:
  explicit SongStrip(const SongWaves* waves = nullptr);

  // `detail`: what one hears, "mix of 14:32". `mix`: whose picture it is.
  void show(const SongLines& song, look::TimeScale scale, const std::optional<live::Take>& mix, const juce::String& detail);
  // The mix, or some bars of it, that an agent makes at this moment.
  void setMaking(std::optional<Sweep> making);
  // `plays`: the song itself. `all`: no instrument is muted or alone.
  void setPlayback(const Playback& playback, bool plays, bool all, float level);
  void wavesChanged();
  const juce::String& detail() const { return detail_; }

  static constexpr int kRuler = 20;
  static constexpr int kHeight = kRuler + 62;
  static constexpr int kLeastHeight = kRuler + 40;
  juce::Rectangle<int> playButton() const;
  juce::Rectangle<int> allButton() const;  // empty while all are heard

  std::function<void()> onPlay;
  std::function<void()> onAll;
  std::function<void(double seconds)> onSeek;

  juce::String getTooltip() override;
  void paint(juce::Graphics&) override;
  void paintOverChildren(juce::Graphics&) override;
  void resized() override;
  void mouseDown(const juce::MouseEvent&) override;
  void mouseDrag(const juce::MouseEvent&) override;
  void mouseMove(const juce::MouseEvent&) override;

 private:
  class Sound final : public juce::Component {
   public:
    explicit Sound(SongStrip& owner) : owner_(owner) { setInterceptsMouseClicks(false, false); }
    void paint(juce::Graphics&) override;

   private:
    SongStrip& owner_;
  };
  void timerCallback() override;
  juce::Rectangle<int> soundArea() const;
  // nullptr: there is no picture of it yet.
  std::shared_ptr<const SongWaves::Wave> waveOf(const live::Take& take) const;
  void paintRuler(juce::Graphics&) const;
  bool paintMix(juce::Graphics&) const;
  void paintBars(juce::Graphics&, const SongWaves::Wave& wave, double startSec, float left, float right) const;
  void paintMaking(juce::Graphics&) const;
  void paintPlayhead(juce::Graphics&) const;
  void paintLines(juce::Graphics&) const;
  void seekTo(int x);

  const SongWaves* const waves_;
  Sound sound_{*this};
  SongLines song_;
  look::TimeScale scale_;
  std::optional<live::Take> mix_;
  std::optional<Sweep> making_;
  juce::String detail_;
  std::string shown_;
  Playback playback_;
  bool plays_ = false;
  bool all_ = true;
  float level_ = 0;
};

}  // namespace maxdaw::ui
