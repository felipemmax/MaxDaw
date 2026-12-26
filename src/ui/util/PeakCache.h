#pragma once

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_gui_basics/juce_gui_basics.h>

namespace maxdaw::ui {

// Waveform overviews of audio files, computed once on a background thread and kept
// for the life of the window. get() never blocks: it returns nullptr while a file is
// still being read and calls onReady (message thread) when something new arrived.
class PeakCache {
 public:
  struct Peaks {
    double sampleRate = 0;
    double lengthSec = 0;
    int samplesPerPeak = 0;
    std::vector<float> minimum;  // one value per bucket, channels mixed
    std::vector<float> maximum;
    bool failed = false;  // unreadable file: draw a placeholder, do not retry
  };

  PeakCache();
  ~PeakCache();

  std::shared_ptr<const Peaks> get(const juce::File& file);
  // Files that could not be read are tried again: their drive may be back, or they were
  // moved to where they are looked for.
  void retryFailed();

  std::function<void()> onReady;

 private:
  static std::shared_ptr<const Peaks> compute(const juce::File& file);

  juce::ThreadPool pool_{1};
  std::mutex mutex_;
  std::map<juce::String, std::shared_ptr<const Peaks>> ready_;
  std::map<juce::String, bool> pending_;
  std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);
};

}  // namespace maxdaw::ui
