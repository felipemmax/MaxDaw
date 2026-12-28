#include "ui/live/TakePlayer.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <system_error>
#include <utility>

#include "core/live/Language.h"
#include "core/util/Files.h"
#include "ui/live/GrowingFile.h"
#include "ui/util/UiText.h"

namespace maxdaw::ui {

namespace {

constexpr int kBlock = 1024;
constexpr double kTailSec = 0.3;    // of silence that is kept before and after the sound
constexpr float kLevel = 0.5f;      // a single recording is brought to this peak: -6 dB
constexpr float kMostGain = 16.0f;  // but a whisper stays quiet
constexpr float kCeiling = 0.97f;
constexpr float kNothing = 1e-4f;   // -80 dB
constexpr double kAheadSec = 1.5;   // of a recording that is being made, before it begins and after it ran dry
constexpr int kReadAhead = 256;     // samples the resampler may take beyond a block
constexpr std::size_t kMostLevels = 256;
constexpr std::size_t kMatchMoments = 10;   // of the song, at which the lines are compared with their mix
constexpr int kMatchFrames = 4096;
constexpr float kLeastMatch = 0.1f;
constexpr float kMostMatch = 4.0f;
constexpr int kDuckSamples = 128;   // so that turning it down does not click
constexpr int kCloseDeviceAfterMs = 20000;
constexpr int kTickMs = 30;
constexpr auto kDeviceGoneAfter = std::chrono::milliseconds(500);
constexpr auto kLookAgain = std::chrono::milliseconds(40);
constexpr auto kAppearsWithin = std::chrono::milliseconds(3000);  // the file of a recording that has just begun

juce::File toFile(const std::filesystem::path& path) { return juce::File(toJuce(files::toUtf8(path))); }

}  // namespace

// What is being played, as the reading thread has it open.
struct TakePlayer::Playing {
  enum class Got { Sound, NotYet, End };
  struct Voice {
    std::string line;  // empty: it is heard whatever is muted
    std::set<std::string> lines;  // it and those that have the same recording
    std::unique_ptr<juce::PositionableAudioSource> source;
    std::unique_ptr<juce::ResamplingAudioSource> resampled;
    GrowingFile* growing = nullptr;  // `source`, when that is one
    double rate = 0;                 // of the file
    double from = 0;                 // seconds into the file where the item begins
    double end = 0;                  // seconds of the item at which it ends
    bool heard = true;

    bool isMuted(const Hearing& hearing) const {
      return !lines.empty() && std::all_of(lines.begin(), lines.end(), [&](const std::string& each) { return hearing.muted.count(each) != 0; });
    }
    bool isSoloed(const Hearing& hearing) const {
      return std::any_of(lines.begin(), lines.end(), [&](const std::string& each) { return hearing.soloed.count(each) != 0; });
    }
  };
  std::vector<Voice> voices;
  std::optional<std::size_t> mix;  // the voice that stands for all others
  std::vector<juce::File> copies;  // of the agents' files, deleted afterwards
  double rate = 0;                 // of the device
  juce::int64 length = 0;          // samples at that rate
  juce::int64 at = 0;
  float gain = 1;        // only ever falls, so that the music keeps its dynamics
  float otherGain = 1;   // the same of what is not heard now: the mix, or its lines
  float partsGain = 1;   // of the lines, to be as loud together as their mix
  double startsAt = 0;   // in the song
  bool levelled = true;  // else it is brought to a level as soon as something of it sounds
  bool asked = false;
  bool parts = false;
  bool waits = false;
  std::vector<float> levels;  // of the voices, in the last block

  ~Playing() {
    voices.clear();
    for (const juce::File& file : copies) file.deleteFile();
  }

  bool isOver() const { return at >= length && !isGrowing(); }
  bool isGrowing() const {
    return std::any_of(voices.begin(), voices.end(), [](const Voice& voice) { return voice.growing != nullptr && !voice.growing->isComplete(); });
  }

  // Which voices sound. False when they are the same as before.
  bool hear(const Hearing& hearing) {
    // What is alone but not in here silences nothing.
    const bool solo = std::any_of(voices.begin(), voices.end(), [&](const Voice& voice) { return voice.isSoloed(hearing); });
    const bool before = parts;
    parts = !mix || solo || std::any_of(voices.begin(), voices.end(), [&](const Voice& voice) { return voice.isMuted(hearing); });
    // Lines that nobody has mastered are louder at their peaks: what they are turned down by is not
    // for the mix.
    if (mix && parts != before) std::swap(gain, otherGain);
    if (parts)
      while (canMatch()) match();
    bool changed = false;
    for (std::size_t i = 0; i < voices.size(); ++i) {
      Voice& voice = voices[i];
      const bool heard = mix == i ? !parts : parts && (voice.lines.empty() || (solo ? voice.isSoloed(hearing) : !voice.isMuted(hearing)));
      changed = changed || heard != voice.heard;
      voice.heard = heard;
    }
    return changed;
  }

  void seekTo(juce::int64 sample) {
    look();
    at = juce::jlimit<juce::int64>(0, length, sample);
    // Not where there is nothing yet.
    for (const Voice& voice : voices)
      if (voice.growing != nullptr && !voice.growing->isComplete()) at = std::min(at, std::max<juce::int64>(0, thereIs(voice) - kBlock));
    for (Voice& voice : voices) {
      voice.source->setNextReadPosition(static_cast<juce::int64>((voice.from + static_cast<double>(at) / rate) * voice.rate));
      voice.resampled->flushBuffers();
    }
    waits = false;
  }

  // The end of what there is of a voice, on the clock of the item.
  juce::int64 thereIs(const Voice& voice) const {
    return static_cast<juce::int64>((static_cast<double>(voice.growing->frames()) / voice.rate - voice.from) * rate) - kReadAhead;
  }

  // What has come since. A recording is as long as it says at first, and in the end as it is.
  void look() {
    double longest = 0;
    double followed = 0;
    for (Voice& voice : voices) {
      if (voice.growing != nullptr) {
        voice.growing->look();
        const double there = static_cast<double>(voice.growing->frames()) / voice.rate - voice.from;
        voice.end = voice.growing->isComplete() ? there : std::max(voice.end, there);
        followed = std::max(followed, voice.end);
      }
      longest = std::max(longest, voice.end);
    }
    // The song goes along with a recording, not on without it.
    length = static_cast<juce::int64>((followed > 0 ? followed : longest) * rate);
  }

  // The next block, added up.
  Got read(juce::AudioBuffer<float>& mixed, juce::AudioBuffer<float>& one) {
    if (isGrowing()) look();
    if (at >= length) return isGrowing() ? Got::NotYet : Got::End;
    for (Voice& voice : voices) {
      if (voice.growing == nullptr || voice.growing->isComplete()) continue;
      // After it has run dry, some of it, or it would stutter.
      const juce::int64 needed = at + kBlock + (waits || at == 0 ? static_cast<juce::int64>(kAheadSec * rate) : 0);
      if (thereIs(voice) < needed) {
        waits = true;
        return Got::NotYet;
      }
    }
    waits = false;
    if (!levelled) level();
    mixed.clear();
    levels.assign(voices.size(), 0.0f);
    for (std::size_t i = 0; i < voices.size(); ++i) {
      Voice& voice = voices[i];
      if (!voice.heard) continue;
      one.clear();
      voice.resampled->getNextAudioBlock(juce::AudioSourceChannelInfo(one));
      if (parts) one.applyGain(partsGain);
      levels[i] = one.getMagnitude(0, one.getNumSamples());
      for (int channel = 0; channel < 2; ++channel) mixed.addFrom(channel, 0, one, channel, 0, mixed.getNumSamples());
    }
    const float peak = mixed.getMagnitude(0, mixed.getNumSamples());
    const float before = gain;
    if (peak * gain > kCeiling) gain = kCeiling / peak;
    mixed.applyGainRamp(0, kDuckSamples, before, gain);
    mixed.applyGain(kDuckSamples, mixed.getNumSamples() - kDuckSamples, gain);
    if (gain < before)
      for (int channel = 0; channel < 2; ++channel)
        juce::FloatVectorOperations::clip(mixed.getWritePointer(channel), mixed.getReadPointer(channel), -kCeiling, kCeiling, kDuckSamples);
    for (float& each : levels) each *= gain;
    at += mixed.getNumSamples();
    return Got::Sound;
  }

  // The lines are not mastered as their mix is: without this it would sink, or shout, as soon as one
  // of them is muted. A little at a time, while the mix plays, or the first click would wait for it.
  // The voice is somewhere else afterwards: seekTo().
  bool canMatch() const { return mix && matched_ < voices.size() * kMatchMoments; }
  void match() {
    // The mix first: open() does that one before it is heard.
    const std::size_t which = (matched_ / kMatchMoments + *mix) % voices.size();
    const auto moment = static_cast<double>(matched_ % kMatchMoments);
    ++matched_;
    Voice& voice = voices[which];
    const double place = static_cast<double>(length) / rate * (moment + 0.5) / kMatchMoments;
    if (voice.growing == nullptr && voice.from + place >= 0 && place < voice.end) {
      juce::AudioBuffer<float> block(2, kMatchFrames);
      block.clear();
      voice.source->setNextReadPosition(static_cast<juce::int64>((voice.from + place) * voice.rate));
      voice.source->getNextAudioBlock(juce::AudioSourceChannelInfo(block));
      for (int channel = 0; channel < 2; ++channel) (mix == which ? ofMix_ : ofLines_) += std::pow(static_cast<double>(block.getRMSLevel(channel, 0, kMatchFrames)), 2.0);
    }
    if (!canMatch() && ofMix_ > 0 && ofLines_ > 0) partsGain = juce::jlimit(kLeastMatch, kMostMatch, static_cast<float>(std::sqrt(ofMix_ / ofLines_)));
  }
  void matchMix() {
    while (mix && matched_ < kMatchMoments) match();
  }

 private:
  // By what there is of the recording, which is made faster than it is heard.
  void level() {
    GrowingFile& file = *voices.front().growing;
    const float peak = file.peak(levelledTo_, file.frames());
    levelledTo_ = file.frames();
    if (peak <= kNothing) return;
    gain = std::min(kMostGain, kLevel / peak);
    levelled = true;
  }
  std::int64_t levelledTo_ = 0;
  std::size_t matched_ = 0;  // moments, of one voice after the other
  double ofMix_ = 0;
  double ofLines_ = 0;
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
    seek_.reset();  // that was for what played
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

void TakePlayer::exchange(Item item) {
  if (item.takes.empty()) return;
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    item.asked = false;
    if (waiting_ && waiting_->id == item.id) {
      if (!waiting_->asked) waiting_ = std::move(item);
      return;
    }
    if (stop_ || item.id != (now_ ? now_->id : state_.id) || (now_ ? now_->asked : state_.asked)) return;
    item.startAt = now_ ? now_->startAt : state_.from + static_cast<double>(played_.load()) / rate_.load();
    now_ = std::move(item);
    seek_.reset();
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
    if (now_ ? now_->asked : state_.id.empty() || state_.asked) return;
    now_.reset();  // of exchange()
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
    seek_ = Seek{seconds, false};
  }
  wake_.notify_all();
}

void TakePlayer::seekSong(double seconds) {
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (now_)
      now_->startAt = seconds;
    else
      seek_ = Seek{seconds, true};
  }
  wake_.notify_all();
}

void TakePlayer::hear(Hearing hearing) {
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    for (std::optional<Item>* item : {&now_, &waiting_})
      if (*item) (*item)->hearing = hearing;
    hear_ = std::move(hearing);
  }
  wake_.notify_all();
}

void TakePlayer::setVolume(double volume) { volume_ = juce::jlimit(0.0, 1.0, volume); }

TakePlayer::State TakePlayer::state() const {
  const std::lock_guard<std::mutex> lock(mutex_);
  // What has just been asked for, while another one is still being opened.
  if (now_) {
    State next;
    next.id = now_->id;
    next.label = now_->label;
    next.asked = now_->asked;
    next.song = now_->song;
    next.from = now_->startAt;
    next.error = deviceError_;
    if (waiting_) next.next = waiting_->label;
    return next;
  }
  State out = state_;
  out.position = std::min(out.length, static_cast<double>(played_.load()) / rate_.load());
  if (waiting_) out.next = waiting_->label;
  const std::int64_t at = played_.load();
  const auto now = std::find_if(levels_.begin(), levels_.end(), [&](const Level& level) { return level.at > at; });
  if (now != levels_.end() && !out.id.empty()) {
    out.level = now->all;
    for (std::size_t i = 0; i < std::min(now->lines.size(), levelNames_.size()); ++i)
      if (!levelNames_[i].empty()) out.levels[levelNames_[i]] = std::max(out.levels[levelNames_[i]], now->lines[i]);
  }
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
  // A recording that has run dry fades out, or it would end with a click.
  const bool ends = count < numSamples && dry_.load(std::memory_order_relaxed);
  // Squared, it is heard as louder in even steps.
  const float target = flush || ends ? 0.0f : volume * volume;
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

bool TakePlayer::isWanted() {
  const std::lock_guard<std::mutex> lock(mutex_);
  return !ending_ && !now_ && !stop_;
}

std::unique_ptr<TakePlayer::Playing> TakePlayer::open(const Item& item, double rate) {
  auto playing = std::make_unique<Playing>();
  playing->rate = rate;
  playing->asked = item.asked;
  juce::AudioFormatManager formats;
  formats.registerBasicFormats();
  const bool alone = item.takes.size() == 1 && !item.mix;
  // They sound where they belong in the song, from the first that does. But the rest of it begins
  // with the recording that is being made.
  std::optional<double> first;
  std::optional<double> growing;
  for (const live::Take& take : item.takes) {
    first = std::min(first.value_or(take.startSec), take.startSec);
    if (take.growing) growing = std::max(growing.value_or(take.startSec), take.startSec);
  }
  if (item.mix) first = std::min(*first, item.mix->startSec);
  const double songFrom = growing.value_or(*first);
  double startsAt = songFrom;
  const auto add = [&](const live::Take& take, const std::string& line) {
    Playing::Voice voice;
    voice.line = line;
    if (const auto with = item.with.find(line); with != item.with.end()) voice.lines = with->second;
    if (!line.empty()) voice.lines.insert(line);
    voice.from = alone ? 0 : songFrom - take.startSec;
    if (take.growing) {
      std::unique_ptr<GrowingFile> file = GrowingFile::open(take.file);
      for (const auto until = std::chrono::steady_clock::now() + kAppearsWithin; file == nullptr && std::chrono::steady_clock::now() < until && isWanted();) {
        std::this_thread::sleep_for(kLookAgain);
        file = GrowingFile::open(take.file);
      }
      if (file == nullptr) return false;
      voice.growing = file.get();
      voice.rate = file->sampleRate();
      voice.end = take.seconds;
      voice.source = std::move(file);
      if (alone) {
        startsAt = take.startSec;
        if (take.kind != live::Take::Kind::Mix) {
          playing->levelled = take.peak > 0;
          if (playing->levelled) playing->gain = std::min(kMostGain, kLevel / static_cast<float>(take.peak));
        }
      }
    } else if (const auto track = item.tracks.find(take.id); track != item.tracks.end()) {
      voice.source = track->second->open();
      if (voice.source == nullptr) return false;
      voice.source->prepareToPlay(kBlock, TrackSound::kRate);
      voice.rate = TrackSound::kRate;
      voice.end = track->second->seconds - voice.from;
      if (alone) {
        const TrackSound::Extent extent = track->second->measure();
        voice.from = std::max(0.0, extent.from - kTailSec);
        startsAt = voice.from;
        if (extent.peak > 0) {
          voice.end = std::min(track->second->seconds, extent.to + kTailSec) - voice.from;
          playing->gain = std::min(kMostGain, kLevel / extent.peak);
        }
      }
    } else {
      juce::File file = toFile(take.file);
      if (!take.ours) {
        // The agent may want to write or delete it while it plays.
        const juce::File copy = toFile(live::directory() / "listen" / files::fromUtf8(live::newId())).withFileExtension(file.getFileExtension());
        copy.getParentDirectory().createDirectory();
        playing->copies.push_back(copy);
        if (!file.copyFileTo(copy)) return false;
        file = copy;
      }
      std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
      if (reader == nullptr || reader->lengthInSamples <= 0 || reader->sampleRate <= 0) return false;
      double to = static_cast<double>(reader->lengthInSamples) / reader->sampleRate;
      if (alone) {
        if (take.soundTo > take.soundFrom) {
          voice.from = std::max(0.0, take.soundFrom - kTailSec);
          to = std::min(to, take.soundTo + kTailSec);
        }
        startsAt = take.startSec + voice.from;
        if (take.kind != live::Take::Kind::Mix) {
          auto peak = static_cast<float>(take.peak);
          if (peak <= 0) {
            juce::Range<float> range[2];
            reader->readMaxLevels(0, reader->lengthInSamples, range, static_cast<int>(std::min(2u, reader->numChannels)));
            for (const auto& each : range) peak = std::max({peak, std::abs(each.getStart()), std::abs(each.getEnd())});
          }
          if (peak > 0) playing->gain = std::min(kMostGain, kLevel / peak);
        }
      }
      voice.rate = reader->sampleRate;
      voice.end = to - voice.from;
      voice.source = std::make_unique<juce::AudioFormatReaderSource>(reader.release(), true);
    }
    if (voice.end <= 0) return false;
    voice.resampled = std::make_unique<juce::ResamplingAudioSource>(voice.source.get(), false, 2);
    voice.resampled->setResamplingRatio(voice.rate / rate);
    voice.resampled->prepareToPlay(kBlock, rate);
    playing->voices.push_back(std::move(voice));
    return true;
  };
  std::vector<std::string> names;
  for (std::size_t i = 0; i < item.takes.size(); ++i) {
    const std::string line = i < item.lines.size() ? item.lines[i] : std::string();
    if (add(item.takes[i], line))
      names.push_back(line.empty() ? item.takes[i].id : line);
    else if (item.takes[i].growing)
      return nullptr;  // it was given up: nobody wants to hear the others for its sake
  }
  if (item.mix && add(*item.mix, {})) {
    names.push_back(item.mix->id);
    playing->mix = playing->voices.size() - 1;
  }
  if (playing->voices.empty()) return nullptr;
  playing->look();
  playing->matchMix();
  playing->seekTo(static_cast<juce::int64>(std::max(0.0, item.startAt - startsAt) * rate));
  playing->startsAt = startsAt;
  const std::lock_guard<std::mutex> lock(mutex_);
  levelNames_ = std::move(names);
  state_.from = startsAt;
  return playing;
}

void TakePlayer::loop() {
  std::unique_ptr<Playing> playing;
  Hearing hearing;
  juce::AudioBuffer<float> mix(2, kBlock);
  juce::AudioBuffer<float> one(2, kBlock);
  double rate = rate_;
  auto lookAt = std::chrono::steady_clock::time_point();  // when there was nothing more of a recording
  // Whoever takes the sound clears the flag, unless the device is gone.
  const auto flushed = [this] {
    std::unique_lock<std::mutex> lock(mutex_);
    levels_.clear();
    flush_.store(true, std::memory_order_release);
    const auto until = std::chrono::steady_clock::now() + kDeviceGoneAfter;
    while (!ending_ && flush_.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < until)
      wake_.wait_for(lock, std::chrono::milliseconds(2));
    if (!flush_.exchange(false, std::memory_order_acq_rel)) return;
    fifo_.reset();
  };
  for (;;) {
    std::optional<Item> begin;
    std::optional<Seek> seek;
    std::optional<Hearing> hear;
    bool stop = false;
    {
      std::unique_lock<std::mutex> lock(mutex_);
      // One that plays by itself has been heard enough of when the next one is there.
      const auto makesWay = [&] { return waiting_ && !playing->asked && static_cast<double>(played_.load()) >= kLeastHeardSec * rate; };
      const auto work = [&] {
        if (ending_ || now_ || stop_ || seek_ || hear_) return true;
        if (playing == nullptr) return waiting_.has_value();
        if (makesWay()) return true;
        if (playing->isOver()) return fifo_.getNumReady() == 0;
        return fifo_.getFreeSpace() > kBlock && std::chrono::steady_clock::now() >= lookAt;
      };
      // The device cannot wake it: it must not touch a lock.
      while (!work()) {
        if (playing != nullptr && !playing->parts && playing->canMatch()) {
          // Its lines are not heard yet: there is time to look at them.
          lock.unlock();
          playing->match();
          lock.lock();
          continue;
        }
        wake_.wait_for(lock, playing != nullptr ? std::chrono::milliseconds(10) : std::chrono::milliseconds(500));
      }
      if (ending_) return;
      stop = std::exchange(stop_, false);
      seek = std::exchange(seek_, std::nullopt);
      hear = std::exchange(hear_, std::nullopt);
      const bool over = playing != nullptr && playing->isOver() && fifo_.getNumReady() == 0;
      if (now_)
        begin = std::exchange(now_, std::nullopt);
      else if (waiting_ && (playing == nullptr || stop || over || makesWay()))
        begin = std::exchange(waiting_, std::nullopt);
      if (!begin && playing == nullptr) {
        if (hear) hearing = *hear;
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
        state_.from = begin ? begin->startAt : 0;
        state_.parts = state_.waits = false;
        if (begin) state_.error.clear();
        if (over) stop = true;
      }
    }

    if (hear) hearing = *hear;
    lookAt = {};
    if (begin || stop) {
      if (playing != nullptr && fifo_.getNumReady() > 0) flushed();
      playing.reset();
      played_ = 0;
    }
    if (begin) {
      if (begin->hearing) hearing = *begin->hearing;
      rate = rate_;
      try {
        playing = open(*begin, rate);
      } catch (const std::exception&) {
        playing = nullptr;
      }
      if (playing != nullptr) {
        if (playing->hear(hearing) && playing->mix) playing->seekTo(playing->at);
        played_ = playing->at;
      }
      const std::lock_guard<std::mutex> lock(mutex_);
      levels_.clear();
      if (playing == nullptr) {
        state_.id.clear();
        // A recording that was given up while its turn came is no news.
        const bool gone = std::any_of(begin->takes.begin(), begin->takes.end(), [](const live::Take& take) { return take.growing; });
        std::error_code ec;
        const bool there = std::any_of(begin->takes.begin(), begin->takes.end(), [&](const live::Take& take) { return std::filesystem::exists(take.file, ec); });
        if (!gone)
          state_.error = begin->label + ": " + toJuce(there ? live::say("the file cannot be read", "não dá para ler o arquivo")
                                                            : live::say("the file is not there any more", "o arquivo não está mais lá"));
      } else {
        state_.length = static_cast<double>(playing->length) / rate;
        state_.parts = playing->parts;
      }
      continue;
    }
    if (playing == nullptr) continue;
    if (hear && playing->hear(hearing)) {
      // What is ready has the lines of before in it.
      flushed();
      playing->seekTo(played_);
      const std::lock_guard<std::mutex> lock(mutex_);
      state_.parts = playing->parts;
    }
    if (seek) {
      flushed();
      playing->seekTo(static_cast<juce::int64>(std::max(0.0, seek->to - (seek->inSong ? playing->startsAt : 0.0)) * rate));
      played_ = playing->at;
    }
    if (playing->isOver() || fifo_.getFreeSpace() <= kBlock) continue;
    const Playing::Got got = playing->read(mix, one);
    const bool dry = got == Playing::Got::NotYet;
    if (dry) lookAt = std::chrono::steady_clock::now() + kLookAgain;
    dry_.store(dry, std::memory_order_relaxed);
    if (got == Playing::Got::Sound) {
      int start1 = 0, size1 = 0, start2 = 0, size2 = 0;
      fifo_.prepareToWrite(kBlock, start1, size1, start2, size2);
      for (int channel = 0; channel < 2; ++channel) {
        if (size1 > 0) ready_.copyFrom(channel, start1, mix, channel, 0, size1);
        if (size2 > 0) ready_.copyFrom(channel, start2, mix, channel, size1, size2);
      }
      fifo_.finishedWrite(size1 + size2);
    }
    const std::lock_guard<std::mutex> lock(mutex_);
    state_.length = static_cast<double>(playing->length) / rate;
    state_.waits = dry && fifo_.getNumReady() == 0;
    if (got != Playing::Got::Sound) continue;
    levels_.push_back({playing->at, mix.getMagnitude(0, kBlock), playing->levels});
    while (levels_.size() > kMostLevels || (levels_.size() > 1 && levels_.front().at <= played_)) levels_.pop_front();
  }
}

}  // namespace maxdaw::ui
