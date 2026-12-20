#pragma once

#include <cmath>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_events/juce_events.h>

#include "core/TestSupport.h"
#include "engine/Engine.h"
#include "engine/devices/BuiltinDevice.h"
#include "engine/plugins/PluginHost.h"

// Shared by the plugin, device and instrument tests.

namespace maxdaw::test {

inline constexpr double kRate = 48000.0;
inline constexpr int kBlock = 256;

struct MidiEvent {
  double seconds;
  juce::MidiMessage message;
};

inline MidiEvent noteOn(double seconds, int note, int velocity = 100) {
  return {seconds, juce::MidiMessage::noteOn(1, note, static_cast<juce::uint8>(velocity))};
}
inline MidiEvent noteOff(double seconds, int note) { return {seconds, juce::MidiMessage::noteOff(1, note)}; }

// Runs `processor` block by block, as the graph would. `input` (stereo, optional) is
// what an effect is fed; an instrument gets silence.
inline juce::AudioBuffer<float> renderProcessor(juce::AudioProcessor& processor, const std::vector<MidiEvent>& events,
                                                double seconds, const juce::AudioBuffer<float>* input = nullptr,
                                                bool prepare = true) {
  const int total = static_cast<int>(seconds * kRate);
  juce::AudioBuffer<float> output(2, total);
  output.clear();
  if (prepare) {
    processor.setRateAndBufferSizeDetails(kRate, kBlock);
    processor.prepareToPlay(kRate, kBlock);
  }
  juce::AudioBuffer<float> block(2, kBlock);
  for (int start = 0; start < total; start += kBlock) {
    const int count = std::min(kBlock, total - start);
    juce::AudioBuffer<float> view(block.getArrayOfWritePointers(), 2, count);
    view.clear();
    if (input != nullptr)
      for (int ch = 0; ch < 2; ++ch)
        if (start < input->getNumSamples())
          view.copyFrom(ch, 0, *input, ch, start, std::min(count, input->getNumSamples() - start));
    juce::MidiBuffer midi;
    for (const auto& event : events) {
      const int at = static_cast<int>(event.seconds * kRate);
      if (at >= start && at < start + count) midi.addEvent(event.message, at - start);
    }
    processor.processBlock(view, midi);
    for (int ch = 0; ch < 2; ++ch) output.copyFrom(ch, start, view, ch, 0, count);
  }
  return output;
}

inline juce::AudioBuffer<float> sineBuffer(double hz, double seconds, float amplitude) {
  const int total = static_cast<int>(seconds * kRate);
  juce::AudioBuffer<float> buffer(2, total);
  for (int i = 0; i < total; ++i) {
    const float sample = amplitude * static_cast<float>(std::sin(2.0 * 3.14159265358979323846 * hz * i / kRate));
    buffer.setSample(0, i, sample);
    buffer.setSample(1, i, sample);
  }
  return buffer;
}

inline float peakOf(const juce::AudioBuffer<float>& buffer, double fromSeconds = 0.0, double toSeconds = -1.0) {
  const int from = std::min(buffer.getNumSamples(), static_cast<int>(fromSeconds * kRate));
  const int to = toSeconds < 0 ? buffer.getNumSamples() : std::min(buffer.getNumSamples(), static_cast<int>(toSeconds * kRate));
  return to > from ? buffer.getMagnitude(from, to - from) : 0.0f;
}

// Fundamental of a clean tone, from upward zero crossings of the left channel.
inline double frequencyOf(const juce::AudioBuffer<float>& buffer, double fromSeconds, double toSeconds) {
  const int from = static_cast<int>(fromSeconds * kRate);
  const int to = std::min(buffer.getNumSamples(), static_cast<int>(toSeconds * kRate));
  const float* data = buffer.getReadPointer(0);
  int first = -1, last = -1, crossings = 0;
  for (int i = from + 1; i < to; ++i) {
    if (data[i - 1] < 0.0f && data[i] >= 0.0f) {
      if (first < 0) first = i;
      last = i;
      ++crossings;
    }
  }
  return crossings < 2 ? 0.0 : (crossings - 1) * kRate / static_cast<double>(last - first);
}

inline bool identical(const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b) {
  if (a.getNumSamples() != b.getNumSamples() || a.getNumChannels() != b.getNumChannels()) return false;
  for (int ch = 0; ch < a.getNumChannels(); ++ch)
    for (int i = 0; i < a.getNumSamples(); ++i)
      if (a.getSample(ch, i) != b.getSample(ch, i)) return false;
  return true;
}

inline juce::RangedAudioParameter* findParameter(juce::AudioProcessor& processor, const std::string& id) {
  for (auto* parameter : processor.getParameters())
    if (auto* ranged = dynamic_cast<juce::RangedAudioParameter*>(parameter); ranged != nullptr && ranged->paramID == juce::String(id))
      return ranged;
  return nullptr;
}

// Value of a parameter in real-world units (Hz, dB, ...), by id.
inline float realValue(juce::AudioProcessor& processor, const std::string& id) {
  auto* parameter = findParameter(processor, id);
  REQUIRE(parameter != nullptr);
  return parameter->convertFrom0to1(parameter->getValue());
}

inline void setReal(juce::AudioProcessor& processor, const std::string& id, float value) {
  auto* parameter = findParameter(processor, id);
  REQUIRE(parameter != nullptr);
  parameter->setValueNotifyingHost(parameter->convertTo0to1(value));
}

inline void writeSineWav(const std::filesystem::path& file, double hz, double seconds) {
  const juce::File target(juce::String::fromUTF8(files::toUtf8(file).c_str()));
  target.deleteFile();
  juce::WavAudioFormat format;
  std::unique_ptr<juce::OutputStream> stream = std::make_unique<juce::FileOutputStream>(target);
  const auto writer = format.createWriterFor(
      stream, juce::AudioFormatWriterOptions().withSampleRate(kRate).withNumChannels(1).withBitsPerSample(16));
  REQUIRE(writer != nullptr);
  const auto buffer = sineBuffer(hz, seconds, 0.5f);
  writer->writeFromAudioSampleBuffer(buffer, 0, buffer.getNumSamples());
}

inline void setEnvironment(const char* name, const std::string& value) {
#if defined(_WIN32)
  _putenv_s(name, value.c_str());
#else
  setenv(name, value.c_str(), 1);
#endif
}

// A whole engine with its commands, keeping its data (plugin cache, instrument
// library) in a temp directory instead of the user's.
struct EngineFixture {
  juce::ScopedJuceInitialiser_GUI gui;  // this thread is the message thread
  TempDir data;
  struct DataDirScope {
    explicit DataDirScope(const std::string& dir) { setEnvironment("MAXDAW_DATA_DIR", dir); }
    ~DataDirScope() { setEnvironment("MAXDAW_DATA_DIR", ""); }
  } dataScope{data.utf8()};
  Session session;
  Engine engine{session};
  CommandRegistry registry;
  CommandContext context{session, registry, &engine};

  EngineFixture() {
    registerCoreCommands(registry);
    engine.registerCommands(registry);
  }

  json run(const std::string& name, const json& params = json::object()) { return registry.run(context, name, params); }
  PluginHost& host() { return pluginHost(engine); }
  const Project& project() const { return session.project(); }
};

}  // namespace maxdaw::test
