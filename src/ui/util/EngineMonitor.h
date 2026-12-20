#pragma once

#include <map>
#include <string>

#include <juce_gui_basics/juce_gui_basics.h>

#include "ui/MainWindow.h"
#include "ui/util/UiState.h"

namespace maxdaw::ui {

// The one place that polls the engine at UI rate (~30 Hz): playhead position,
// play/record state and meter levels. TransportService::meterLevels returns "the
// peak since the previous call", so exactly one poller may exist; everything that
// shows a meter or a playhead listens here instead of polling by itself.
//
// Every engine service may be missing (nullptr) or throw: the monitor then reports
// a stopped transport at the UI's own cursor and silent meters.
class EngineMonitor final : private juce::Timer, private TransportService::Listener {
 public:
  struct Levels {
    float left = static_cast<float>(-150.0);
    float right = static_cast<float>(-150.0);
  };

  struct Listener {
    virtual ~Listener() = default;
    // Position advanced or jumped.
    virtual void positionChanged(double /*beat*/) {}
    // Play / record state changed.
    virtual void transportStateChanged() {}
    // New meter values are available through levels().
    virtual void metersUpdated() {}
  };

  EngineMonitor(const UiContext& context, UiState& state);
  ~EngineMonitor() override;

  bool hasTransport() const { return context_.engine.transport() != nullptr; }
  bool isPlaying() const { return playing_; }
  bool isRecording() const { return recording_; }
  double positionBeats() const { return position_; }
  // Peak levels in dB for a track id or "master"; silence when unknown.
  Levels levels(const std::string& id) const;
  // Re-reads the transport immediately (after a command that moved it).
  void refreshNow();

  void addListener(Listener* listener) { listeners_.add(listener); }
  void removeListener(Listener* listener) { listeners_.remove(listener); }

 private:
  void timerCallback() override;
  void transportChanged() override;
  void pollTransport();
  void pollMeters();

  UiContext context_;
  UiState& state_;
  TransportService* attached_ = nullptr;
  bool playing_ = false;
  bool recording_ = false;
  double position_ = 0;
  static constexpr int kIdleTicksBeforeSleep = 120;
  int idleTicks_ = kIdleTicksBeforeSleep + 1;
  std::map<std::string, Levels> levels_;
  juce::ListenerList<Listener> listeners_;
};

}  // namespace maxdaw::ui
