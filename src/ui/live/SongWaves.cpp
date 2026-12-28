#include "ui/live/SongWaves.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <utility>

#include <juce_audio_formats/juce_audio_formats.h>

#include "core/util/Files.h"
#include "ui/live/GrowingFile.h"
#include "ui/util/UiText.h"

namespace maxdaw::ui {

namespace {

constexpr double kPeaks = 1200;  // of a file: more than there are pixels
constexpr double kMostPerSecond = 40;
constexpr double kGrowingPerSecond = 12;
constexpr int kLookedAt = 1024;  // frames for each peak
constexpr auto kLookAgain = std::chrono::milliseconds(150);
constexpr auto kBreath = std::chrono::milliseconds(12);  // between two files

std::shared_ptr<const SongWaves::Wave> look(const std::filesystem::path& path) {
  juce::AudioFormatManager formats;
  formats.registerBasicFormats();
  const std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(juce::File(toJuce(files::toUtf8(path)))));
  if (reader == nullptr || reader->lengthInSamples <= 0 || reader->sampleRate <= 0) return nullptr;
  auto out = std::make_shared<SongWaves::Wave>();
  out->seconds = static_cast<double>(reader->lengthInSamples) / reader->sampleRate;
  out->perSecond = std::min(kMostPerSecond, kPeaks / out->seconds);
  out->complete = true;
  const double step = reader->sampleRate / out->perSecond;
  const int count = static_cast<int>(std::min<double>(kLookedAt, std::ceil(step)));
  juce::AudioBuffer<float> block(static_cast<int>(std::clamp(reader->numChannels, 1u, 2u)), count);
  for (double at = 0; at < static_cast<double>(reader->lengthInSamples); at += step) {
    const auto from = static_cast<juce::int64>(at);
    const int there = static_cast<int>(std::min<juce::int64>(count, reader->lengthInSamples - from));
    block.clear();
    if (!reader->read(&block, 0, there, from, true, true)) break;
    out->peaks.push_back(block.getMagnitude(0, there));
    out->highest = std::max(out->highest, out->peaks.back());
  }
  return out;
}

}  // namespace

// An agent can write another mix to the same file.
SongWaves::Wanted SongWaves::of(const live::Take& take) { return {take.id + "@" + std::to_string(take.at), take.file, take.growing}; }
SongWaves::Wanted SongWaves::of(const std::filesystem::path& file) { return {"file:" + files::toUtf8(file), file, false}; }

SongWaves::SongWaves() {
  thread_ = std::thread([this] { loop(); });
}

SongWaves::~SongWaves() {
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    ending_ = true;
  }
  wake_.notify_all();
  thread_.join();
  cancelPendingUpdate();
}

void SongWaves::want(std::vector<Wanted> files) {
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (files == wanted_) return;
    wanted_ = std::move(files);
    changed_ = true;
    std::erase_if(waves_, [this](const auto& entry) { return !isWanted(entry.first); });
  }
  wake_.notify_all();
}

bool SongWaves::isWanted(const std::string& id) const {
  return std::any_of(wanted_.begin(), wanted_.end(), [&](const Wanted& file) { return file.id == id; });
}

std::shared_ptr<const SongWaves::Wave> SongWaves::find(const std::string& id) const {
  const std::lock_guard<std::mutex> lock(mutex_);
  const auto found = waves_.find(id);
  return found == waves_.end() ? nullptr : found->second;
}

void SongWaves::keep(const std::string& id, std::shared_ptr<const Wave> wave) {
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (!isWanted(id)) return;
    waves_[id] = std::move(wave);
  }
  triggerAsyncUpdate();
}

void SongWaves::handleAsyncUpdate() {
  if (onChange) onChange();
}

void SongWaves::loop() {
  struct Growing {
    std::unique_ptr<GrowingFile> file;
    Wave wave;
  };
  std::map<std::string, Growing> growing;
  for (;;) {
    std::vector<Wanted> wanted;
    std::vector<Wanted> missing;
    {
      const std::lock_guard<std::mutex> lock(mutex_);
      if (ending_) return;
      changed_ = false;
      wanted = wanted_;
      for (const Wanted& file : wanted) {
        const auto found = waves_.find(file.id);
        if (!file.growing && (found == waves_.end() || (found->second != nullptr && !found->second->complete && growing.count(file.id) == 0))) missing.push_back(file);
      }
    }
    std::erase_if(growing, [&](const auto& entry) { return std::none_of(wanted.begin(), wanted.end(), [&](const Wanted& file) { return file.id == entry.first; }); });

    // What is being made comes first, and again and again.
    for (const Wanted& file : wanted) {
      auto it = growing.find(file.id);
      if (it == growing.end()) {
        if (!file.growing) continue;
        auto opened = GrowingFile::open(file.file);
        if (opened == nullptr) continue;
        it = growing.emplace(file.id, Growing{std::move(opened), {}}).first;
        it->second.wave.perSecond = kGrowingPerSecond;
      }
      Growing& one = it->second;
      one.file->look();
      const double step = one.file->sampleRate() / one.wave.perSecond;
      const std::size_t before = one.wave.peaks.size();
      while (static_cast<double>(one.wave.peaks.size() + 1) * step <= static_cast<double>(one.file->frames())) {
        const auto from = static_cast<std::int64_t>(static_cast<double>(one.wave.peaks.size()) * step);
        const float peak = one.file->peak(from, from + static_cast<std::int64_t>(step));
        one.wave.peaks.push_back(peak);
        one.wave.highest = std::max(one.wave.highest, peak);
      }
      one.wave.seconds = static_cast<double>(one.wave.peaks.size()) / one.wave.perSecond;
      one.wave.complete = one.file->isComplete();
      if (one.wave.peaks.size() != before || one.wave.complete) keep(file.id, std::make_shared<const Wave>(one.wave));
      if (one.wave.complete) growing.erase(it);
    }

    if (!missing.empty()) {
      keep(missing.front().id, look(missing.front().file));
      std::this_thread::sleep_for(kBreath);
    }
    std::unique_lock<std::mutex> lock(mutex_);
    const bool more = missing.size() > 1;
    if (more || changed_ || ending_) continue;
    const auto woken = [this] { return ending_ || changed_; };
    if (std::any_of(wanted.begin(), wanted.end(), [](const Wanted& file) { return file.growing; }) || !growing.empty())
      wake_.wait_for(lock, kLookAgain, woken);
    else
      wake_.wait(lock, woken);
  }
}

}  // namespace maxdaw::ui
