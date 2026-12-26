#include "ui/util/PeakCache.h"

#include <algorithm>

namespace maxdaw::ui {

namespace {
constexpr int kSamplesPerPeak = 512;
constexpr int kReadBlock = kSamplesPerPeak * 128;
}  // namespace

PeakCache::PeakCache() = default;

PeakCache::~PeakCache() {
  alive_->store(false);
  pool_.removeAllJobs(true, 10000);
}

std::shared_ptr<const PeakCache::Peaks> PeakCache::get(const juce::File& file) {
  const juce::String key = file.getFullPathName();
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (const auto it = ready_.find(key); it != ready_.end()) return it->second;
    if (pending_.count(key) != 0) return nullptr;
    pending_[key] = true;
  }
  auto alive = alive_;
  pool_.addJob([this, alive, file, key] {
    auto peaks = compute(file);
    if (!alive->load()) return;
    {
      const std::lock_guard<std::mutex> lock(mutex_);
      ready_[key] = std::move(peaks);
      pending_.erase(key);
    }
    juce::MessageManager::callAsync([this, alive] {
      if (alive->load() && onReady) onReady();
    });
  });
  return nullptr;
}

void PeakCache::retryFailed() {
  const std::lock_guard<std::mutex> lock(mutex_);
  std::erase_if(ready_, [](const auto& entry) { return entry.second->failed; });
}

std::shared_ptr<const PeakCache::Peaks> PeakCache::compute(const juce::File& file) {
  auto peaks = std::make_shared<Peaks>();
  peaks->samplesPerPeak = kSamplesPerPeak;
  juce::AudioFormatManager formats;
  formats.registerBasicFormats();
  std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
  if (reader == nullptr || reader->lengthInSamples <= 0 || reader->sampleRate <= 0) {
    peaks->failed = true;
    return peaks;
  }
  peaks->sampleRate = reader->sampleRate;
  peaks->lengthSec = static_cast<double>(reader->lengthInSamples) / reader->sampleRate;
  const auto buckets = static_cast<std::size_t>((reader->lengthInSamples + kSamplesPerPeak - 1) / kSamplesPerPeak);
  peaks->minimum.reserve(buckets);
  peaks->maximum.reserve(buckets);

  const int channels = static_cast<int>(std::max(1u, reader->numChannels));
  juce::AudioBuffer<float> buffer(channels, kReadBlock);
  for (juce::int64 position = 0; position < reader->lengthInSamples; position += kReadBlock) {
    const int count = static_cast<int>(std::min<juce::int64>(kReadBlock, reader->lengthInSamples - position));
    if (!reader->read(&buffer, 0, count, position, true, true)) {
      peaks->failed = peaks->minimum.empty();
      break;
    }
    for (int start = 0; start < count; start += kSamplesPerPeak) {
      const int length = std::min(kSamplesPerPeak, count - start);
      float low = 0.0f;
      float high = 0.0f;
      for (int channel = 0; channel < channels; ++channel) {
        const auto range = buffer.findMinMax(channel, start, length);
        low = std::min(low, range.getStart());
        high = std::max(high, range.getEnd());
      }
      peaks->minimum.push_back(low);
      peaks->maximum.push_back(high);
    }
  }
  return peaks;
}

}  // namespace maxdaw::ui
