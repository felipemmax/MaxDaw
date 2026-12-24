#pragma once

#include <string>
#include <vector>

#include <juce_audio_processors/juce_audio_processors.h>

#include "core/model/Project.h"

// The buses of a plugin beyond stereo in and stereo out: the sidechain input of an
// effect and the extra outputs of an instrument. They are off unless a slot routes
// them (PluginSlot::sidechain / outputs), so a project without such routes runs its
// plugins exactly as laid out when they were loaded.
//
// Outputs are numbered as people count them: output 1 is the main output bus, output
// n is output bus n - 1. The sidechain is the first input bus after the main one.
//
// Works on what PluginInstances::processorFor returns; a StereoAdapter opens the bus
// on the plugin inside it as well.

namespace maxdaw {

// The extra buses a slot asks for.
struct BusRequest {
  bool sidechain = false;
  std::vector<int> outputs;  // extra output numbers (>= 2), ascending
  bool operator==(const BusRequest&) const = default;
};
BusRequest busRequestOf(const PluginSlot& slot);

// Where a bus sits in the processor's processBlock buffer; count 0 = no such bus, or
// it is off. Does not allocate or lock: the audio thread uses these too.
struct BusSpan {
  int first = 0;
  int count = 0;
  bool operator==(const BusSpan&) const = default;
};
BusSpan sidechainSpan(const juce::AudioProcessor& processor);
BusSpan outputSpan(const juce::AudioProcessor& processor, int output);

// Channels the processor's processBlock buffer needs.
int processChannels(const juce::AudioProcessor& processor);

// True when exactly the requested extra buses are on.
bool busesMatch(const juce::AudioProcessor& processor, const BusRequest& request);

// Turns the requested extra buses on and the others off, as far as the plugin lets
// itself be laid out (compare with busesMatch, sidechainSpan and outputSpan after it).
// The main buses keep their layout. The caller holds the processor's callback lock and
// has released its resources; the processor must be prepared again afterwards.
void applyBusRequest(juce::AudioProcessor& processor, const BusRequest& request);

// What a plugin offers, for commands and menus.
struct PluginOutput {
  int number = 1;
  std::string name;
  int channels = 2;
};
std::vector<PluginOutput> pluginOutputs(const juce::AudioProcessor& processor);
bool hasSidechainInput(const juce::AudioProcessor& processor);

}  // namespace maxdaw
