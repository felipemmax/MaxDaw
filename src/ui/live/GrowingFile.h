#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>

#include <juce_audio_basics/juce_audio_basics.h>

namespace maxdaw::ui {

// The copy of a recording while a host is still making it (core/live/RecordingWriter.h): 32-bit
// float stereo behind a header that names no length before the end. It can be renamed and deleted
// while it is open here, so its host never notices that somebody listens.
class GrowingFile final : public juce::PositionableAudioSource {
 public:
  // `part`: "<id>.part"; when that is over already, "<id>.wav" beside it. nullptr: neither is there.
  static std::unique_ptr<GrowingFile> open(const std::filesystem::path& part);
  ~GrowingFile() override;

  double sampleRate() const { return sampleRate_; }
  // How much there is, as of the last look(); complete: it will not become more.
  std::int64_t frames() const { return frames_; }
  bool isComplete() const { return complete_; }
  void look();
  // The highest level between two frames, both of which are there.
  float peak(std::int64_t from, std::int64_t to);

  void prepareToPlay(int, double) override {}
  void releaseResources() override {}
  void getNextAudioBlock(const juce::AudioSourceChannelInfo& info) override;  // silence where there is nothing yet
  void setNextReadPosition(juce::int64 position) override { position_ = position; }
  juce::int64 getNextReadPosition() const override { return position_; }
  juce::int64 getTotalLength() const override { return frames_; }
  bool isLooping() const override { return false; }

 private:
  struct Handle;
  GrowingFile(std::filesystem::path path, std::unique_ptr<Handle> handle);
  int read(std::int64_t frame, int count);  // into block_; how many there were

  const std::filesystem::path path_;
  std::unique_ptr<Handle> handle_;
  juce::HeapBlock<float> block_;
  double sampleRate_ = 0;
  std::int64_t frames_ = 0;
  std::int64_t position_ = 0;
  bool complete_ = false;
  juce::uint32 grewAt_ = 0;
};

}  // namespace maxdaw::ui
