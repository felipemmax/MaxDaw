#pragma once

#include <condition_variable>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <juce_events/juce_events.h>

#include "core/live/LiveView.h"

namespace maxdaw::ui {

// How loud audio files are from moment to moment, for pictures of them, also of a recording while it
// is being made. A thread of its own looks at a little of each file: the computer is busy with
// the agents' instruments.
class SongWaves final : private juce::AsyncUpdater {
 public:
  struct Wave {
    double seconds = 0;
    double perSecond = 1;      // peaks
    std::vector<float> peaks;  // linear
    float highest = 0;
    bool complete = false;
  };
  struct Wanted {
    std::string id;
    std::filesystem::path file;
    bool growing = false;  // it is still being made (GrowingFile)
    bool operator==(const Wanted&) const = default;
  };

  static Wanted of(const live::Take& take);
  static Wanted of(const std::filesystem::path& file);

  SongWaves();
  ~SongWaves() override;
  SongWaves(const SongWaves&) = delete;
  SongWaves& operator=(const SongWaves&) = delete;

  // Message thread, both. Of these and no others; the first ones first.
  void want(std::vector<Wanted> files);
  // nullptr: not looked at yet, or it cannot be read.
  std::shared_ptr<const Wave> find(const std::string& id) const;
  std::function<void()> onChange;

 private:
  void handleAsyncUpdate() override;
  void loop();
  bool isWanted(const std::string& id) const;
  void keep(const std::string& id, std::shared_ptr<const Wave> wave);

  mutable std::mutex mutex_;
  std::condition_variable wake_;
  bool ending_ = false;
  bool changed_ = false;
  std::vector<Wanted> wanted_;
  std::map<std::string, std::shared_ptr<const Wave>> waves_;  // nullptr: it cannot be read
  std::thread thread_;
};

}  // namespace maxdaw::ui
