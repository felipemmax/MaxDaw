#include "engine/plugins/PluginBuses.h"

#include <algorithm>

#include "engine/plugins/StereoAdapter.h"

namespace maxdaw {

namespace {

constexpr int kSidechainBus = 1;

BusSpan spanOf(const juce::AudioProcessor& processor, bool input, int bus) {
  if (bus < 0 || bus >= processor.getBusCount(input)) return {};
  const int channels = processor.getChannelCountOfBus(input, bus);
  if (channels <= 0) return {};
  return {processor.getChannelIndexInProcessBlockBuffer(input, bus, 0), channels};
}

struct WantedBus {
  bool input = false;
  int index = 0;
};

std::vector<WantedBus> wantedBuses(const BusRequest& request) {
  std::vector<WantedBus> wanted;
  if (request.sidechain) wanted.push_back({true, kSidechainBus});
  for (const int output : request.outputs) wanted.push_back({false, output - 1});
  return wanted;
}

bool isWanted(const std::vector<WantedBus>& wanted, bool input, int index) {
  return std::any_of(wanted.begin(), wanted.end(),
                     [&](const WantedBus& bus) { return bus.input == input && bus.index == index; });
}

bool isEnabled(const juce::AudioProcessor& processor, const WantedBus& bus) {
  return spanOf(processor, bus.input, bus.index).count > 0;
}

// The layouts to try for a bus that is off, the plugin's own first: some plugins have
// mono outputs next to stereo ones and accept nothing else.
std::vector<juce::AudioChannelSet> layoutsFor(const juce::AudioProcessor& processor, const WantedBus& wanted) {
  std::vector<juce::AudioChannelSet> layouts;
  if (const auto* bus = processor.getBus(wanted.input, wanted.index)) {
    for (const auto& own : {bus->getLastEnabledLayout(), bus->getDefaultLayout()})
      if (!own.isDisabled() && std::find(layouts.begin(), layouts.end(), own) == layouts.end()) layouts.push_back(own);
  }
  for (const auto& common : {juce::AudioChannelSet::stereo(), juce::AudioChannelSet::mono()})
    if (std::find(layouts.begin(), layouts.end(), common) == layouts.end()) layouts.push_back(common);
  return layouts;
}

void openBuses(juce::AudioProcessor& processor, const std::vector<WantedBus>& wanted) {
  // All at once: the way hosts usually ask.
  auto layout = processor.getBusesLayout();
  for (const bool input : {true, false}) {
    auto& buses = input ? layout.inputBuses : layout.outputBuses;
    for (int i = 1; i < buses.size(); ++i)
      if (!isWanted(wanted, input, i)) buses.getReference(i) = juce::AudioChannelSet::disabled();
  }
  const auto withoutExtras = layout;
  for (const auto& bus : wanted) {
    auto& buses = bus.input ? layout.inputBuses : layout.outputBuses;
    if (bus.index < buses.size() && buses.getReference(bus.index).isDisabled())
      buses.getReference(bus.index) = layoutsFor(processor, bus).front();
  }
  if (processor.setBusesLayout(layout)) return;

  // One by one: a bus the plugin refuses does not keep the others from working. A
  // plugin that cannot turn buses off (VST2) keeps them; nobody reads them.
  processor.setBusesLayout(withoutExtras);
  for (const auto& bus : wanted) {
    if (bus.index >= processor.getBusCount(bus.input) || isEnabled(processor, bus)) continue;
    for (const auto& candidate : layoutsFor(processor, bus)) {
      auto single = processor.getBusesLayout();
      (bus.input ? single.inputBuses : single.outputBuses).getReference(bus.index) = candidate;
      if (processor.setBusesLayout(single)) break;
    }
  }
}

}  // namespace

BusRequest busRequestOf(const PluginSlot& slot) {
  BusRequest request;
  request.sidechain = !slot.sidechain.empty();
  for (const auto& route : slot.outputs)
    if (route.output >= 2) request.outputs.push_back(route.output);
  std::sort(request.outputs.begin(), request.outputs.end());
  request.outputs.erase(std::unique(request.outputs.begin(), request.outputs.end()), request.outputs.end());
  return request;
}

BusSpan sidechainSpan(const juce::AudioProcessor& processor) { return spanOf(processor, true, kSidechainBus); }

BusSpan outputSpan(const juce::AudioProcessor& processor, int output) { return spanOf(processor, false, output - 1); }

int processChannels(const juce::AudioProcessor& processor) {
  return std::max(processor.getTotalNumInputChannels(), processor.getTotalNumOutputChannels());
}

bool busesMatch(const juce::AudioProcessor& processor, const BusRequest& request) {
  const auto wanted = wantedBuses(request);
  for (const bool input : {true, false})
    for (int i = 1; i < processor.getBusCount(input); ++i)
      if (isEnabled(processor, {input, i}) != isWanted(wanted, input, i)) return false;
  return std::all_of(wanted.begin(), wanted.end(), [&](const WantedBus& bus) { return isEnabled(processor, bus); });
}

void applyBusRequest(juce::AudioProcessor& processor, const BusRequest& request) {
  auto wanted = wantedBuses(request);
  if (auto* adapter = dynamic_cast<StereoAdapter*>(&processor)) {
    // The adapter shows a bus only when the plugin inside really has it on.
    openBuses(adapter->inner(), wanted);
    wanted.erase(std::remove_if(wanted.begin(), wanted.end(),
                                [&](const WantedBus& bus) { return !isEnabled(adapter->inner(), bus); }),
                 wanted.end());
  }
  openBuses(processor, wanted);
}

std::vector<PluginOutput> pluginOutputs(const juce::AudioProcessor& processor) {
  std::vector<PluginOutput> outputs;
  for (int i = 0; i < processor.getBusCount(false); ++i) {
    const auto* bus = processor.getBus(false, i);
    outputs.push_back({i + 1, bus->getName().toStdString(), bus->getLastEnabledLayout().size()});
  }
  return outputs;
}

bool hasSidechainInput(const juce::AudioProcessor& processor) { return processor.getBusCount(true) > kSidechainBus; }

}  // namespace maxdaw
