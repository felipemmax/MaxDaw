#pragma once

#include <chrono>
#include <cmath>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_audio_processors/juce_audio_processors.h>

#include "core/TestSupport.h"
#include "engine/graph/PlaybackGraph.h"
#include "engine/graph/Player.h"
#include "engine/plugins/PluginInstances.h"

// Test doubles for the playback graph: a PluginInstances that hands out simple,
// fully deterministic processors, so graph, transport and render tests need neither
// the plugin module nor an audio device.

namespace maxdaw::graphtest {

inline constexpr double kRate = 48000.0;
inline constexpr int kBlock = 512;

class TestProcessor : public juce::AudioProcessor {
 public:
  explicit TestProcessor(bool instrument)
      : juce::AudioProcessor(instrument ? BusesProperties().withOutput("Out", juce::AudioChannelSet::stereo())
                                        : BusesProperties()
                                              .withInput("In", juce::AudioChannelSet::stereo())
                                              .withOutput("Out", juce::AudioChannelSet::stereo())),
        instrument_(instrument) {}

  const juce::String getName() const override { return "test"; }
  void prepareToPlay(double, int) override { ++prepareCalls; }
  void releaseResources() override {}
  double getTailLengthSeconds() const override { return 0; }
  bool acceptsMidi() const override { return instrument_; }
  bool producesMidi() const override { return false; }
  juce::AudioProcessorEditor* createEditor() override { return nullptr; }
  bool hasEditor() const override { return false; }
  int getNumPrograms() override { return 1; }
  int getCurrentProgram() override { return 0; }
  void setCurrentProgram(int) override {}
  const juce::String getProgramName(int) override { return {}; }
  void changeProgramName(int, const juce::String&) override {}
  void getStateInformation(juce::MemoryBlock&) override {}
  void setStateInformation(const void*, int) override {}

  int prepareCalls = 0;

 private:
  bool instrument_;
};

// Instrument: outputs, on both channels, the sum of velocity/127 over the notes that
// are held, changing exactly at each event's sample. A note is therefore a
// rectangle, and a note that hangs is a level that never returns to zero.
class GateSynth final : public TestProcessor {
 public:
  struct Event {
    std::int64_t sample;  // counted from the first processed sample
    int status, data1, data2;
  };

  GateSynth() : TestProcessor(true) {}

  void reset() override {
    held_.clear();
    level_ = 0;
  }

  void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override {
    const int n = buffer.getNumSamples();
    auto it = midi.begin();
    for (int i = 0; i < n; ++i) {
      for (; it != midi.end() && (*it).samplePosition <= i; ++it) {
        const auto message = (*it).getMessage();
        const auto* raw = message.getRawData();
        events.push_back({processed_ + i, raw[0], message.getRawDataSize() > 1 ? raw[1] : 0,
                          message.getRawDataSize() > 2 ? raw[2] : 0});
        if (message.isNoteOn()) {
          held_.emplace(message.getNoteNumber(), message.getVelocity() / 127.0f);
        } else if (message.isNoteOff()) {
          const auto found = held_.find(message.getNoteNumber());
          if (found != held_.end()) held_.erase(found);
        } else if (message.isAllNotesOff() || message.isAllSoundOff()) {
          held_.clear();
        }
        level_ = 0;
        for (const auto& note : held_) level_ += note.second;
      }
      for (int ch = 0; ch < buffer.getNumChannels(); ++ch) buffer.setSample(ch, i, level_);
    }
    processed_ += n;
  }

  int heldNotes() const { return static_cast<int>(held_.size()); }
  std::vector<Event> events;

 private:
  std::multimap<int, float> held_;
  float level_ = 0;
  std::int64_t processed_ = 0;
};

// Instrument with a playing range, like a sample library patch: while notes with
// pitches in [low, high] are held it outputs the sum of their velocity/127; other
// notes make no sound. low > high: a patch with nothing loaded.
class RangedSynth final : public TestProcessor {
 public:
  RangedSynth(int low, int high) : TestProcessor(true), low_(low), high_(high) {}

  void reset() override { held_.clear(); }

  void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override {
    auto it = midi.begin();
    for (int i = 0; i < buffer.getNumSamples(); ++i) {
      for (; it != midi.end() && (*it).samplePosition <= i; ++it) {
        const auto message = (*it).getMessage();
        if (message.isNoteOn() && message.getNoteNumber() >= low_ && message.getNoteNumber() <= high_)
          held_[message.getNoteNumber()] = message.getVelocity() / 127.0f;
        else if (message.isNoteOff())
          held_.erase(message.getNoteNumber());
        else if (message.isAllNotesOff() || message.isAllSoundOff())
          held_.clear();
      }
      float level = 0;
      for (const auto& note : held_) level += note.second;
      for (int ch = 0; ch < buffer.getNumChannels(); ++ch) buffer.setSample(ch, i, level);
    }
  }

 private:
  int low_, high_;
  std::map<int, float> held_;
};

// Effect: adds a constant hum (-40 dBFS), so the output never goes quiet.
class HumFx final : public TestProcessor {
 public:
  HumFx() : TestProcessor(false) {}
  void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override {
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
      for (int i = 0; i < buffer.getNumSamples(); ++i) buffer.setSample(ch, i, buffer.getSample(ch, i) + 0.01f);
  }
};

// Effect: multiplies by 2 * the value of its one parameter ("Gain", default 0.5 = unity).
class GainFx final : public TestProcessor {
 public:
  GainFx() : TestProcessor(false) {
    addParameter(gain = new juce::AudioParameterFloat(juce::ParameterID{"gain", 1}, "Gain", 0.0f, 1.0f, 0.5f));
  }
  void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override {
    buffer.applyGain(2.0f * gain->get());
  }
  juce::AudioParameterFloat* gain = nullptr;
};

// Effect: delays by a fixed number of samples and reports that as its latency.
class LatencyFx final : public TestProcessor {
 public:
  explicit LatencyFx(int samples) : TestProcessor(false), line_(2, std::vector<float>(static_cast<std::size_t>(samples), 0.0f)) {
    setLatencySamples(samples);
  }
  void reset() override {
    for (auto& channel : line_) std::fill(channel.begin(), channel.end(), 0.0f);
    position_ = 0;
  }
  void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override {
    const auto size = line_[0].size();
    for (int i = 0; i < buffer.getNumSamples(); ++i) {
      for (int ch = 0; ch < 2; ++ch) {
        auto& slot = line_[static_cast<std::size_t>(ch)][position_];
        const float out = slot;
        slot = buffer.getSample(ch, i);
        buffer.setSample(ch, i, out);
      }
      position_ = (position_ + 1) % size;
    }
  }

 private:
  std::vector<std::vector<float>> line_;
  std::size_t position_ = 0;
};

// Effect: adds a decaying echo, so a render has a tail to wait for.
class EchoFx final : public TestProcessor {
 public:
  EchoFx() : TestProcessor(false), line_(2, std::vector<float>(2400, 0.0f)) {}
  void reset() override {
    for (auto& channel : line_) std::fill(channel.begin(), channel.end(), 0.0f);
    position_ = 0;
  }
  void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override {
    for (int i = 0; i < buffer.getNumSamples(); ++i) {
      for (int ch = 0; ch < 2; ++ch) {
        auto& slot = line_[static_cast<std::size_t>(ch)][position_];
        const float out = buffer.getSample(ch, i) + 0.5f * slot;
        slot = out;
        buffer.setSample(ch, i, out);
      }
      position_ = (position_ + 1) % line_[0].size();
    }
  }

 private:
  std::vector<std::vector<float>> line_;
  std::size_t position_ = 0;
};

// The PluginInstances double: tests put a processor in each slot they use.
class TestInstances final : public PluginInstances {
 public:
  std::vector<std::string> sync(const Project&) override {
    ++syncCalls;
    return {};
  }
  std::shared_ptr<juce::AudioProcessor> processorFor(std::string_view slotId) const override {
    const auto it = processors.find(std::string(slotId));
    return it == processors.end() ? nullptr : it->second;
  }
  std::optional<Readiness> readiness(std::string_view slotId) const override {
    const auto it = settling.find(std::string(slotId));
    if (it == settling.end()) return std::nullopt;
    const double loaded = std::chrono::duration<double>(std::chrono::steady_clock::now() - it->second.loadedAt).count();
    return Readiness{loaded, it->second.settleSec};
  }

  // What readiness() reports for a slot: loaded at `loadedAt`, needing `settleSec`.
  struct Settling {
    std::chrono::steady_clock::time_point loadedAt;
    double settleSec = 0;
  };
  std::map<std::string, Settling> settling;

  template <typename T, typename... Args>
  std::shared_ptr<T> add(const std::string& slotId, Args&&... args) {
    auto processor = std::make_shared<T>(std::forward<Args>(args)...);
    processor->setRateAndBufferSizeDetails(kRate, kBlock);
    processor->prepareToPlay(kRate, kBlock);
    processors[slotId] = processor;
    return processor;
  }

  std::map<std::string, std::shared_ptr<juce::AudioProcessor>> processors;
  int syncCalls = 0;
};

// --- project building ---------------------------------------------------------------------

inline Track& addTrack(Project& project, const std::string& name = "Track") {
  Track track;
  track.id = project.allocId(idPrefix::track);
  track.name = name;
  project.tracks.push_back(track);
  return project.tracks.back();
}

inline PluginSlot makeSlot(Project& project, const std::string& plugin = "test:device") {
  PluginSlot slot;
  slot.id = project.allocId(idPrefix::pluginSlot);
  slot.plugin = plugin;
  return slot;
}

inline Clip& addMidiClip(Project& project, Track& track, double start, double length, std::vector<Note> notes) {
  Clip clip;
  clip.id = project.allocId(idPrefix::clip);
  clip.start = start;
  clip.length = length;
  clip.notes = std::move(notes);
  track.clips.push_back(clip);
  return track.clips.back();
}

// A track with a GateSynth and one clip holding `notes`; returns the synth.
inline std::shared_ptr<GateSynth> addSynthTrack(Project& project, TestInstances& instances, std::vector<Note> notes,
                                                double clipLength = 64) {
  Track& track = addTrack(project);
  track.instrument = makeSlot(project);
  auto synth = instances.add<GateSynth>(track.instrument->id);
  if (!notes.empty()) addMidiClip(project, project.tracks.back(), 0, clipLength, std::move(notes));
  return synth;
}

inline std::shared_ptr<const PlaybackGraph> compile(const Project& project, PluginInstances* instances,
                                                    AudioFilePool* files = nullptr,
                                                    const std::filesystem::path& directory = {}, bool offline = true,
                                                    const PlaybackGraph* previous = nullptr) {
  GraphConfig config;
  config.sampleRate = kRate;
  config.maxBlockSize = kBlock;
  config.offline = offline;
  PlaybackGraph::CompileInput input{project, directory, config, instances, files, previous, nullptr};
  return PlaybackGraph::compile(input);
}

struct Stereo {
  std::vector<float> left, right;
};

// Plays `count` samples from timeline sample `start` in blocks of `block`.
inline Stereo play(const PlaybackGraph& graph, std::int64_t start, std::int64_t count, int block = kBlock,
                   TrackTap* tap = nullptr) {
  Stereo out;
  out.left.resize(static_cast<std::size_t>(count));
  out.right.resize(static_cast<std::size_t>(count));
  std::int64_t done = 0;
  while (done < count) {
    ProcessArgs args;
    args.left = out.left.data() + done;
    args.right = out.right.data() + done;
    args.numSamples = static_cast<int>(std::min<std::int64_t>(block, count - done));
    args.position = start + done;
    args.playing = true;
    args.jumped = done == 0;
    args.tap = tap;
    graph.process(args);
    done += args.numSamples;
  }
  return out;
}

// Drives a Player the way an audio callback would; `seconds` is the fake clock.
struct PlayerDriver {
  explicit PlayerDriver(Player& p, int blockSize = 480) : player(p), block(blockSize) {
    left.resize(static_cast<std::size_t>(block));
    right.resize(static_cast<std::size_t>(block));
  }

  // Processes `blocks` blocks and appends the output to `out`.
  void run(int blocks) {
    for (int i = 0; i < blocks; ++i) {
      float* channels[2] = {left.data(), right.data()};
      seconds += static_cast<double>(block) / kRate;
      player.process(channels, 2, block, kRate, seconds);
      out.left.insert(out.left.end(), left.begin(), left.end());
      out.right.insert(out.right.end(), right.begin(), right.end());
    }
  }

  Player& player;
  int block;
  double seconds = 100.0;
  std::vector<float> left, right;
  Stereo out;
};

inline std::filesystem::path writeSineWav(const std::filesystem::path& file, double sampleRate, double hz,
                                          double seconds, float amplitude, int channels = 2) {
  const int total = static_cast<int>(seconds * sampleRate);
  juce::AudioBuffer<float> buffer(channels, total);
  for (int i = 0; i < total; ++i) {
    const auto value = amplitude * static_cast<float>(std::sin(2.0 * 3.14159265358979323846 * hz * i / sampleRate));
    for (int ch = 0; ch < channels; ++ch) buffer.setSample(ch, i, value);
  }
  juce::WavAudioFormat wav;
  const juce::File target(juce::String::fromUTF8(files::toUtf8(file).c_str()));
  target.deleteFile();
  std::unique_ptr<juce::OutputStream> stream = std::make_unique<juce::FileOutputStream>(target);
  auto writer = wav.createWriterFor(stream, juce::AudioFormatWriterOptions()
                                                .withSampleRate(sampleRate)
                                                .withNumChannels(channels)
                                                .withBitsPerSample(32)
                                                .withSampleFormat(juce::AudioFormatWriterOptions::SampleFormat::floatingPoint));
  REQUIRE(writer != nullptr);
  REQUIRE(writer->writeFromAudioSampleBuffer(buffer, 0, total));
  writer.reset();
  return file;
}

}  // namespace maxdaw::graphtest
