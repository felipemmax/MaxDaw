#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <juce_audio_processors/juce_audio_processors.h>

#include "core/commands/services/PluginService.h"
#include "core/session/Session.h"
#include "engine/plugins/InstrumentLibrary.h"
#include "engine/plugins/PluginCatalog.h"
#include "engine/plugins/PluginInstances.h"

// The plugin module: catalogue (built-in devices + scanned plugins), the live
// instance of every plugin slot in the project, their state, parameters and editor
// windows, and the instrument library.
//
// Threading: everything is message-thread only (VST3 objects are created, used and
// destroyed on the thread that owns COM and the windows), except scan() and the
// catalogue queries, which may be called from a worker thread.
//
// Lifetime of an instance:
//   * created when its slot appears (sync, or preload from a command that wants the
//     failure reported before the edit is committed);
//   * kept, with whatever the user did in its editor, for as long as the slot is in
//     the project — also across undo/redo that do not remove it;
//   * parked when the slot disappears: its state is captured (and the most recently
//     removed few stay loaded), so undoing the removal brings the same sound back;
//   * state is written to <project>/plugin-state/<slot>.bin by Session::save and read
//     back when the project is opened (PluginStateStore).

namespace maxdaw {

class PluginEditorWindow;

class PluginHost final : public PluginService,
                         public PluginInstances,
                         private Session::Listener,
                         private PluginStateStore {
 public:
  // `dataDirectory`: where plugin-cache.json and instruments/ live (appDataDirectory()
  // by default; tests pass their own). An empty path keeps both in memory.
  explicit PluginHost(Session& session);
  PluginHost(Session& session, const std::filesystem::path& dataDirectory);
  ~PluginHost() override;

  // --- PluginService ---------------------------------------------------------------
  bool isKnownPlugin(std::string_view pluginId) const override;
  std::vector<std::string> knownPluginIds() const override;
  json describePlugin(std::string_view pluginId) const override;
  std::string programName(std::string_view slotId) const override;
  double settlingSec() const override;

  // --- PluginInstances -------------------------------------------------------------
  std::vector<std::string> sync(const Project& project) override;
  std::shared_ptr<juce::AudioProcessor> processorFor(std::string_view slotId) const override;
  // loadedSec counts from creation or the last state applied; settleSec is what the
  // slot's plugin needs as an instrument (0 for effects and built-in devices): the
  // slot's library entry's "settleSec", else the largest one among the library
  // entries for that plugin, else a short table of known sample players, else 12 s.
  std::optional<Readiness> readiness(std::string_view slotId) const override;

  // --- catalogue -------------------------------------------------------------------
  // Built-in devices first, then scanned plugins (VST3 before VST2).
  std::vector<PluginInfo> plugins() const;
  // Resolves what a caller typed: an exact id, the same ignoring case, or a bare
  // name ("Kontakt 8", "synth"). Throws CommandError E_NOT_FOUND with suggestions.
  PluginInfo requirePlugin(std::string_view requested) const;

  struct ScanOptions {
    std::vector<std::string> paths;  // extra directories; remembered for later scans
    bool rescan = false;
    bool retryFailed = false;
    int timeoutSec = 90;  // per plugin file
    // Optional: fraction 0..1 and what is happening, from the calling thread or a
    // scanning thread (one at a time).
    std::function<void(double fraction, const std::string& message)> progress;
  };
  // Scans new and changed plugin files, each in a child process. May be called from
  // a worker thread. Returns the summary plugin.scan reports, with "skipped":
  // [{file, format, reason, vst3?}] for plugin files this build cannot host (32-bit
  // VST2, or any VST2 when built with MAXDAW_VST2=OFF); vst3 names an installed VST3
  // version.
  json scan(const ScanOptions& options);
  // What the last scan skipped (above), less what this build can host after all (a
  // cache written by a build without VST2 also skipped x64 VST2 plugins).
  std::vector<json> skippedPluginFiles() const;
  PluginCatalog& catalog() { return catalog_; }

  // --- instances -------------------------------------------------------------------
  // A new, unowned processor for a plugin, laid out as stereo (see PluginInstances.h).
  // Throws CommandError E_PLUGIN when it cannot be loaded.
  std::unique_ptr<juce::AudioProcessor> instantiate(const PluginInfo& plugin, double sampleRate, int blockSize) const;

  // Creates the instance for a slot that a command is about to add, optionally with
  // an initial state, so a plugin that fails to load fails the command (and its
  // transaction) instead of leaving a dead slot. Throws CommandError E_PLUGIN.
  void preload(const PluginSlot& slot, const std::vector<std::uint8_t>* initialState = nullptr);

  // The plugin in a slot (never the stereo adapter). Throws E_NOT_FOUND for an
  // unknown slot and E_PLUGIN, with the reason, for one that failed to load.
  juce::AudioProcessor& requireProcessor(std::string_view slotId) const;
  // Empty when the slot is loaded; otherwise why it is not.
  std::string loadError(std::string_view slotId) const;
  // The latency the graph compensates for this slot (the stereo adapter's, which
  // follows the plugin's). Same errors as requireProcessor.
  int latencySamples(std::string_view slotId) const;
  // [{slot, plugin, owner, role, preset?, sidechain?, outputs?, program?, loaded, error?,
  // loadMs?, latencySamples?, settlingSec?, editor?}] for every slot of `project`; program is
  // the plugin's current factory program (programName). settlingSec: seconds until a freshly loaded
  // instrument has settled (an offline render started now waits that long).
  json slotStatus(const Project& project) const;

  std::vector<std::uint8_t> stateOf(std::string_view slotId) const;
  void setStateOf(std::string_view slotId, const std::vector<std::uint8_t>& state);

  // A VST3 plugin hands parameter and program changes made by the host
  // (plugin.setParam, plugin.setProgram) to its audio processor only in its next
  // process call, and its saved state and the values the processor derives (a
  // program's parameters) come from that processor. While nothing plays no process
  // call comes, so this makes an empty one (0 samples: the VST3 way of flushing
  // parameters) under the processor's callback lock. No-op for other formats and
  // unprepared plugins. Message thread.
  void flushParameters(std::string_view slotId) const;

  // --- editor windows --------------------------------------------------------------
  // {slot, title, width, height, generic?, alreadyOpen?}
  json showEditor(std::string_view slotId);
  bool closeEditor(std::string_view slotId);
  bool isEditorOpen(std::string_view slotId) const;
  // PNG of the open editor window. Throws E_STATE when it is not open.
  json screenshotEditor(std::string_view slotId, const std::filesystem::path& file);
  void setEditorsEnabled(bool enabled) override;

  InstrumentLibrary& instruments() { return instruments_; }
  Session& session() { return session_; }

 private:
  struct Instance;
  struct Parked;

  void projectChanged(const ChangeSet& changes, const Project& before) override;
  std::optional<std::vector<std::uint8_t>> captureState(const PluginSlot& slot) override;
  void restoreState(const PluginSlot& slot, const std::vector<std::uint8_t>& state) override;

  std::optional<PluginInfo> findPlugin(std::string_view requested, std::string* whyNot) const;
  std::unique_ptr<Instance> create(const PluginSlot& slot, const std::vector<std::uint8_t>* explicitState, bool throwOnFailure);
  void park(std::unique_ptr<Instance> instance);
  void dropEverything();
  Instance* find(std::string_view slotId) const;
  Instance& requireLoaded(std::string_view slotId) const;
  static void applyState(Instance& instance, const std::vector<std::uint8_t>& state);
  // kReloadProgramAfterState plugins only (see PluginHost.cpp): switch the program
  // away and back, then apply `state` again. reloadProgramLater does it once the new
  // instance has been prepared.
  static void reloadProgram(Instance& instance, const std::vector<std::uint8_t>& state);
  void reloadProgramLater(const Instance& instance, const std::vector<std::uint8_t>& state);
  double settleSecOf(const PluginSlot& slot) const;
  static std::vector<std::uint8_t> readState(Instance& instance);
  static void flush(Instance& instance);

  Session& session_;
  PluginCatalog catalog_;
  InstrumentLibrary instruments_;
  mutable juce::AudioPluginFormatManager formats_;
  std::map<std::string, std::unique_ptr<Instance>, std::less<>> instances_;
  std::map<std::string, std::unique_ptr<Parked>, std::less<>> parked_;
  std::deque<std::string> parkedOrder_;  // oldest first
  std::atomic<int> catalogRevision_{0};
  bool editorsEnabled_ = true;
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);  // expires with the host (callAsync guard)
};

// What PluginHost::instantiate does, with the caller's format manager (the
// self-test child process has no PluginHost). Message thread only.
std::unique_ptr<juce::AudioProcessor> instantiatePlugin(juce::AudioPluginFormatManager& formats, const PluginInfo& plugin,
                                                        double sampleRate, int blockSize);

// The settle time of a third-party instrument whose library entry sets none: a short
// table of known sample players (BBC Symphony Orchestra 15 s, Kontakt, Komplete
// Kontrol, Essential Keyboards 12 s), else 12 s; 0 for built-in devices.
double knownSettleSec(std::string_view pluginId);

class Engine;
// The engine's plugin module as its concrete type (for the plugin commands).
// Throws CommandError E_UNSUPPORTED when the engine has none.
PluginHost& pluginHost(Engine& engine);

}  // namespace maxdaw
