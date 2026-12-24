#include "engine/io/ProcessorPreparer.h"

namespace maxdaw {

bool ProcessorPreparer::prepare(const std::shared_ptr<juce::AudioProcessor>& processor, double sampleRate,
                                int blockSize, bool offline, bool force, const BusRequest& buses) {
  if (processor == nullptr) return false;
  const auto known = prepared_.find(processor.get());
  // The address of a destroyed processor may be reused: the weak_ptr tells them apart.
  const bool wasPrepared = known != prepared_.end() && known->second.processor.lock() == processor;
  const bool rewire = wasPrepared ? known->second.buses != buses : !busesMatch(*processor, buses);
  if (wasPrepared && !force && !rewire && processor->getSampleRate() == sampleRate && processor->getBlockSize() == blockSize &&
      processor->isNonRealtime() == offline)
    return false;

  const juce::ScopedLock lock(processor->getCallbackLock());
  // Buses can only change while the plugin is not active.
  if (wasPrepared || rewire) processor->releaseResources();
  if (rewire) applyBusRequest(*processor, buses);
  processor->setNonRealtime(offline);
  processor->setRateAndBufferSizeDetails(sampleRate, blockSize);
  processor->prepareToPlay(sampleRate, blockSize);
  processor->reset();
  prepared_[processor.get()] = {processor, buses};
  return true;
}

void ProcessorPreparer::prepareAll(const Project& project, PluginInstances& instances, double sampleRate,
                                   int blockSize, bool offline, bool force) {
  project.forEachSlot([&](const PluginSlot& slot) {
    prepare(instances.processorFor(slot.id), sampleRate, blockSize, offline, force, busRequestOf(slot));
  });
  for (auto it = prepared_.begin(); it != prepared_.end();)
    it = it->second.processor.expired() ? prepared_.erase(it) : std::next(it);
}

}  // namespace maxdaw
