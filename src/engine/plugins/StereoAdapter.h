#pragma once

#include <memory>

#include <juce_audio_processors/juce_audio_processors.h>

// PluginInstances promises the graph stereo processors. Nearly every plugin can be
// laid out that way (main output stereo, other buses off). For the few that cannot
// (mono-only output, an input bus that will not switch off), this wrapper presents
// a plain stereo processor and does the channel mapping around the real one.

namespace maxdaw {

class StereoAdapter final : public juce::AudioProcessor {
 public:
  StereoAdapter(std::unique_ptr<juce::AudioProcessor> inner, bool instrument)
      : juce::AudioProcessor(instrument ? BusesProperties().withOutput("Output", juce::AudioChannelSet::stereo(), true)
                                        : BusesProperties()
                                              .withInput("Input", juce::AudioChannelSet::stereo(), true)
                                              .withOutput("Output", juce::AudioChannelSet::stereo(), true)),
        inner_(std::move(inner)) {}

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
    return layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
  }

  void prepareToPlay(double sampleRate, int samplesPerBlock) override {
    inner_->setRateAndBufferSizeDetails(sampleRate, samplesPerBlock);
    inner_->prepareToPlay(sampleRate, samplesPerBlock);
    const int channels = juce::jmax(2, inner_->getTotalNumInputChannels(), inner_->getTotalNumOutputChannels());
    scratch_.setSize(channels, juce::jmax(samplesPerBlock, 16));
    setLatencySamples(inner_->getLatencySamples());
  }
  void releaseResources() override { inner_->releaseResources(); }
  void reset() override { inner_->reset(); }
  void setNonRealtime(bool offline) noexcept override {
    juce::AudioProcessor::setNonRealtime(offline);
    inner_->setNonRealtime(offline);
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
  void setStateInformation(const void* data, int sizeInBytes) override { inner_->setStateInformation(data, sizeInBytes); }

 private:
  std::unique_ptr<juce::AudioProcessor> inner_;
  juce::AudioBuffer<float> scratch_;
};

}  // namespace maxdaw
