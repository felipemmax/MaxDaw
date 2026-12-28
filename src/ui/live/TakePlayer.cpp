#include "ui/live/TakePlayer.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <system_error>
#include <utility>

#include "core/live/Language.h"
#include "core/util/Files.h"
#include "ui/util/UiText.h"

namespace maxdaw::ui {

namespace {

constexpr int kBlock = 1024;
constexpr double kTailSec = 0.3;    // of silence that is kept before and after the sound
constexpr float kLevel = 0.5f;      // a single recording is brought to this peak: -6 dB
constexpr float kMostGain = 16.0f;  // but a whisper stays quiet
constexpr float kCeiling = 0.97f;
constexpr int kDuckSamples = 128;   // so that turning it down does not click
constexpr int kCloseDeviceAfterMs = 20000;
constexpr int kTickMs = 30;
constexpr auto kDeviceGoneAfter = std::chrono::milliseconds(500);

juce::File toFile(const std::filesystem::path& path) { return juce::File(toJuce(files::toUtf8(path))); }

}  // namespace

// What is being played, as the reading thread has it open.
struct TakePlayer::Playing {
  struct Voice {
    std::unique_ptr<juce::AudioFormatReaderSource> source;
    std::unique_ptr<juce::ResamplingAudioSource> resampled;
  };
  std::vector<Voice> voices;
  std::vector<juce::File> copies;  // of the agents' files, deleted afterwards
  juce::int64 length = 0;          // samples at the device's rate
  juce::int64 at = 0;
  double fileFrom = 0;  // seconds into the file where it begins
  float gain = 1;       // only ever falls, so that the music keeps its dynamics

  ~Playing() {
    voices.clear();
    for (const juce::File& file : copies) file.deleteFile();
  }

  void seekTo(juce::int64 sample, double rate) {
    at = juce::jlimit<juce::int64>(0, length, sample);
    for (Voice& voice : voices) {
      voice.source->setNextReadPosition(static_cast<juce::int64>((fileFrom + static_cast<double>(at) / rate) * voice.source->getAudioFormatReader()->sampleRate));
      voice.resampled->flushBuffers();
    }
  }

  // The next block, added up; false at the end.
  bool read(juce::AudioBuffer<float>& mix, juce::AudioBuffer<float>& one) {
    if (at >= length) return false;
    mix.clear();
    for (Voice& voice : voices) {
      one.clear();
      voice.resampled->getNextAudioBlock(juce::AudioSourceChannelInfo(one));
      for (int channel = 0; channel < 2; ++channel) mix.addFrom(channel, 0, one, channel, 0, mix.getNumSamples());
    }
    const float peak = mix.getMagnitude(0, mix.getNumSamples());
    const float before = gain;
    if (peak * gain > kCeiling) gain = kCeiling / peak;
    mix.applyGainRamp(0, kDuckSamples, before, gain);
    mix.applyGain(kDuckSamples, mix.getNumSamples() - kDuckSamples, gain);
    if (gain < before)
      for (int channel = 0; channel < 2; ++channel)
        juce::FloatVectorOperations::clip(mix.getWritePointer(channel), mix.getReadPointer(channel), -kCeiling, kCeiling, kDuckSamples);
    at += mix.getNumSamples();
    return true;
  }
};

TakePlayer::TakePlayer(bool useDevice) : useDevice_(useDevice) {
  startTimer(kTickMs);
  thread_ = std::thread([this] { loop(); });
}

TakePlayer::~TakePlayer() {
  stopTimer();
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    ending_ = true;
  }
  wake_.notify_all();
  if (device_ != nullptr) {
    device_->removeAudioCallback(this);
    device_->closeAudioDevice();
  }
  thread_.join();
}

// --- what is asked of it (message thread) ------------------------------------------------

void TakePlayer::play(Item item) {
  if (item.takes.empty()) return;
  needDevice();
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    item.asked = true;
    now_ = std::move(item);
    waiting_.reset();
    state_.error.clear();
  }
  wake_.notify_all();
}

void TakePlayer::offer(Item item) {
  if (item.takes.empty()) return;
  needDevice();
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    item.asked = false;
    waiting_ = std::move(item);
  }
  wake_.notify_all();
}

void TakePlayer::stop() {
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    now_.reset();
    waiting_.reset();
    stop_ = true;
  }
  wake_.notify_all();
}

void TakePlayer::stopOffered() {
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (waiting_ && !waiting_->asked) waiting_.reset();
    if (now_ || state_.id.empty() || state_.asked) return;
    stop_ = true;
  }
  wake_.notify_all();
}

void TakePlayer::next() {
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    stop_ = true;
  }
  wake_.notify_all();
}

void TakePlayer::seek(double seconds) {
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    seek_ = seconds;
  }
  wake_.notify_all();
}

void TakePlayer::setVolume(double volume) { volume_ = juce::jlimit(0.0, 1.0, volume); }

TakePlayer::State TakePlayer::state() const {
  const std::lock_guard<std::mutex> lock(mutex_);
  State out = state_;
  out.position = std::min(out.length, static_cast<double>(played_.load()) / rate_.load());
  if (waiting_) out.next = waiting_->label;
  if (out.error.isEmpty()) out.error = deviceError_;
  return out;
}

// --- the device --------------------------------------------------------------------------

void TakePlayer::needDevice() {
  silentSince_ = juce::Time::getMillisecondCounter();
  if (!useDevice_ || device_ != nullptr) return;
  device_ = std::make_unique<juce::AudioDeviceManager>();
  juce::AudioDeviceManager::AudioDeviceSetup setup;
  setup.sampleRate = kRate;
  // No inputs: nothing here listens, and Windows would show a microphone in use.
  const juce::String error = device_->initialise(0, 2, nullptr, true, {}, &setup);
  const bool open = device_->getCurrentAudioDevice() != nullptr;
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    deviceError_ = open ? juce::String()
                        : toJuce(live::say("No sound device can be opened", "Nenhum dispositivo de som pôde ser aberto")) +
                              (error.isEmpty() ? juce::String() : ": " + error);
  }
  if (open)
    device_->addAudioCallback(this);
  else
    device_.reset();
}

void TakePlayer::timerCallback() {
  const juce::uint32 now = juce::Time::getMillisecondCounter();
  bool busy = false;
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    busy = now_ || waiting_ || !state_.id.empty() || flush_;
  }
  if (busy) silentSince_ = now;
  if (device_ != nullptr) {
    if (now - silentSince_ > static_cast<juce::uint32>(kCloseDeviceAfterMs)) {
      device_->removeAudioCallback(this);
      device_.reset();
    }
    pulledAt_ = 0;
    return;
  }
  // Nobody takes the sound: time passes all the same.
  if (!busy) {
    pulledAt_ = 0;
    return;
  }
  if (pulledAt_ != 0) {
    float left[kBlock];
    float right[kBlock];
    float* const channels[] = {left, right};
    for (int due = static_cast<int>(rate_.load() * static_cast<double>(std::min<juce::uint32>(now - pulledAt_, 1000)) / 1000.0); due > 0; due -= kBlock)
      pull(channels, 2, std::min(due, kBlock));
  }
  pulledAt_ = now;
}

void TakePlayer::audioDeviceAboutToStart(juce::AudioIODevice* device) { rate_ = device->getCurrentSampleRate(); }

void TakePlayer::audioDeviceIOCallbackWithContext(const float* const*, int, float* const* output, int numOutputs, int numSamples,
                                                  const juce::AudioIODeviceCallbackContext&) {
  pull(output, numOutputs, numSamples);
}

void TakePlayer::pull(float* const* channels, int numChannels, int numSamples) {
  for (int channel = 0; channel < numChannels; ++channel)
    if (channels[channel] != nullptr) juce::FloatVectorOperations::clear(channels[channel], numSamples);
  const bool flush = flush_.load(std::memory_order_acquire);
  const int count = std::min(numSamples, fifo_.getNumReady());
  const auto volume = static_cast<float>(volume_.load());
  // Heard as louder in even steps.
  const float target = flush ? 0.0f : volume * volume;
  const float step = count > 0 ? (target - gain_) / static_cast<float>(count) : 0.0f;
  int start1 = 0, size1 = 0, start2 = 0, size2 = 0;
  fifo_.prepareToRead(count, start1, size1, start2, size2);
  const auto add = [&](int from, int size, int to) {
    for (int channel = 0; channel < numChannels; ++channel) {
      if (channels[channel] == nullptr) continue;
      const float* source = ready_.getReadPointer(channel % 2, from);
      for (int i = 0; i < size; ++i) channels[channel][to + i] = source[i] * (gain_ + step * static_cast<float>(to + i));
    }
  };
  if (size1 > 0) add(start1, size1, 0);
  if (size2 > 0) add(start2, size2, size1);
  if (count > 0) gain_ = target;
  fifo_.finishedRead(size1 + size2);
  if (flush) {
    fifo_.finishedRead(fifo_.getNumReady());
    flush_.store(false, std::memory_order_release);
  } else {
    played_ += count;
  }
}

// --- the reading thread ------------------------------------------------------------------

std::unique_ptr<TakePlayer::Playing> TakePlayer::open(const Item& item, double rate) {
  auto playing = std::make_unique<Playing>();
  juce::AudioFormatManager formats;
  formats.registerBasicFormats();
  double longest = 0;
  for (const live::Take& take : item.takes) {
    juce::File file = toFile(take.file);
    if (!take.ours) {
      // The agent may want to write or delete it while it plays.
      const juce::File copy = toFile(live::directory() / "listen" / files::fromUtf8(live::newId())).withFileExtension(file.getFileExtension());
      copy.getParentDirectory().createDirectory();
      playing->copies.push_back(copy);
      if (!file.copyFileTo(copy)) continue;
      file = copy;
    }
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
    if (reader == nullptr || reader->lengthInSamples <= 0 || reader->sampleRate <= 0) continue;
    double from = 0;
    double to = static_cast<double>(reader->lengthInSamples) / reader->sampleRate;
    if (item.takes.size() == 1) {
      if (take.soundTo > take.soundFrom) {
        from = std::max(0.0, take.soundFrom - kTailSec);
        to = std::min(to, take.soundTo + kTailSec);
      }
      if (take.kind != live::Take::Kind::Mix) {
        auto peak = static_cast<float>(take.peak);
        if (peak <= 0) {
          juce::Range<float> range[2];
          reader->readMaxLevels(0, reader->lengthInSamples, range, static_cast<int>(std::min(2u, reader->numChannels)));
          for (const auto& one : range) peak = std::max({peak, std::abs(one.getStart()), std::abs(one.getEnd())});
        }
        if (peak > 0) playing->gain = std::min(kMostGain, kLevel / peak);
      }
    }
    playing->fileFrom = from;
    longest = std::max(longest, to - from);
    Playing::Voice voice;
    const double ratio = reader->sampleRate / rate;
    voice.source = std::make_unique<juce::AudioFormatReaderSource>(reader.release(), true);
    voice.resampled = std::make_unique<juce::ResamplingAudioSource>(voice.source.get(), false, 2);
    voice.resampled->setResamplingRatio(ratio);
    voice.resampled->prepareToPlay(kBlock, rate);
    playing->voices.push_back(std::move(voice));
  }
  if (playing->voices.empty()) return nullptr;
  playing->length = static_cast<juce::int64>(longest * rate);
  playing->seekTo(0, rate);
  return playing;
}

void TakePlayer::loop() {
  std::unique_ptr<Playing> playing;
  juce::AudioBuffer<float> mix(2, kBlock);
  juce::AudioBuffer<float> one(2, kBlock);
  double rate = rate_;
  // Whoever takes the sound clears the flag, unless the device is gone.
  const auto flushed = [this] {
    std::unique_lock<std::mutex> lock(mutex_);
    flush_.store(true, std::memory_order_release);
    const auto until = std::chrono::steady_clock::now() + kDeviceGoneAfter;
    while (!ending_ && flush_.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < until)
      wake_.wait_for(lock, std::chrono::milliseconds(2));
    if (!flush_.exchange(false, std::memory_order_acq_rel)) return;
    fifo_.reset();
  };
  for (;;) {
    std::optional<Item> begin;
    std::optional<double> seek;
    bool stop = false;
    {
      std::unique_lock<std::mutex> lock(mutex_);
      const auto work = [&] {
        if (ending_ || now_ || stop_ || seek_) return true;
        if (playing == nullptr) return waiting_.has_value();
        return playing->at < playing->length ? fifo_.getFreeSpace() > kBlock : fifo_.getNumReady() == 0;
      };
      // The device cannot wake it: it must not touch a lock.
      while (!work()) wake_.wait_for(lock, playing != nullptr ? std::chrono::milliseconds(10) : std::chrono::milliseconds(500));
      if (ending_) return;
      stop = std::exchange(stop_, false);
      seek = std::exchange(seek_, std::nullopt);
      const bool over = playing != nullptr && playing->at >= playing->length && fifo_.getNumReady() == 0;
      if (now_)
        begin = std::exchange(now_, std::nullopt);
      else if ((playing == nullptr || stop || over) && waiting_)
        begin = std::exchange(waiting_, std::nullopt);
      if (!begin && playing == nullptr) {
        state_.id.clear();
        continue;
      }
      if (begin || stop || over) {
        // Until it is open: this is what is on its way.
        state_.id = begin ? begin->id : std::string();
        state_.label = begin ? begin->label : juce::String();
        state_.asked = begin && begin->asked;
        state_.song = begin ? begin->song : std::vector<std::string>();
        state_.length = 0;
        if (begin) state_.error.clear();
        if (over) stop = true;
      }
    }

    if (begin || stop) {
      if (playing != nullptr && fifo_.getNumReady() > 0) flushed();
      playing.reset();
      played_ = 0;
    }
    if (begin) {
      rate = rate_;
      try {
        playing = open(*begin, rate);
      } catch (const std::exception&) {
        playing = nullptr;
      }
      const std::lock_guard<std::mutex> lock(mutex_);
      if (playing == nullptr) {
        state_.id.clear();
        std::error_code ec;
        const bool there = std::any_of(begin->takes.begin(), begin->takes.end(), [&](const live::Take& take) { return std::filesystem::exists(take.file, ec); });
        state_.error = begin->label + ": " + toJuce(there ? live::say("the file cannot be read", "não dá para ler o arquivo")
                                                         : live::say("the file is not there any more", "o arquivo não está mais lá"));
      } else {
        state_.length = static_cast<double>(playing->length) / rate;
      }
      continue;
    }
    if (playing == nullptr) continue;
    if (seek) {
      flushed();
      playing->seekTo(static_cast<juce::int64>(*seek * rate), rate);
      played_ = playing->at;
    }
    if (playing->at >= playing->length || fifo_.getFreeSpace() <= kBlock) continue;
    if (!playing->read(mix, one)) continue;
    int start1 = 0, size1 = 0, start2 = 0, size2 = 0;
    fifo_.prepareToWrite(kBlock, start1, size1, start2, size2);
    for (int channel = 0; channel < 2; ++channel) {
      if (size1 > 0) ready_.copyFrom(channel, start1, mix, channel, 0, size1);
      if (size2 > 0) ready_.copyFrom(channel, start2, mix, channel, size1, size2);
    }
    fifo_.finishedWrite(size1 + size2);
  }
}

}  // namespace maxdaw::ui
