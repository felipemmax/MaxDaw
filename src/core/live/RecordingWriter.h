#pragma once

#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "core/commands/services/RenderService.h"
#include "core/live/LiveFolder.h"

namespace maxdaw::live {

// Keeps a copy of what a host exports in the live folder while the window runs, so that the
// human can listen to it: agents use one file for take after take, and delete it. The copy is
// a 32-bit float WAV of the mix before `normalize`, next to it a .json that says what it is.
// It never delays or fails the export: the rendering thread only hands its blocks over, and
// after a write error the copy is given up.
class RecordingWriter final : public RenderMonitor {
 public:
  RecordingWriter();
  ~RecordingWriter() override;  // the export must have ended
  RecordingWriter(const RecordingWriter&) = delete;
  RecordingWriter& operator=(const RecordingWriter&) = delete;

  void recordingBegins(const Recording& recording) override;
  void recordingAudio(const float* left, const float* right, int numSamples) override;
  void recordingEnds(const std::string& file) override;

  // The export that is being made, for whoever wants to hear it meanwhile.
  struct Running {
    std::string id;  // of the copy: <id>.part while it grows, <id>.wav afterwards. Empty: there is none (yet)
    std::string what;
    bool mix = false;
    bool alone = false;
    bool ofSong = false;  // it is the song that is being mixed, all of it or some bars
    std::vector<std::string> sounding;  // names of tracks
    double startSec = 0;
    double seconds = 0;
  };
  std::optional<Running> running() const;

  // Returns when what has ended so far is written.
  void flush();
  // What the last export to this file was, whether or not there is a copy of it.
  struct About {
    std::string file;
    std::string what;    // "Violas"
    bool mix = false;    // the whole song
    bool alone = false;  // one instrument
    bool silent = true;  // nothing sounds in it
  };
  std::optional<About> lastTo(const std::string& file) const;

 private:
  struct Job {
    enum class Kind { Begin, Audio, End } kind = Kind::Audio;
    Recording recording;
    std::vector<float> samples;  // interleaved
    std::string file;
    std::string id;
  };
  void push(Job job);
  void run();
  void write(const Job& job);
  void giveUp();

  bool active_ = false;  // rendering thread
  About about_;          // the same
  mutable std::mutex mutex_;
  std::condition_variable wake_;
  std::vector<About> past_;  // the last ones, the newest at the end
  std::optional<Running> running_;
  std::string begun_;  // the last copy that has some sound in its file
  std::vector<Job> queue_;
  bool busy_ = false;
  bool ending_ = false;

  // Writer thread.
  Recording recording_;
  std::string id_;
  std::filesystem::path part_;
  std::ofstream out_;
  std::uint64_t frames_ = 0;
  std::uint64_t firstSound_ = 0;
  std::uint64_t lastSound_ = 0;
  float peak_ = 0;
  std::thread thread_;
};

// A WAV header for 32-bit float stereo, for `frames` of audio (at most 4 GB are named).
std::vector<char> floatWavHeader(double sampleRate, std::uint64_t frames);

}  // namespace maxdaw::live
