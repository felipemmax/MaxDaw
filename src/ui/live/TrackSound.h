#pragma once

#include <filesystem>
#include <memory>
#include <vector>

#include <juce_audio_basics/juce_audio_basics.h>

#include "core/live/LiveView.h"
#include "core/model/Project.h"

namespace maxdaw::ui {

// A track that is made of audio, as its project has it: which file is heard when, how loud, its
// fades, the fader and the place between left and right. Not its effects: those would have to be
// loaded. So every instrument of a mix can be heard by itself at once, also when the host that has
// mixed it is long gone, and it takes no memory.
struct TrackSound {
  struct Piece {
    std::filesystem::path file;
    double at = 0;      // seconds from the beginning of the song
    double offset = 0;  // seconds into the file
    double length = 0;
    float gain = 1;
    double fadeIn = 0;
    double fadeOut = 0;
  };
  struct Point {
    double at = 0;
    double value = 0;
  };
  // Where something is heard in it, and how loud the loudest of it is.
  struct Extent {
    double from = 0;
    double to = 0;
    float peak = 0;
  };

  std::vector<Piece> pieces;
  double volumeDb = 0;
  double pan = 0;
  std::vector<Point> volumes;  // of the automation: dB
  std::vector<Point> pans;
  double seconds = 0;  // where the last piece ends

  // nullptr when the track has no audio, or a file of it is not there.
  static std::shared_ptr<const TrackSound> of(const Project& project, const Track& track, const live::HostSeen& host);

  static constexpr double kRate = 48000;
  // On the song's clock, at kRate. nullptr when no file can be read.
  std::unique_ptr<juce::PositionableAudioSource> open() const;
  // By a look at one moment in eight.
  Extent measure() const;
  void gainsAt(double seconds, float& left, float& right) const;
};

}  // namespace maxdaw::ui
