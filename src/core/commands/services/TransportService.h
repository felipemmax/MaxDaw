#pragma once

#include "core/Json.h"

namespace maxdaw {

// Playback position, state and metering: everything the transport bar and the mixer
// need without including engine headers.
//
// Loop on/off, the loop region and the tempo are PROJECT state (Project::loop,
// Project::tempo), changed through commands like everything else; the transport reads
// them from the project and has no setters of its own for them.
class TransportService {
 public:
  // Told on the message thread when play/stop/record state changes or the position
  // jumps (locate, loop wrap). NOT called for the position advancing during playback:
  // poll positionBeats() from a UI timer for the playhead.
  struct Listener {
    virtual ~Listener() = default;
    virtual void transportChanged() = 0;
  };

  virtual ~TransportService() = default;
  virtual bool isPlaying() const = 0;
  virtual bool isRecording() const = 0;
  virtual double positionBeats() const = 0;
  virtual void setPositionBeats(double beat) = 0;
  virtual void play() = 0;
  // Starts playback with recording into the armed tracks.
  virtual void record() = 0;
  // Stops playback; a recording in progress is committed as new clips (one undo step).
  virtual void stop() = 0;

  virtual void addListener(Listener* listener) = 0;
  virtual void removeListener(Listener* listener) = 0;

  // Current output levels for meters, cheap enough to poll at UI rate:
  //   {"master": {"peakDb": [L, R], "rmsDb": [L, R]}, "tracks": {"t1": {...}, ...}}
  // Peaks are the maximum since the previous call (so no peak is missed between
  // polls); silence is -150. Empty object when nothing is running.
  virtual json meterLevels() = 0;
};

}  // namespace maxdaw
