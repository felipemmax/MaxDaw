#pragma once

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include <juce_core/juce_core.h>

#include "core/live/LiveView.h"

namespace maxdaw::ui {

// Makes the song as it is at this moment audible without the agent's MaxDaw playing a note:
// that one writes down a copy of its project (project.snapshot, a moment's work), and a
// MaxDaw of our own, with little priority and gone afterwards, renders the copy to a file.
class NowRenderer {
 public:
  struct Status {
    bool running = false;
    juce::String text;     // "Rendering"
    double fraction = -1;  // negative: unknown
    juce::String error;    // why there is nothing to listen to
    std::optional<live::Take> take;  // done
    std::map<std::string, live::Take> tracks;  // of it, by the id of the track
  };

  // `program`: what to start as that MaxDaw; it is given `--headless --instance ... --project ...`.
  explicit NowRenderer(juce::File program);
  ~NowRenderer();
  NowRenderer(const NowRenderer&) = delete;
  NowRenderer& operator=(const NowRenderer&) = delete;

  // Not while it is at work. `tracks`: also each of them by itself, to be muted and heard alone.
  void start(const live::HostSeen& host, const juce::String& title, bool tracks);
  void cancel();
  Status status() const;
  // And has not been cancelled: then another can be started, however long this one takes to end.
  bool isAtWork() const { return status().running && !cancelled(); }
  // The status is seen: neither the error nor the take is reported again.
  void taken();

  // It has instruments or effects of other makers, which take their time and memory.
  static bool usesPlugins(const Project& project);
  // Why this computer cannot load the agent's instruments a second time just now; empty: it can.
  static juce::String memoryProblem(const live::HostSeen& host, const Project& project);
  // Whether there is the room to have each track in a file of its own.
  static bool canHaveTracks(const live::HostSeen& host, const Project& project);
  // Copies and files of earlier times. When the window comes up, and when it closes.
  static void removeOld();

 private:
  struct Child;
  void run(live::HostSeen host, juce::String title, bool tracks);
  void say(const juce::String& text, double fraction = -1);
  bool cancelled() const { return cancelled_.load(); }

  const juce::File program_;
  mutable std::mutex mutex_;
  Status status_;
  std::unique_ptr<Child> child_;  // under mutex_
  std::atomic<bool> cancelled_{false};
  std::thread thread_;
};

}  // namespace maxdaw::ui
