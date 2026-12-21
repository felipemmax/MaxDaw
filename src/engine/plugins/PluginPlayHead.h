#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

// The transport position third-party plugins read through juce::AudioPlayHead:
// tempo-synced LFOs, delays and arpeggiators follow the project with it, and JUCE
// fills a VST2 plugin's VstTimeInfo from it (without a play head that struct is left
// uninitialised, and some plugins then output NaN).
//
// One object for the whole process, handed to every plugin instance when it is
// created (instantiatePlugin). The position itself is per thread: whoever is about
// to call processBlock (the playback graph, an offline render, the self-test) sets
// it on its own thread, so the audio device thread and a render running at the same
// time never see each other's position. A thread that has set nothing reports a
// stopped transport at the start of the timeline, 120 bpm, 4/4.

namespace maxdaw {

class PluginPlayHead final : public juce::AudioPlayHead {
 public:
  static PluginPlayHead& instance();

  // The position the calling thread's next processBlock calls report.
  static void setPosition(const PositionInfo& position);

  juce::Optional<PositionInfo> getPosition() const override;

 private:
  PluginPlayHead() = default;
};

}  // namespace maxdaw
