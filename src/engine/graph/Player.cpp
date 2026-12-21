#include "engine/graph/Player.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <thread>

namespace maxdaw {

namespace {

constexpr double kTwoPi = 6.283185307179586476925;
// A note played this much before the record start still counts (placed at the start).
constexpr double kEarlyNoteSeconds = 0.08;
// Live input stamped this much before the block it would be played in has waited in the
// queue (the processing thread stalled): its note-ons are dropped instead of played late.
constexpr double kStaleLiveSeconds = 0.1;
constexpr std::int64_t kNever = std::numeric_limits<std::int64_t>::min();

void clearOutputs(float* const* outputs, int numChannels, int numSamples) {
  for (int ch = 0; ch < numChannels; ++ch)
    if (outputs[ch] != nullptr) std::memset(outputs[ch], 0, sizeof(float) * static_cast<std::size_t>(numSamples));
}

}  // namespace

Player::Player() = default;
Player::~Player() = default;

// ---------------------------------------------------------------------------------
// message thread
// ---------------------------------------------------------------------------------

void Player::setGraph(std::shared_ptr<const PlaybackGraph> graph) {
  collectGarbage();
  latest_ = graph;
  if (graph != nullptr) keepAlive_.push_back(graph);
  const PlaybackGraph* unused = pending_.exchange(graph.get());
  // A graph the processing thread never picked up is ours again.
  if (unused != nullptr && unused != graph.get())
    keepAlive_.erase(std::remove_if(keepAlive_.begin(), keepAlive_.end(),
                                    [&](const auto& kept) { return kept.get() == unused; }),
                     keepAlive_.end());
  if (!attached_.load()) {
    pump();
    publish();
    collectGarbage();
  }
}

void Player::collectGarbage() {
  const PlaybackGraph* done = retired_.exchange(nullptr);
  if (done == nullptr) return;
  keepAlive_.erase(
      std::remove_if(keepAlive_.begin(), keepAlive_.end(), [&](const auto& kept) { return kept.get() == done; }),
      keepAlive_.end());
}

void Player::send(const Command& command) {
  // The queue is only full when nothing has processed for a long time; waiting a
  // moment (or running the backlog ourselves when detached) keeps commands in order.
  for (int attempt = 0; attempt < 200; ++attempt) {
    if (commands_.push(command)) {
      commandsSent_.fetch_add(1);
      return;
    }
    if (!attached_.load())
      pump();
    else
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

void Player::play(std::optional<double> fromBeat) {
  Command command;
  command.type = Command::Type::Play;
  command.flag = fromBeat.has_value();
  command.a = fromBeat.value_or(0.0);
  send(command);
}

void Player::record(double startBeat, double prerollBeat) {
  Command command;
  command.type = Command::Type::Record;
  command.a = startBeat;
  command.b = std::min(prerollBeat, startBeat);
  send(command);
}

void Player::stop() {
  Command command;
  command.type = Command::Type::Stop;
  send(command);
}

void Player::seek(double beat) {
  Command command;
  command.type = Command::Type::Seek;
  command.a = beat;
  send(command);
}

void Player::setMetronome(bool enabled, float gain) {
  Command command;
  command.type = Command::Type::Metronome;
  command.flag = enabled;
  command.a = gain;
  send(command);
}

void Player::audition(std::uint64_t track, int pitch, int velocity, double seconds) {
  Command command;
  command.type = Command::Type::Audition;
  command.track = track;
  command.i1 = std::clamp(pitch, 0, 127);
  command.i2 = std::clamp(velocity, 1, 127);
  command.a = std::max(0.0, seconds);
  send(command);
}

void Player::panic() {
  Command command;
  command.type = Command::Type::Panic;
  send(command);
}

bool Player::sync(int timeoutMs) {
  const std::uint64_t target = commandsSent_.load();
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
  for (;;) {
    if (!attached_.load()) {
      pump();
      publish();
      numLive_ = 0;  // nothing will play auditions queued while detached
      return true;
    }
    if (commandsPublished_.load(std::memory_order_acquire) >= target) return true;
    if (std::chrono::steady_clock::now() >= deadline) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

void Player::suspend() {
  suspended_.store(true);
  // process() raises `processing_` before it reads `suspended_`, so once this loop
  // ends no block is in flight and none will start.
  while (processing_.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
}

void Player::resume() { suspended_.store(false); }

void Player::setAttached(bool attached) { attached_.store(attached); }

void Player::pushLiveMidi(const juce::MidiMessage& message, double timeSeconds) {
  const int size = message.getRawDataSize();
  if (size < 1 || size > 3 || message.isSysEx()) return;
  LiveItem item;
  item.time = timeSeconds;
  item.size = static_cast<std::uint8_t>(size);
  std::memcpy(item.data.data(), message.getRawData(), static_cast<std::size_t>(size));
  const juce::SpinLock::ScopedLockType lock(liveProducers_);
  liveIn_.push(item);
}

// ---------------------------------------------------------------------------------
// processing thread
// ---------------------------------------------------------------------------------

void Player::pump() {
  if (retired_.load() == nullptr) {
    if (const PlaybackGraph* next = pending_.exchange(nullptr)) {
      const PlaybackGraph* old = current_;
      if (old != nullptr && !old->timebase().sameMapping(next->timebase())) {
        // Tempo or sample rate changed: stay on the same beat.
        const auto remap = [&](std::int64_t sample) {
          return sample == kNever ? kNever : next->timebase().beatToSample(old->timebase().sampleToBeat(sample));
        };
        position_ = remap(position_);
        recordFrom_ = remap(recordFrom_);
        clickForcedUntil_ = remap(clickForcedUntil_);
        if (playing_) jumped_ = true;
      }
      current_ = next;
      graphChanged_ = true;
      if (old != nullptr) retired_.store(old);
    }
  }
  Command command;
  while (commands_.pop(command)) {
    execute(command);
    commandsDone_.fetch_add(1);
  }
}

void Player::execute(const Command& command) {
  const Timebase* timebase = current_ != nullptr ? &current_->timebase() : nullptr;
  const auto toSample = [&](double beat) { return timebase != nullptr ? timebase->beatToSample(beat) : 0; };
  switch (command.type) {
    case Command::Type::Play:
      if (command.flag) position_ = toSample(command.a);
      playing_ = true;
      recording_ = false;
      clickForcedUntil_ = kNever;
      jumped_ = true;
      break;
    case Command::Type::Record:
      position_ = toSample(command.b);
      recordFrom_ = toSample(command.a);
      clickForcedUntil_ = recordFrom_;
      playing_ = true;
      recording_ = true;
      jumped_ = true;
      break;
    case Command::Type::Stop:
      if (playing_) release_ = true;
      playing_ = false;
      recording_ = false;
      clickForcedUntil_ = kNever;
      break;
    case Command::Type::Seek:
      position_ = toSample(command.a);
      if (playing_) jumped_ = true;
      break;
    case Command::Type::Metronome:
      metronome_ = command.flag;
      metronomeGain_ = static_cast<float>(command.a);
      break;
    case Command::Type::Audition: {
      const double sampleRate = timebase != nullptr ? timebase->sampleRate() : 48000.0;
      const auto pitch = static_cast<std::uint8_t>(command.i1);
      PendingOff* slot = nullptr;
      for (auto& pendingOff : pendingOffs_)
        if (!pendingOff.used && slot == nullptr) slot = &pendingOff;
      if (slot == nullptr) {
        // Every slot is taken: end the note that is closest to ending anyway.
        slot = &*std::min_element(pendingOffs_.begin(), pendingOffs_.end(),
                                  [](const PendingOff& x, const PendingOff& y) { return x.remaining < y.remaining; });
        addLive(slot->track, 0, 0x80, slot->pitch, 0);
      }
      addLive(command.track, 0, 0x90, pitch, static_cast<std::uint8_t>(command.i2));
      slot->used = true;
      slot->track = command.track;
      slot->pitch = pitch;
      slot->remaining = std::max<std::int64_t>(1, static_cast<std::int64_t>(command.a * sampleRate));
      break;
    }
    case Command::Type::Panic:
      panic_ = true;
      for (auto& pendingOff : pendingOffs_) pendingOff.used = false;
      break;
  }
}

void Player::publish() {
  playingPublished_.store(playing_, std::memory_order_relaxed);
  recordingPublished_.store(recording_, std::memory_order_relaxed);
  if (current_ != nullptr)
    beatPublished_.store(current_->timebase().sampleToBeat(position_), std::memory_order_relaxed);
  // Last: sync() returns once the state its commands produced is readable.
  commandsPublished_.store(commandsDone_.load(std::memory_order_relaxed), std::memory_order_release);
}

bool Player::addLive(std::uint64_t track, int offset, std::uint8_t status, std::uint8_t d1, std::uint8_t d2,
                     std::uint8_t size) {
  if (numLive_ >= static_cast<int>(live_.size())) return false;
  LiveMidiEvent& event = live_[static_cast<std::size_t>(numLive_++)];
  event.track = track;
  event.offset = offset;
  event.size = size;
  event.data = {status, d1, d2};
  return true;
}

void Player::discardLiveInput() {
  LiveItem dropped;
  while (liveIn_.pop(dropped)) liveLost_ = true;
}

void Player::renderClick(float* left, float* right, int numSamples, std::int64_t position, bool playing) {
  if (playing && (metronome_ || position < clickForcedUntil_)) {
    const Timebase& timebase = current_->timebase();
    const double beat = timebase.sampleToBeat(position);
    const Timebase::SigSegment& signature = timebase.signatureAt(beat);
    const double count = std::floor((beat - signature.beat) / signature.beatUnit + 1e-9);
    for (int k = 0; k < 2; ++k) {
      double clickBeat = signature.beat + (count + k) * signature.beatUnit;
      // A signature change starts a new bar, wherever the old grid would have clicked.
      for (const auto& other : timebase.signatures())
        if (other.beat > signature.beat && other.beat < clickBeat) clickBeat = other.beat;
      const std::int64_t sample = timebase.beatToSample(clickBeat);
      if (sample < position || sample >= position + numSamples) continue;
      const Timebase::SigSegment& at = timebase.signatureAt(clickBeat);
      const double inBar = std::fmod(clickBeat - at.beat, at.barLength);
      const bool accent = inBar < 1e-6 || at.barLength - inBar < 1e-6;
      const double sampleRate = timebase.sampleRate();
      clickLength_ = static_cast<int>(0.045 * sampleRate);
      // Starts at the click's offset: until then `remaining` exceeds the length.
      clickRemaining_ = clickLength_ + static_cast<int>(sample - position);
      clickPhase_ = 0;
      clickStep_ = kTwoPi * (accent ? 1760.0 : 880.0) / sampleRate;
      clickLevel_ = metronomeGain_ * (accent ? 1.0f : 0.6f);
      break;
    }
  }
  if (clickRemaining_ <= 0) return;
  for (int i = 0; i < numSamples && clickRemaining_ > 0; ++i, --clickRemaining_) {
    if (clickRemaining_ > clickLength_) continue;
    const double age = static_cast<double>(clickLength_ - clickRemaining_) / clickLength_;
    const auto value = static_cast<float>(std::sin(clickPhase_) * std::exp(-6.0 * age)) * clickLevel_;
    clickPhase_ += clickStep_;
    left[i] += value;
    right[i] += value;
  }
}

void Player::process(float* const* outputs, int numChannels, int numSamples, double sampleRate,
                     double blockTimeSeconds) {
  processing_.store(true);
  struct Done {
    std::atomic<bool>& flag;
    ~Done() { flag.store(false); }
  } done{processing_};

  if (suspended_.load()) {
    // An offline render owns the processors. What is played meanwhile is not heard and
    // must not pile up for a burst afterwards; the releases it contains are made good
    // by the panic on the first block after the render.
    clearOutputs(outputs, numChannels, numSamples);
    discardLiveInput();
    return;
  }
  pump();

  const PlaybackGraph* graph = current_;
  if (graph == nullptr || std::abs(graph->config().sampleRate - sampleRate) > 0.5 || numSamples <= 0) {
    // No graph for this sample rate yet (the device just changed): stay silent.
    clearOutputs(outputs, numChannels, numSamples);
    discardLiveInput();
    numLive_ = 0;
    publish();
    return;
  }
  if (liveLost_) {
    // Input was thrown away (render, device change), note-offs and pedal releases
    // included: release everything rather than leave a note hanging.
    panic_ = true;
    liveLost_ = false;
  }

  // --- live input: spread over the block by arrival time ---------------------------------
  const double blockSeconds = static_cast<double>(numSamples) / sampleRate;
  const double previousBlockStart = blockTimeSeconds - blockSeconds;
  const auto earlySamples = static_cast<std::int64_t>(kEarlyNoteSeconds * sampleRate);
  // Room left for the audition note-offs below; input beyond it waits for the next block.
  const int liveCapacity = static_cast<int>(live_.size() - pendingOffs_.size());
  while (const LiveItem* next = liveIn_.peek()) {
    // Stamped after this block began: it belongs to the next one.
    if (next->time > blockTimeSeconds && next->time < blockTimeSeconds + 5.0) break;
    if (numLive_ >= liveCapacity) break;
    LiveItem item;
    liveIn_.pop(item);
    const int type = item.data[0] & 0xF0;
    const bool noteOn = type == 0x90 && item.size >= 3 && item.data[2] > 0;
    // A note that arrives long after it was played (the input backed up) would only
    // sound as part of a burst; anything else (releases, pedals, controllers) still
    // has to reach the instrument.
    if (noteOn && item.time > 0 && item.time < previousBlockStart - kStaleLiveSeconds) continue;
    int offset = 0;
    if (item.time > 0)
      offset = std::clamp(static_cast<int>(std::lround((item.time - previousBlockStart) * sampleRate)), 0,
                          numSamples - 1);
    addLive(0, offset, item.data[0], item.data[1], item.data[2], item.size);
    if (playing_ && recording_) {
      // The event happened one block before the block it is played in, and the
      // player reacted to sound that left the graph a device latency earlier.
      const std::int64_t sample =
          position_ + offset - numSamples - outputLatency_.load(std::memory_order_relaxed) - graph->latencySamples();
      if (sample >= recordFrom_ - earlySamples) {
        // Stored in beats of the graph playing now: a tempo change later in the take
        // must not move what was already played.
        RecordedMidi event;
        event.beat = graph->timebase().sampleToBeat(std::max(sample, recordFrom_));
        event.size = item.size;
        event.data = item.data;
        recorded_.push(event);
      }
    }
  }
  for (auto& pendingOff : pendingOffs_) {
    if (!pendingOff.used) continue;
    if (pendingOff.remaining < numSamples) {
      if (addLive(pendingOff.track, static_cast<int>(pendingOff.remaining), 0x80, pendingOff.pitch, 0))
        pendingOff.used = false;
      else
        pendingOff.remaining = 0;  // no room in this block: first thing in the next one
    } else {
      pendingOff.remaining -= numSamples;
    }
  }
  std::stable_sort(live_.begin(), live_.begin() + numLive_,
                   [](const LiveMidiEvent& a, const LiveMidiEvent& b) { return a.offset < b.offset; });

  // --- loop ---------------------------------------------------------------------------
  const LoopRegion& loop = graph->loop();
  const std::int64_t loopStart = graph->timebase().beatToSample(loop.start);
  const std::int64_t loopEnd = graph->timebase().beatToSample(loop.end);
  const bool looping = loop.enabled && loopEnd - loopStart >= 64;

  const int maxSlice = std::min(graph->config().maxBlockSize, static_cast<int>(mixLeft_.size()));
  int offset = 0;
  int liveIndex = 0;
  while (offset < numSamples) {
    int length = std::min(numSamples - offset, maxSlice);
    bool wrap = false;
    if (playing_ && !recording_ && looping && position_ < loopEnd && position_ + length >= loopEnd) {
      length = static_cast<int>(loopEnd - position_);
      wrap = true;
    }

    const int firstLive = liveIndex;
    while (liveIndex < numLive_ && live_[static_cast<std::size_t>(liveIndex)].offset < offset + length) {
      live_[static_cast<std::size_t>(liveIndex)].offset -= offset;
      ++liveIndex;
    }

    ProcessArgs args;
    args.left = mixLeft_.data();
    args.right = mixRight_.data();
    args.numSamples = length;
    args.position = position_;
    args.playing = playing_;
    args.jumped = jumped_;
    args.releaseNotes = release_;
    args.graphChanged = graphChanged_;
    args.panic = panic_;
    args.live = live_.data() + firstLive;
    args.numLive = liveIndex - firstLive;
    graph->process(args);
    jumped_ = release_ = graphChanged_ = panic_ = false;

    renderClick(mixLeft_.data(), mixRight_.data(), length, position_, playing_);

    const auto bytes = sizeof(float) * static_cast<std::size_t>(length);
    if (numChannels == 1 && outputs[0] != nullptr) {
      for (int i = 0; i < length; ++i)
        outputs[0][offset + i] = 0.5f * (mixLeft_[static_cast<std::size_t>(i)] + mixRight_[static_cast<std::size_t>(i)]);
    } else {
      for (int ch = 0; ch < numChannels; ++ch) {
        if (outputs[ch] == nullptr) continue;
        if (ch == 0)
          std::memcpy(outputs[ch] + offset, mixLeft_.data(), bytes);
        else if (ch == 1)
          std::memcpy(outputs[ch] + offset, mixRight_.data(), bytes);
        else
          std::memset(outputs[ch] + offset, 0, bytes);
      }
    }

    if (playing_) {
      position_ += length;
      if (wrap) {
        position_ = loopStart;
        jumped_ = true;
        wraps_.fetch_add(1, std::memory_order_relaxed);
      }
    }
    offset += length;
  }
  numLive_ = 0;
  publish();
}

}  // namespace maxdaw
