#pragma once

#include <memory>

#include <juce_audio_processors/juce_audio_processors.h>

#include "engine/plugins/PluginBuses.h"

// PluginInstances promises the graph stereo processors. Nearly every plugin can be
// laid out that way (main output stereo, other buses off). For the few that cannot
// (mono-only output, an input bus that will not switch off), this wrapper presents
// a plain stereo processor and does the channel mapping around the real one.
//
// The plugin's sidechain input and extra outputs appear as stereo buses of the adapter,
// off until applyBusRequest (PluginBuses.h) turns them on; a mono one is widened.
//
// The adapter reports the plugin's latency as its own, from construction on and
// whenever the plugin changes it (after prepareToPlay, a state or mode change, or
// on its own), so whoever asks the adapter or the plugin gets the same number the
// graph compensates for.

namespace maxdaw {

class StereoAdapter final : public juce::AudioProcessor, private juce::AudioProcessorListener {
 public:
  StereoAdapter(std::unique_ptr<juce::AudioProcessor> inner, bool instrument)
      : juce::AudioProcessor(busesAround(*inner, instrument)), inner_(std::move(inner)) {
    followLatency();
    inner_->addListener(this);
  }
  ~StereoAdapter() override { inner_->removeListener(this); }
  StereoAdapter(const StereoAdapter&) = delete;
  StereoAdapter& operator=(const StereoAdapter&) = delete;

  juce::AudioProcessor& inner() { return *inner_; }

  // The plugin itself for a processor handed out by the plugin host.
  static juce::AudioProcessor& unwrap(juce::AudioProcessor& processor) {
    if (auto* adapter = dynamic_cast<StereoAdapter*>(&processor)) return adapter->inner();
    return processor;
  }

  const juce::String getName() const override { return inner_->getName(); }
  bool acceptsMidi() const override { return inner_->acceptsMidi(); }
  bool producesMidi() const override { return inner_->producesMidi(); }
  bool isMidiEffect() const override { return false; }
  double getTailLengthSeconds() const override { return inner_->getTailLengthSeconds(); }
  bool isBusesLayoutSupported(const BusesLayout& layouts) const override {
    if (layouts.getMainOutputChannelSet() != juce::AudioChannelSet::stereo()) return false;
    for (const auto* buses : {&layouts.inputBuses, &layouts.outputBuses})
      for (int i = 1; i < buses->size(); ++i)
        if (const auto& set = buses->getReference(i); !set.isDisabled() && set != juce::AudioChannelSet::stereo()) return false;
    return true;
  }

  void prepareToPlay(double sampleRate, int samplesPerBlock) override {
    inner_->setRateAndBufferSizeDetails(sampleRate, samplesPerBlock);
    inner_->prepareToPlay(sampleRate, samplesPerBlock);
    const int channels = juce::jmax(2, inner_->getTotalNumInputChannels(), inner_->getTotalNumOutputChannels());
    scratch_.setSize(channels, juce::jmax(samplesPerBlock, 16));
    followLatency();
  }
  void releaseResources() override { inner_->releaseResources(); }
  void reset() override { inner_->reset(); }
  void setNonRealtime(bool offline) noexcept override {
    juce::AudioProcessor::setNonRealtime(offline);
    inner_->setNonRealtime(offline);
    followLatency();
  }
  void setPlayHead(juce::AudioPlayHead* newPlayHead) override {
    juce::AudioProcessor::setPlayHead(newPlayHead);
    inner_->setPlayHead(newPlayHead);
  }

  void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override {
    const int numSamples = buffer.getNumSamples();
    if (numSamples > scratch_.getNumSamples() || buffer.getNumChannels() < 1) {
      buffer.clear();  // not prepared for this block size
      return;
    }
    const int inputs = inner_->getTotalNumInputChannels();
    const int outputs = inner_->getTotalNumOutputChannels();
    scratch_.clear();
    for (int ch = 0; ch < juce::jmin(2, inputs, buffer.getNumChannels()); ++ch) scratch_.copyFrom(ch, 0, buffer, ch, 0, numSamples);
    if (const BusSpan key = sidechainSpan(*this), wanted = sidechainSpan(*inner_);
        key.count == 2 && wanted.count > 0 && key.first + 2 <= buffer.getNumChannels()) {
      scratch_.copyFrom(wanted.first, 0, buffer, key.first, 0, numSamples);
      if (wanted.count > 1) {
        scratch_.copyFrom(wanted.first + 1, 0, buffer, key.first + 1, 0, numSamples);
      } else {
        scratch_.addFrom(wanted.first, 0, buffer, key.first + 1, 0, numSamples);
        scratch_.applyGain(wanted.first, 0, numSamples, 0.5f);
      }
    }
    juce::AudioBuffer<float> view(scratch_.getArrayOfWritePointers(), scratch_.getNumChannels(), numSamples);
    inner_->processBlock(view, midi);
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch) {
      // A mono plugin feeds both sides.
      const int source = outputs >= 2 ? ch : 0;
      if (ch < 2 && outputs > 0)
        buffer.copyFrom(ch, 0, scratch_, source, 0, numSamples);
      else
        buffer.clear(ch, 0, numSamples);
    }
    for (int output = 2; output <= getBusCount(false); ++output) {
      const BusSpan to = outputSpan(*this, output);
      const BusSpan from = outputSpan(*inner_, output);
      if (to.count != 2 || from.count == 0 || to.first + 2 > buffer.getNumChannels()) continue;
      buffer.copyFrom(to.first, 0, scratch_, from.first, 0, numSamples);
      buffer.copyFrom(to.first + 1, 0, scratch_, from.count > 1 ? from.first + 1 : from.first, 0, numSamples);
    }
  }

  // Editors are opened on the plugin itself (see unwrap), never on the adapter.
  bool hasEditor() const override { return false; }
  juce::AudioProcessorEditor* createEditor() override { return nullptr; }
  int getNumPrograms() override { return inner_->getNumPrograms(); }
  int getCurrentProgram() override { return inner_->getCurrentProgram(); }
  void setCurrentProgram(int index) override { inner_->setCurrentProgram(index); }
  const juce::String getProgramName(int index) override { return inner_->getProgramName(index); }
  void changeProgramName(int index, const juce::String& name) override { inner_->changeProgramName(index, name); }
  void getStateInformation(juce::MemoryBlock& destData) override { inner_->getStateInformation(destData); }
  void setStateInformation(const void* data, int sizeInBytes) override {
    inner_->setStateInformation(data, sizeInBytes);
    followLatency();
  }

 private:
  static BusesProperties busesAround(const juce::AudioProcessor& plugin, bool instrument) {
    const auto stereo = juce::AudioChannelSet::stereo();
    BusesProperties buses;
    if (!instrument) {
      buses.addBus(true, "Input", stereo, true);
      if (hasSidechainInput(plugin)) buses.addBus(true, plugin.getBus(true, 1)->getName(), stereo, false);
    }
    buses.addBus(false, "Output", stereo, true);
    for (int i = 1; i < plugin.getBusCount(false); ++i) buses.addBus(false, plugin.getBus(false, i)->getName(), stereo, false);
    return buses;
  }

  // setLatencySamples does nothing (and tells no listener) when the value is the same.
  void followLatency() { setLatencySamples(inner_->getLatencySamples()); }

  // A plugin announces a new latency through its AudioProcessor (JUCE calls this
  // synchronously from setLatencySamples, on whichever thread the plugin used).
  void audioProcessorChanged(juce::AudioProcessor*, const juce::AudioProcessorListener::ChangeDetails& details) override {
    if (details.latencyChanged) followLatency();
  }
  void audioProcessorParameterChanged(juce::AudioProcessor*, int, float) override {}

  std::unique_ptr<juce::AudioProcessor> inner_;
  juce::AudioBuffer<float> scratch_;
};

}  // namespace maxdaw
