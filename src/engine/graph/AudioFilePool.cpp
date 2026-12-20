#include "engine/graph/AudioFilePool.h"

#include <algorithm>
#include <cstring>

#include "core/util/Files.h"

namespace maxdaw {

namespace {

juce::File toJuceFile(const std::filesystem::path& path) {
  return juce::File(juce::String::fromUTF8(files::toUtf8(std::filesystem::absolute(path)).c_str()));
}

}  // namespace

AudioFileSource::AudioFileSource(std::unique_ptr<juce::AudioFormatReader> reader, std::filesystem::path path)
    : path_(std::move(path)), reader_(std::move(reader)) {
  sampleRate_ = reader_->sampleRate;
  length_ = static_cast<std::int64_t>(reader_->lengthInSamples);
  channels_ = std::clamp(static_cast<int>(reader_->numChannels), 1, 2);
  chunkCount_ = (length_ + kChunkFrames - 1) / kChunkFrames;
  chunks_ = std::make_unique<std::atomic<float*>[]>(static_cast<std::size_t>(std::max<std::int64_t>(chunkCount_, 1)));
  for (std::int64_t i = 0; i < chunkCount_; ++i) chunks_[static_cast<std::size_t>(i)].store(nullptr);
}

AudioFileSource::~AudioFileSource() {
  for (std::int64_t i = 0; i < chunkCount_; ++i) delete[] chunks_[static_cast<std::size_t>(i)].load();
}

bool AudioFileSource::read(std::int64_t start, int count, float* left, float* right) const noexcept {
  bool complete = true;
  int done = 0;
  while (done < count) {
    const std::int64_t frame = start + done;
    if (frame < 0) {
      const int n = static_cast<int>(std::min<std::int64_t>(count - done, -frame));
      std::memset(left + done, 0, sizeof(float) * static_cast<std::size_t>(n));
      std::memset(right + done, 0, sizeof(float) * static_cast<std::size_t>(n));
      done += n;
      continue;
    }
    if (frame >= length_) {
      const auto n = static_cast<std::size_t>(count - done);
      std::memset(left + done, 0, sizeof(float) * n);
      std::memset(right + done, 0, sizeof(float) * n);
      break;
    }
    const std::int64_t chunk = frame / kChunkFrames;
    const int inChunk = static_cast<int>(frame - chunk * kChunkFrames);
    const int n = static_cast<int>(
        std::min<std::int64_t>({static_cast<std::int64_t>(count - done), kChunkFrames - inChunk, length_ - frame}));
    const float* data = chunks_[static_cast<std::size_t>(chunk)].load(std::memory_order_acquire);
    const auto bytes = sizeof(float) * static_cast<std::size_t>(n);
    if (data == nullptr) {
      std::memset(left + done, 0, bytes);
      std::memset(right + done, 0, bytes);
      complete = false;
    } else {
      std::memcpy(left + done, data + inChunk, bytes);
      std::memcpy(right + done, data + kChunkFrames + inChunk, bytes);
    }
    done += n;
  }
  return complete;
}

void AudioFileSource::loadChunk(std::int64_t index) const {
  if (index < 0 || index >= chunkCount_) return;
  auto& slot = chunks_[static_cast<std::size_t>(index)];
  if (slot.load(std::memory_order_acquire) != nullptr) return;

  const std::lock_guard<std::mutex> lock(readerMutex_);
  if (slot.load(std::memory_order_acquire) != nullptr) return;
  auto block = std::make_unique<float[]>(static_cast<std::size_t>(kChunkFrames) * 2);
  std::fill_n(block.get(), static_cast<std::size_t>(kChunkFrames) * 2, 0.0f);
  const std::int64_t first = index * kChunkFrames;
  const int frames = static_cast<int>(std::min<std::int64_t>(kChunkFrames, length_ - first));
  float* channelData[2] = {block.get(), block.get() + kChunkFrames};
  juce::AudioBuffer<float> view(channelData, 2, kChunkFrames);
  reader_->read(&view, 0, frames, first, true, true);
  if (channels_ == 1) std::memcpy(channelData[1], channelData[0], sizeof(float) * static_cast<std::size_t>(frames));
  slot.store(block.release(), std::memory_order_release);
}

void AudioFileSource::load(std::int64_t start, std::int64_t count) const {
  if (count <= 0) return;
  const std::int64_t first = std::max<std::int64_t>(0, start) / kChunkFrames;
  const std::int64_t last = std::min(chunkCount_ - 1, (start + count - 1) / kChunkFrames);
  for (std::int64_t i = first; i <= last; ++i) loadChunk(i);
}

bool AudioFileSource::serveHint() const {
  const std::int64_t frame = wanted_.load(std::memory_order_relaxed);
  if (frame < 0) return false;
  const std::int64_t first = std::max<std::int64_t>(0, frame / kChunkFrames - 1);
  for (std::int64_t i = first; i < std::min(chunkCount_, first + kReadAheadChunks + 1); ++i) {
    if (chunks_[static_cast<std::size_t>(i)].load(std::memory_order_acquire) != nullptr) continue;
    loadChunk(i);
    return true;  // one chunk per call keeps the loader responsive to other files
  }
  return false;
}

AudioFilePool::AudioFilePool() : juce::Thread("MaxDaw audio file loader") { formats_.registerBasicFormats(); }

AudioFilePool::~AudioFilePool() { stopThread(4000); }

std::shared_ptr<AudioFileSource> AudioFilePool::open(const std::filesystem::path& file, std::string& error) {
  std::error_code ec;
  const auto modified = std::filesystem::last_write_time(file, ec);
  const auto size = ec ? 0 : std::filesystem::file_size(file, ec);
  if (ec || !std::filesystem::is_regular_file(file, ec)) {
    error = "audio file not found: " + files::toUtf8(file);
    return nullptr;
  }

  const std::lock_guard<std::mutex> lock(mutex_);
  if (const auto it = entries_.find(file); it != entries_.end()) {
    auto existing = it->second.source.lock();
    if (existing && it->second.modified == modified && it->second.size == size) return existing;
  }
  std::unique_ptr<juce::AudioFormatReader> reader(formats_.createReaderFor(toJuceFile(file)));
  if (reader == nullptr || reader->lengthInSamples <= 0 || reader->sampleRate <= 0) {
    error = "not a readable audio file: " + files::toUtf8(file);
    return nullptr;
  }
  auto source = std::make_shared<AudioFileSource>(std::move(reader), file);
  entries_[file] = Entry{source, modified, size};
  for (auto it = entries_.begin(); it != entries_.end();)
    it = it->second.source.expired() ? entries_.erase(it) : std::next(it);
  if (!isThreadRunning()) startThread();
  return source;
}

bool AudioFilePool::probe(const std::filesystem::path& file, Info& info, std::string& error) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(file, ec)) {
    error = "audio file not found: " + files::toUtf8(file);
    return false;
  }
  const std::lock_guard<std::mutex> lock(mutex_);
  std::unique_ptr<juce::AudioFormatReader> reader(formats_.createReaderFor(toJuceFile(file)));
  if (reader == nullptr || reader->lengthInSamples <= 0 || reader->sampleRate <= 0) {
    error = "not a readable audio file: " + files::toUtf8(file);
    return false;
  }
  info.sampleRate = reader->sampleRate;
  info.frames = static_cast<std::int64_t>(reader->lengthInSamples);
  info.channels = static_cast<int>(reader->numChannels);
  return true;
}

void AudioFilePool::run() {
  std::vector<std::shared_ptr<AudioFileSource>> sources;
  while (!threadShouldExit()) {
    sources.clear();
    {
      const std::lock_guard<std::mutex> lock(mutex_);
      for (const auto& entry : entries_)
        if (auto source = entry.second.source.lock()) sources.push_back(std::move(source));
    }
    bool busy = false;
    for (const auto& source : sources) busy = source->serveHint() || busy;
    sources.clear();
    if (!busy) wait(10);
  }
}

}  // namespace maxdaw
