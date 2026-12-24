#pragma once

#include <map>
#include <memory>

#include <juce_audio_processors/juce_audio_processors.h>

#include "core/model/Project.h"
#include "engine/plugins/PluginBuses.h"
#include "engine/plugins/PluginInstances.h"

namespace maxdaw {

// Keeps the project's processors prepared for the sample rate, block size,
// realtime/offline mode and extra buses (sidechain input, extra outputs) they are about
// to run with. The graph owner is the only caller
// of prepareToPlay / releaseResources / setNonRealtime / reset (PluginInstances.h),
// and this is where it does so. Message thread only.
//
// Preparing takes the processor's callback lock, so a realtime block that is running
// the processor at that moment finishes first and later blocks skip it until the
// lock is free again.
class ProcessorPreparer {
 public:
  // Prepares the processor when its settings differ (or `force`); true when it did.
  bool prepare(const std::shared_ptr<juce::AudioProcessor>& processor, double sampleRate, int blockSize, bool offline,
               bool force = false, const BusRequest& buses = {});
  // Every slot of `project` that has a live instance.
  void prepareAll(const Project& project, PluginInstances& instances, double sampleRate, int blockSize, bool offline,
                  bool force = false);

 private:
  struct Prepared {
    std::weak_ptr<juce::AudioProcessor> processor;
    BusRequest buses;  // as asked for: a plugin that refused is not asked again for the same
  };
  std::map<juce::AudioProcessor*, Prepared> prepared_;
};

}  // namespace maxdaw
