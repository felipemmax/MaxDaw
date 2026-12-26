#pragma once

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <juce_audio_processors/juce_audio_processors.h>

#include "core/model/Project.h"

// The seam between the plugin module (which owns plugin instances) and the playback
// graph / renderer (which run them). Implemented by the plugin module; the object
// returned by createPluginModule() also implements this interface.
//
// Division of responsibility:
//   plugin module  creates instances for the project's slots, restores and captures
//                  their state, exposes parameters, opens editor windows.
//   graph/render   decides sample rate, block size and realtime/offline mode, and is
//                  the ONLY caller of prepareToPlay / releaseResources /
//                  setNonRealtime / processBlock / reset on the processors, and
//                  the one that turns their extra buses on and off (PluginBuses.h).
//                  One exception: before reading a VST3 plugin's state (and after
//                  plugin.setParam / plugin.setProgram) the plugin module makes a
//                  0-sample processBlock call, the VST3 parameter flush, holding the
//                  processor's callback lock like every other caller does.
//
// Threading: every method is message-thread only. The returned processors are then
// used by whichever thread is currently processing (audio callback or render
// worker); a compiled graph keeps its shared_ptrs, so a processor stays alive for as
// long as any graph that references it, even after its slot was removed.

namespace maxdaw {

class Engine;

class PluginInstances {
 public:
  virtual ~PluginInstances() = default;

  // Makes the live instances match `project`: instantiates plugins for new slots
  // (built-in, VST3, ...) and restores their saved state, drops instances whose slot
  // is gone. Instrument, track FX and master FX slots are all covered. Returns the
  // ids of slots that could not be loaded (missing plugin, crash on load); those
  // slots have no processor and the graph treats them as silent / pass-through.
  // Called by the graph owner before it compiles a new graph.
  virtual std::vector<std::string> sync(const Project& project) = 0;

  // The processor for a slot id, or nullptr when the slot has no live instance.
  // Processors are stereo-out: the main output bus is laid out as stereo. Sidechain
  // inputs and extra output buses come disabled; ProcessorPreparer enables the ones the
  // project routes. Instruments accept MIDI.
  virtual std::shared_ptr<juce::AudioProcessor> processorFor(std::string_view slotId) const = 0;

  // How long a slot's instance has been loaded, and how long it needs to be before
  // it plays every note. Sample players (BBC Symphony Orchestra, Kontakt, Komplete
  // Kontrol) report ready while they still stream their samples in on background
  // threads: what is played before then comes out silent or with notes missing. The
  // renderer pre-rolls until every instrument has had its time (Renderer.h).
  struct Readiness {
    double loadedSec = 0;  // since the instance was created or its state last replaced
    double settleSec = 0;  // what it needs; 0 = plays at once
  };
  // nullopt when the slot has no live instance or the implementation does not know.
  virtual std::optional<Readiness> readiness(std::string_view slotId) const {
    static_cast<void>(slotId);
    return std::nullopt;
  }

  // While false, open plugin windows (and those opened meanwhile) take no mouse or
  // keyboard input: an export plays the live plugins, and a knob turned in one would go
  // into the file. The renderer turns it off and back on.
  virtual void setEditorsEnabled(bool enabled) { static_cast<void>(enabled); }
};

// Defined by the plugin module. Throws CommandError E_UNSUPPORTED when the engine
// has no plugin module.
PluginInstances& pluginInstances(Engine& engine);

}  // namespace maxdaw
