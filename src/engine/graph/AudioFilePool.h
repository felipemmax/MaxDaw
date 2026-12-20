#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <juce_audio_formats/juce_audio_formats.h>

namespace maxdaw {

// One audio file on disk, read in chunks that stay cached while the source lives.
//
// The audio thread only ever calls read() and hint(): read() copies what is cached
// and returns silence for chunks that are not there yet; hint() tells the pool's
// loader thread where the playhead is so it reads ahead. Everything else may block
// and belongs to the message thread, the loader thread or an offline render.
class AudioFileSource {
 public:
  static constexpr int kChunkFrames = 1 << 15;
  // How far ahead of the hinted frame the loader keeps chunks ready.
  static constexpr int kReadAheadChunks = 6;

  AudioFileSource(std::unique_ptr<juce::AudioFormatReader> reader, std::filesystem::path path);
  ~AudioFileSource();
  AudioFileSource(const AudioFileSource&) = delete;
  AudioFileSource& operator=(const AudioFileSource&) = delete;

  double sampleRate() const { return sampleRate_; }
  std::int64_t lengthFrames() const { return length_; }
  int numChannels() const { return channels_; }
  const std::filesystem::path& path() const { return path_; }

  // Copies frames [start, start + count) to left/right (a mono file goes to both).
  // Frames outside the file, and frames of chunks not loaded yet, are zero; returns
  // false when a chunk was missing. Lock-free and allocation-free.
  bool read(std::int64_t start, int count, float* left, float* right) const noexcept;

  // Realtime read-ahead request: the loader thread loads the chunks from `frame` on.
  void hint(std::int64_t frame) const noexcept { wanted_.store(frame, std::memory_order_relaxed); }

  // Loads the chunks covering [start, start + count) on the calling thread.
  void load(std::int64_t start, std::int64_t count) const;
  // Loader thread: serves the last hint. Returns true when it loaded something.
  bool serveHint() const;

 private:
  void loadChunk(std::int64_t index) const;

  std::filesystem::path path_;
  double sampleRate_ = 48000;
  std::int64_t length_ = 0;
  int channels_ = 1;
  std::int64_t chunkCount_ = 0;
  mutable std::mutex readerMutex_;
  std::unique_ptr<juce::AudioFormatReader> reader_;
  // chunk -> planar stereo block (left then right, kChunkFrames each); nullptr = not loaded.
  std::unique_ptr<std::atomic<float*>[]> chunks_;
  mutable std::atomic<std::int64_t> wanted_{-1};
};

// Opens audio files once and shares them between playback graphs; runs the loader
// thread that serves read-ahead hints. open() is message-thread (or render-thread)
// only; it is serialised internally.
class AudioFilePool : private juce::Thread {
 public:
  AudioFilePool();
  ~AudioFilePool() override;

  // nullptr with `error` set when the file is missing or not a readable audio file.
  std::shared_ptr<AudioFileSource> open(const std::filesystem::path& file, std::string& error);

  // {"sampleRate", "frames", "channels", "seconds"} of a file without keeping it open.
  struct Info {
    double sampleRate = 0;
    std::int64_t frames = 0;
    int channels = 0;
    double seconds() const { return sampleRate > 0 ? static_cast<double>(frames) / sampleRate : 0.0; }
  };
  bool probe(const std::filesystem::path& file, Info& info, std::string& error);

  juce::AudioFormatManager& formats() { return formats_; }

 private:
  void run() override;

  struct Entry {
    std::weak_ptr<AudioFileSource> source;
    std::filesystem::file_time_type modified;
    std::uintmax_t size = 0;
  };

  juce::AudioFormatManager formats_;
  std::mutex mutex_;
  std::map<std::filesystem::path, Entry> entries_;
};

}  // namespace maxdaw
