#include "engine/io/ProcessorPreparer.h"

namespace maxdaw {

bool ProcessorPreparer::prepare(const std::shared_ptr<juce::AudioProcessor>& processor, double sampleRate,
                                int blockSize, bool offline, bool force) {
  if (processor == nullptr) return false;
  const auto known = prepared_.find(processor.get());
  // The address of a destroyed processor may be reused: the weak_ptr tells them apart.
  const bool wasPrepared = known != prepared_.end() && known->second.lock() == processor;
  if (wasPrepared && !force && processor->getSampleRate() == sampleRate && processor->getBlockSize() == blockSize &&
      processor->isNonRealtime() == offline)
    return false;

  const juce::ScopedLock lock(processor->getCallbackLock());
  if (wasPrepared) processor->releaseResources();
  processor->setNonRealtime(offline);
  processor->setRateAndBufferSizeDetails(sampleRate, blockSize);
  processor->prepareToPlay(sampleRate, blockSize);
  processor->reset();
  prepared_[processor.get()] = processor;
  return true;
}

void ProcessorPreparer::prepareAll(const Project& project, PluginInstances& instances, double sampleRate,
                                   int blockSize, bool offline, bool force) {
  project.forEachSlot([&](const PluginSlot& slot) {
    prepare(instances.processorFor(slot.id), sampleRate, blockSize, offline, force);
  });
  for (auto it = prepared_.begin(); it != prepared_.end();)
    it = it->second.expired() ? prepared_.erase(it) : std::next(it);
}

}  // namespace maxdaw
