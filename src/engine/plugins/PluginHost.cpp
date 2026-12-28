#include "engine/plugins/PluginHost.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <thread>

#include "core/commands/CommandError.h"
#include "core/util/AppPaths.h"
#include "core/util/Files.h"
#include "engine/devices/BuiltinDevice.h"
#include "engine/devices/Devices.h"
#include "engine/plugins/PluginEditorWindow.h"
#include "engine/plugins/PluginPlayHead.h"
#include "engine/plugins/PluginScanner.h"
#include "engine/plugins/StereoAdapter.h"

namespace maxdaw {

namespace {

constexpr const char* kBuiltinPrefix = "builtin:";
constexpr int kInitialBlockSize = 512;
constexpr std::size_t kMaxParkedLive = 4;     // removed plugins kept loaded for a quick undo
constexpr std::size_t kMaxParkedStates = 64;  // removed plugins whose state is remembered

// Settle policy (see PluginInstances::readiness and Renderer.h): seconds a freshly
// loaded third-party instrument needs before it plays every note, unless the slot's
// library entry, or any library entry for its plugin, sets "settleSec". Sample
// players keep streaming samples in after they report ready; BBC Symphony
// Orchestra needs about 10 s of processing, Kontakt-based players a few seconds per
// gigabyte. Built-in devices and effects need nothing.
constexpr double kDefaultInstrumentSettleSec = 12.0;
constexpr double kMaxSettleSec = 60.0;
struct KnownSettle {
  const char* name;  // lower case, found anywhere in the plugin id
  double seconds;
};
constexpr KnownSettle kKnownSettle[] = {
    {"bbc symphony orchestra", 15.0},  // a whole orchestra; ~10 s measured, with margin
    {"kontakt", 12.0},
    {"komplete kontrol", 12.0},
    {"essential keyboards", 12.0},
};

// Plugins that load a patch only when their program parameter changes. A state
// restored into a fresh instance names the program it was saved on, which is already
// the current one, so nothing loads: the plugin stays silent and its parameters read
// "-" (Hype). For these the program is switched away and back once the instance can
// process, and the state applied again so the edits made on top of the program stay.
// Plugin names, lower case, matched exactly (after the "vst3:" prefix).
constexpr const char* kReloadProgramAfterState[] = {"hype"};

std::string utf8(const juce::String& text) { return text.toStdString(); }
juce::String fromUtf8(std::string_view text) { return juce::String::fromUTF8(text.data(), static_cast<int>(text.size())); }

std::string lower(std::string_view text) { return utf8(fromUtf8(text).toLowerCase()); }

bool reloadsProgramAfterState(std::string_view pluginId) {
  const std::string id = lower(pluginId);
  const auto colon = id.find(':');
  const std::string name = colon == std::string::npos ? id : id.substr(colon + 1);
  return std::any_of(std::begin(kReloadProgramAfterState), std::end(kReloadProgramAfterState),
                     [&](const char* known) { return name == known; });
}

std::uint64_t hashOf(const std::vector<std::uint8_t>& bytes) {
  std::uint64_t hash = 1469598103934665603ull;  // FNV-1a
  for (const auto byte : bytes) {
    hash ^= byte;
    hash *= 1099511628211ull;
  }
  return hash ^ (static_cast<std::uint64_t>(bytes.size()) << 1);
}

// Plugins are COM objects with windows: they must die on the message thread even
// when the last reference is dropped by an audio or render thread.
void deleteOnMessageThread(juce::AudioProcessor* processor) {
  auto* messages = juce::MessageManager::getInstanceWithoutCreating();
  if (messages == nullptr || messages->isThisTheMessageThread() || !juce::MessageManager::callAsync([processor] { delete processor; }))
    delete processor;
}

std::string noteName(int midi) {
  static const char* names[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
  return std::string(names[midi % 12]) + std::to_string(midi / 12 - 1);
}

PluginInfo builtinInfo(const devices::DeviceInfo& device) {
  PluginInfo info;
  info.id = kBuiltinPrefix + device.name;
  info.name = device.displayName;
  info.vendor = "MaxDaw";
  info.format = "builtin";
  info.category = device.instrument ? "Instrument" : "Fx";
  info.description = device.description;
  info.instrument = device.instrument;
  return info;
}

json infoToJson(const PluginInfo& info) {
  json j = {{"id", info.id}, {"name", info.name}, {"vendor", info.vendor},
            {"kind", info.instrument ? "instrument" : "effect"}, {"format", info.format}};
  if (!info.category.empty()) j["category"] = info.category;
  if (!info.version.empty()) j["version"] = info.version;
  if (!info.file.empty()) j["file"] = info.file;
  if (!info.description.empty()) j["description"] = info.description;
  if (!info.vst3.empty()) j["vst3"] = info.vst3;
  return j;
}

// The library is never empty: every program of the built-in synth and drum kit is
// an instrument an agent can pick by name.
std::vector<InstrumentPreset> builtInInstruments() {
  std::vector<InstrumentPreset> presets;
  for (const char* deviceName : {"synth", "drums"}) {
    const auto device = devices::createBuiltinDevice(deviceName);
    if (device == nullptr) continue;
    const bool drums = std::string(deviceName) == "drums";
    const auto& programs = device->programs();
    for (std::size_t i = 0; i < programs.size(); ++i) {
      const auto& program = programs[i];
      InstrumentPreset preset;
      preset.meta = {{"name", program.name},
                     {"plugin", std::string(kBuiltinPrefix) + deviceName},
                     {"category", drums ? "drums" : "synth"},
                     {"tags", program.tags},
                     {"description", program.description},
                     {"range", {{"low", noteName(program.rangeLow)}, {"high", noteName(program.rangeHigh)}}},
                     {"notes", std::string("Built-in ") + deviceName + " program " + std::to_string(i) +
                                   "; shape it further with plugin.params / plugin.setParam."}};
      if (drums) {
        json map = json::object();
        for (const auto& note : devices::drumNotes()) map[std::to_string(note.note)] = note.name;
        preset.meta["drumMap"] = std::move(map);
      }
      const std::string state = json{{"device", deviceName}, {"program", static_cast<int>(i)}}.dump();
      preset.state.assign(state.begin(), state.end());
      presets.push_back(std::move(preset));
    }
  }
  return presets;
}

// The id of an installed VST3 plugin with the same name as a VST2 file, or "".
std::string vst3VersionOf(const std::string& vst2File, const std::vector<PluginInfo>& installed) {
  const std::string wanted = comparablePluginName(files::toUtf8(files::fromUtf8(vst2File).stem()));
  if (wanted.empty()) return {};
  for (const auto& plugin : installed)
    if (plugin.format == "vst3" && comparablePluginName(plugin.name) == wanted) return plugin.id;
  return {};
}

// Main output stereo, every other bus off (PluginBuses.h turns on what the project
// routes); effects keep a stereo main input.
// Returns false when the plugin refuses, in which case it gets a StereoAdapter.
bool layOutAsStereo(juce::AudioProcessor& processor, bool instrument) {
  const auto stereo = juce::AudioChannelSet::stereo();
  auto layout = processor.getBusesLayout();
  for (int i = 0; i < layout.outputBuses.size(); ++i)
    layout.outputBuses.getReference(i) = i == 0 ? stereo : juce::AudioChannelSet::disabled();
  for (int i = 0; i < layout.inputBuses.size(); ++i)
    layout.inputBuses.getReference(i) = i == 0 && !instrument ? stereo : juce::AudioChannelSet::disabled();
  if (!processor.setBusesLayout(layout)) {
    // Piece by piece: some plugins accept the parts but not the whole request.
    processor.disableNonMainBuses();
    if (processor.getBusCount(false) > 0) processor.setChannelLayoutOfBus(false, 0, stereo);
    if (processor.getBusCount(true) > 0) {
      if (instrument) {
        if (auto* bus = processor.getBus(true, 0)) bus->enable(false);
      } else {
        processor.setChannelLayoutOfBus(true, 0, stereo);
      }
    }
  }
  const int inputs = processor.getTotalNumInputChannels();
  return processor.getTotalNumOutputChannels() == 2 && (inputs == 0 || inputs == 2);
}

}  // namespace

struct PluginHost::Instance {
  Instance() {
    static std::atomic<std::uint64_t> next{1};
    serial = next++;
  }
  std::uint64_t serial = 0;  // tells a later instance in the same slot apart
  std::string slotId;
  std::string plugin;  // PluginSlot::plugin as written in the project
  std::shared_ptr<juce::AudioProcessor> processor;  // what the graph runs
  juce::AudioProcessor* inner = nullptr;            // the plugin itself
  std::string error;                                // why it is not loaded
  int failedAtRevision = -1;                        // catalogue revision of the failed attempt
  std::uint64_t stateHash = 0;                      // last state applied or captured
  bool hasStateHash = false;
  double loadMs = 0;
  // When it was created or got a new state (a sample player then loads samples).
  std::chrono::steady_clock::time_point loadedAt = std::chrono::steady_clock::now();
  std::unique_ptr<PluginEditorWindow> window;
};

struct PluginHost::Parked {
  std::string plugin;
  std::vector<std::uint8_t> state;
  std::unique_ptr<Instance> live;  // only for the most recently removed
};

PluginHost::PluginHost(Session& session) : PluginHost(session, appDataDirectory()) {}

PluginHost::PluginHost(Session& session, const std::filesystem::path& dataDirectory)
    : session_(session),
      catalog_(dataDirectory.empty() ? std::filesystem::path() : dataDirectory / "plugin-cache.json"),
      instruments_(dataDirectory.empty() ? std::filesystem::path() : dataDirectory / "instruments", builtInInstruments()) {
  for (const auto& format : hostedPluginFormats()) formats_.addFormat(createPluginFormat(format));
  catalog_.load();
  session_.addListener(this);
  session_.setPluginStateStore(this);
  sync(session_.project());
}

PluginHost::~PluginHost() {
  session_.setPluginStateStore(nullptr);
  session_.removeListener(this);
  dropEverything();
}

// --- catalogue ---------------------------------------------------------------------

std::vector<PluginInfo> PluginHost::plugins() const {
  std::vector<PluginInfo> all;
  for (const auto& device : devices::builtinDevices()) all.push_back(builtinInfo(device));
  for (auto& info : catalog_.plugins()) all.push_back(std::move(info));
  return all;
}

std::optional<PluginInfo> PluginHost::findPlugin(std::string_view requested, std::string* whyNot) const {
  const auto all = plugins();
  for (const auto& info : all)
    if (info.id == requested) return info;
  const std::string wanted = lower(requested);
  for (const auto& info : all)
    if (lower(info.id) == wanted) return info;

  // "vst3:Name" where several plugins share the name: the caller must say which.
  std::vector<const PluginInfo*> sameName;
  for (const auto& info : all) {
    const auto hash = info.id.find('#');
    if (hash != std::string::npos && lower(info.id.substr(0, hash)) == wanted) sameName.push_back(&info);
  }
  if (sameName.size() == 1) return *sameName.front();
  if (sameName.size() > 1) {
    if (whyNot != nullptr) {
      *whyNot = "Several plugins are called that; use one of:";
      for (const auto* info : sameName) *whyNot += " " + info->id;
    }
    return std::nullopt;
  }

  // A bare name: built-in device name ("synth"), then scanned names (VST3 first).
  for (const auto& info : all)
    if (info.format == "builtin" && lower(info.id.substr(std::string(kBuiltinPrefix).size())) == wanted) return info;
  for (const auto& info : all)
    if (lower(info.name) == wanted) return info;
  return std::nullopt;
}

PluginInfo PluginHost::requirePlugin(std::string_view requested) const {
  std::string whyNot;
  if (auto found = findPlugin(requested, &whyNot)) return *found;
  if (whyNot.empty()) {
    // Suggest ids that contain what was asked for (without its format prefix).
    std::string needle = lower(requested);
    if (const auto colon = needle.find(':'); colon != std::string::npos) needle = needle.substr(colon + 1);
    const auto all = plugins();
    int shown = 0;
    bool anyScanned = false;
    for (const auto& info : all) {
      anyScanned = anyScanned || info.format != "builtin";
      if (needle.empty() || lower(info.id).find(needle) == std::string::npos || shown >= 8) continue;
      whyNot += (shown++ == 0 ? "Did you mean: " : ", ") + info.id;
    }
    if (shown > 0)
      whyNot += "?";
    else if (!anyScanned)
      whyNot = "No third-party plugins are known yet: run plugin.scan, then plugin.list.";
    else
      whyNot = "See plugin.list (plugin.scan picks up newly installed plugins).";
  }
  throw CommandError(errc::notFound, "Unknown plugin '" + std::string(requested) + "'", whyNot);
}

bool PluginHost::isKnownPlugin(std::string_view pluginId) const { return findPlugin(pluginId, nullptr).has_value(); }

std::vector<std::string> PluginHost::knownPluginIds() const {
  std::vector<std::string> ids;
  for (const auto& info : plugins()) ids.push_back(info.id);
  return ids;
}

json PluginHost::describePlugin(std::string_view pluginId) const { return infoToJson(requirePlugin(pluginId)); }

json PluginHost::scan(const ScanOptions& options) {
  const juce::File scanner = pluginScannerExecutable();
  if (!scanner.existsAsFile())
    throw CommandError(errc::unsupported, "Plugins are scanned by maxdaw-host, which was not found next to this program",
                       "Run plugin.scan through the host (the maxdaw CLI starts one).");
  for (const auto& path : options.paths)
    if (!juce::File(fromUtf8(path)).isDirectory())
      throw CommandError(errc::notFound, "No directory at " + path, "paths lists extra directories to search for plugins.");
  catalog_.addExtraPaths(options.paths);

  const auto report = [&](double fraction, const std::string& message) {
    if (options.progress) options.progress(fraction, message);
  };
  const auto started = std::chrono::steady_clock::now();
  report(0.0, "looking for plugin files");
  const auto found = findPluginFiles(catalog_.extraPaths());
  PluginCatalog::UpdateOptions update;
  update.rescan = options.rescan;
  update.retryFailed = options.retryFailed;
  // Scanning is mostly waiting for plugins to load; a few at a time is quicker
  // without starving the machine.
  update.parallelism = std::clamp(static_cast<int>(std::thread::hardware_concurrency()) / 2, 1, 4);
  const int timeoutMs = std::max(5, options.timeoutSec) * 1000;
  const auto summary = catalog_.update(
      found, [&](const PluginCandidate& candidate) { return scanPluginInChildProcess(scanner, candidate, timeoutMs); },
      stampPluginFile, update, [&](const PluginCandidate& candidate, const ScanResult& scanned, int done, int total) {
        const std::string name = files::toUtf8(files::fromUtf8(candidate.file).filename());
        report(0.05 + 0.9 * done / std::max(1, total), (scanned.ok ? "scanned " : "failed ") + name + " (" +
                                                             std::to_string(done) + " of " + std::to_string(total) + ")");
      });
  ++catalogRevision_;

  // Files of formats this build cannot host are reported, not silently ignored.
  report(0.95, "looking for VST2 plugins");
  std::vector<json> skipped = findUnhostedPluginFiles(catalog_.extraPaths());
  const auto installed = catalog_.plugins();
  for (auto& item : skipped) {
    const std::string vst3 = vst3VersionOf(item.value("file", std::string()), installed);
    if (!vst3.empty()) item["vst3"] = vst3;
  }
  catalog_.setSkipped(skipped);

  const auto elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
  json result = {{"files", summary.files},   {"scanned", summary.scanned}, {"cached", summary.cached},
                 {"plugins", summary.plugins}, {"failed", summary.failed},   {"seconds", std::round(elapsed * 10.0) / 10.0},
                 {"formats", hostedPluginFormats()}};
  if (summary.removed > 0) result["removed"] = summary.removed;
  if (!summary.failures.empty()) result["failures"] = summary.failures;
  if (!skipped.empty()) result["skipped"] = std::move(skipped);
  report(1.0, "done");
  return result;
}

std::vector<json> PluginHost::skippedPluginFiles() const {
  const auto hosted = hostedPluginFormats();
  std::vector<json> result;
  for (auto& item : catalog_.skipped()) {
    const std::string format = item.value("format", std::string());
    // A cache written by a build without VST2 skipped x64 VST2 plugins too; this build
    // scans those, and only other processors' binaries stay skipped.
    if (std::find(hosted.begin(), hosted.end(), format) != hosted.end() &&
        (format != "vst2" || inspectVst2Binary(juce::File(fromUtf8(item.value("file", std::string())))) == Vst2Binary::x64))
      continue;
    result.push_back(item);
  }
  return result;
}

// --- instances ---------------------------------------------------------------------

std::unique_ptr<juce::AudioProcessor> PluginHost::instantiate(const PluginInfo& plugin, double sampleRate, int blockSize) const {
  return instantiatePlugin(formats_, plugin, sampleRate, blockSize);
}

std::unique_ptr<juce::AudioProcessor> instantiatePlugin(juce::AudioPluginFormatManager& formats, const PluginInfo& plugin,
                                                        double sampleRate, int blockSize) {
  if (plugin.format == "builtin") {
    auto device = devices::createBuiltinDevice(plugin.id.substr(std::string(kBuiltinPrefix).size()));
    if (device == nullptr) throw CommandError(errc::plugin, "Built-in device " + plugin.id + " is missing from this build");
    device->setRateAndBufferSizeDetails(sampleRate, blockSize);
    return device;
  }

  juce::PluginDescription description;
  const auto xml = juce::parseXML(fromUtf8(plugin.descriptionXml));
  if (xml == nullptr || !description.loadFromXml(*xml))
    throw CommandError(errc::plugin, "The scan record of " + plugin.id + " is unreadable", "Run plugin.scan --rescan.");
  juce::String error;
  std::unique_ptr<juce::AudioPluginInstance> instance = formats.createPluginInstance(description, sampleRate, blockSize, error);
  if (instance == nullptr)
    throw CommandError(errc::plugin, "Could not load " + plugin.id + ": " + (error.isEmpty() ? std::string("the plugin gave no reason") : utf8(error)),
                       "Check that " + plugin.file + " still exists and is licensed; plugin.scan --rescan refreshes the catalogue.");
  instance->setPlayHead(&PluginPlayHead::instance());
  if (layOutAsStereo(*instance, plugin.instrument)) {
    instance->setRateAndBufferSizeDetails(sampleRate, blockSize);
    return instance;
  }
  auto adapter = std::make_unique<StereoAdapter>(std::move(instance), plugin.instrument);
  adapter->setRateAndBufferSizeDetails(sampleRate, blockSize);
  return adapter;
}

void PluginHost::flush(Instance& instance) {
  auto* plugin = dynamic_cast<juce::AudioPluginInstance*>(instance.inner);
  if (plugin == nullptr || plugin->getPluginDescription().pluginFormatName != "VST3") return;
  juce::AudioBuffer<float> empty(std::max({2, plugin->getTotalNumInputChannels(), plugin->getTotalNumOutputChannels()}), 0);
  juce::MidiBuffer midi;
  // The graph holds the same lock while it runs the plugin (PluginInstances.h).
  const juce::ScopedLock lock(instance.processor->getCallbackLock());
  plugin->processBlock(empty, midi);  // does nothing unless the plugin is prepared
}

void PluginHost::flushParameters(std::string_view slotId) const {
  if (Instance* instance = find(slotId); instance != nullptr && instance->inner != nullptr) flush(*instance);
}

std::vector<std::uint8_t> PluginHost::readState(Instance& instance) {
  flush(instance);
  juce::MemoryBlock block;
  instance.inner->getStateInformation(block);
  const auto* data = static_cast<const std::uint8_t*>(block.getData());
  std::vector<std::uint8_t> state(data, data + block.getSize());
  instance.stateHash = hashOf(state);
  instance.hasStateHash = true;
  return state;
}

void PluginHost::applyState(Instance& instance, const std::vector<std::uint8_t>& state) {
  if (state.empty()) return;
  {
    // Whoever is processing this plugin holds the same lock (see PluginInstances.h notes).
    const juce::ScopedLock lock(instance.processor->getCallbackLock());
    instance.inner->setStateInformation(state.data(), static_cast<int>(state.size()));
  }
  instance.stateHash = hashOf(state);
  instance.hasStateHash = true;
  instance.loadedAt = std::chrono::steady_clock::now();
}

void PluginHost::reloadProgram(Instance& instance, const std::vector<std::uint8_t>& state) {
  juce::AudioProcessor* plugin = instance.inner;
  if (plugin == nullptr || state.empty() || !reloadsProgramAfterState(instance.plugin) || plugin->getNumPrograms() < 2) return;
  const int program = plugin->getCurrentProgram();
  plugin->setCurrentProgram(program == 0 ? 1 : 0);
  flush(instance);
  plugin->setCurrentProgram(program);
  flush(instance);
  {
    const juce::ScopedLock lock(instance.processor->getCallbackLock());
    plugin->setStateInformation(state.data(), static_cast<int>(state.size()));
  }
  flush(instance);
}

void PluginHost::reloadProgramLater(const Instance& instance, const std::vector<std::uint8_t>& state) {
  if (!reloadsProgramAfterState(instance.plugin)) return;
  // A new instance is prepared by the graph owner right after sync() (Transport), so
  // the reload runs once that is done: on the message loop, after this message.
  const std::weak_ptr<int> alive = alive_;
  juce::MessageManager::callAsync([this, alive, slot = instance.slotId, serial = instance.serial, state] {
    if (alive.expired()) return;
    if (Instance* current = find(slot); current != nullptr && current->serial == serial) reloadProgram(*current, state);
  });
}

std::unique_ptr<PluginHost::Instance> PluginHost::create(const PluginSlot& slot, const std::vector<std::uint8_t>* explicitState,
                                                         bool throwOnFailure) {
  // Undo of a removal: the parked plugin comes back as it was.
  std::optional<std::vector<std::uint8_t>> state;
  if (const auto parked = parked_.find(slot.id); parked != parked_.end()) {
    std::unique_ptr<Parked> entry = std::move(parked->second);
    parked_.erase(parked);
    parkedOrder_.erase(std::remove(parkedOrder_.begin(), parkedOrder_.end(), slot.id), parkedOrder_.end());
    if (entry->plugin == slot.plugin) {
      if (entry->live != nullptr) return std::move(entry->live);
      state = std::move(entry->state);
    }
  }
  if (!state && explicitState != nullptr) state = *explicitState;
  if (!state) state = session_.readPluginState(slot);

  auto instance = std::make_unique<Instance>();
  instance->slotId = slot.id;
  instance->plugin = slot.plugin;
  const auto started = std::chrono::steady_clock::now();
  try {
    const PluginInfo info = requirePlugin(slot.plugin);
    std::unique_ptr<juce::AudioProcessor> processor = instantiate(info, session_.project().sampleRate, kInitialBlockSize);
    instance->inner = &StereoAdapter::unwrap(*processor);
    instance->processor = std::shared_ptr<juce::AudioProcessor>(processor.release(), deleteOnMessageThread);
    if (state) {
      applyState(*instance, *state);
      reloadProgramLater(*instance, *state);
    }
  } catch (const CommandError& e) {
    if (throwOnFailure) throw;
    instance->processor.reset();
    instance->inner = nullptr;
    instance->error = e.what();
    instance->failedAtRevision = catalogRevision_.load();
  }
  instance->loadedAt = std::chrono::steady_clock::now();
  instance->loadMs = std::chrono::duration<double, std::milli>(instance->loadedAt - started).count();
  return instance;
}

void PluginHost::park(std::unique_ptr<Instance> instance) {
  instance->window.reset();
  if (instance->inner == nullptr) return;  // never loaded: nothing to remember
  auto entry = std::make_unique<Parked>();
  entry->plugin = instance->plugin;
  entry->state = readState(*instance);
  const std::string id = instance->slotId;
  entry->live = std::move(instance);
  parked_[id] = std::move(entry);
  parkedOrder_.erase(std::remove(parkedOrder_.begin(), parkedOrder_.end(), id), parkedOrder_.end());
  parkedOrder_.push_back(id);

  // Only the newest few stay loaded (a sample library can hold gigabytes); older
  // ones are rebuilt from their state if an undo ever reaches them.
  std::size_t live = 0;
  for (auto it = parkedOrder_.rbegin(); it != parkedOrder_.rend(); ++it) {
    auto& parked = parked_[*it];
    if (parked->live != nullptr && ++live > kMaxParkedLive) parked->live.reset();
  }
  while (parkedOrder_.size() > kMaxParkedStates) {
    parked_.erase(parkedOrder_.front());
    parkedOrder_.pop_front();
  }
}

void PluginHost::dropEverything() {
  for (auto& [id, instance] : instances_) instance->window.reset();
  instances_.clear();
  parked_.clear();
  parkedOrder_.clear();
}

std::vector<std::string> PluginHost::sync(const Project& project) {
  std::map<std::string, const PluginSlot*, std::less<>> wanted;
  std::vector<const PluginSlot*> order;
  project.forEachSlot([&](const PluginSlot& slot) {
    if (wanted.emplace(slot.id, &slot).second) order.push_back(&slot);
  });

  for (auto it = instances_.begin(); it != instances_.end();) {
    const auto slot = wanted.find(it->first);
    const bool keep = slot != wanted.end() && slot->second->plugin == it->second->plugin;
    // A slot that failed is tried again once the catalogue has changed (plugin.scan).
    const bool retry = keep && it->second->inner == nullptr && it->second->failedAtRevision != catalogRevision_.load();
    if (keep && !retry) {
      ++it;
      continue;
    }
    std::unique_ptr<Instance> gone = std::move(it->second);
    it = instances_.erase(it);
    park(std::move(gone));
  }

  std::vector<std::string> failed;
  for (const PluginSlot* slot : order) {
    auto found = instances_.find(slot->id);
    if (found == instances_.end()) found = instances_.emplace(slot->id, create(*slot, nullptr, false)).first;
    if (found->second->inner == nullptr) failed.push_back(slot->id);
  }
  return failed;
}

void PluginHost::preload(const PluginSlot& slot, const std::vector<std::uint8_t>* initialState) {
  if (instances_.find(slot.id) != instances_.end()) return;
  instances_.emplace(slot.id, create(slot, initialState, true));
}

std::shared_ptr<juce::AudioProcessor> PluginHost::processorFor(std::string_view slotId) const {
  const Instance* instance = find(slotId);
  return instance != nullptr ? instance->processor : nullptr;
}

std::optional<PluginInstances::Readiness> PluginHost::readiness(std::string_view slotId) const {
  const Instance* instance = find(slotId);
  if (instance == nullptr || instance->inner == nullptr) return std::nullopt;
  Readiness result;
  result.loadedSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - instance->loadedAt).count();
  for (const auto& track : session_.project().tracks)
    if (track.instrument && track.instrument->id == slotId) result.settleSec = settleSecOf(*track.instrument);
  return result;
}

double PluginHost::settlingSec() const {
  double longest = 0;
  for (const auto& track : session_.project().tracks)
    if (track.instrument)
      if (const auto ready = readiness(track.instrument->id)) longest = std::max(longest, ready->settleSec - ready->loadedSec);
  return longest;
}

double PluginHost::settleSecOf(const PluginSlot& slot) const {
  if (slot.plugin.rfind(kBuiltinPrefix, 0) == 0) return 0.0;
  try {
    if (const auto fromLibrary = instruments_.settleSec(slot.preset, slot.plugin))
      return std::min(*fromLibrary, kMaxSettleSec);
  } catch (const std::exception&) {
    // An unreadable library costs the default, not the render.
  }
  return knownSettleSec(slot.plugin);
}

double knownSettleSec(std::string_view pluginId) {
  if (pluginId.rfind(kBuiltinPrefix, 0) == 0) return 0.0;
  const std::string id = lower(pluginId);
  for (const auto& known : kKnownSettle)
    if (id.find(known.name) != std::string::npos) return known.seconds;
  return kDefaultInstrumentSettleSec;
}

int PluginHost::latencySamples(std::string_view slotId) const {
  return requireLoaded(slotId).processor->getLatencySamples();
}

PluginHost::Instance* PluginHost::find(std::string_view slotId) const {
  const auto found = instances_.find(slotId);
  return found != instances_.end() ? found->second.get() : nullptr;
}

PluginHost::Instance& PluginHost::requireLoaded(std::string_view slotId) const {
  Instance* instance = find(slotId);
  if (instance == nullptr) {
    session_.project().requireSlot(slotId);  // E_NOT_FOUND listing the valid ids
    throw CommandError(errc::state, "Plugin slot " + std::string(slotId) + " has no instance yet");
  }
  if (instance->inner == nullptr)
    throw CommandError(errc::plugin, "Plugin slot " + std::string(slotId) + " (" + instance->plugin + ") is not loaded: " + instance->error,
                       "Fix the cause (plugin.scan if it was just installed), or replace the slot.");
  return *instance;
}

juce::AudioProcessor& PluginHost::requireProcessor(std::string_view slotId) const { return *requireLoaded(slotId).inner; }

std::string PluginHost::loadError(std::string_view slotId) const {
  const Instance* instance = find(slotId);
  if (instance == nullptr) return "no instance";
  return instance->error;
}

json PluginHost::slotStatus(const Project& project) const {
  json slots = json::array();
  const auto add = [&](const PluginSlot& slot, const std::string& owner, const char* role) {
    json j = {{"slot", slot.id}, {"plugin", slot.plugin}, {"owner", owner}, {"role", role}};
    if (slot.bypass) j["bypass"] = true;
    if (!slot.preset.empty()) j["preset"] = slot.preset;
    if (!slot.sidechain.empty()) j["sidechain"] = slot.sidechain;
    for (const auto& route : slot.outputs) j["outputs"].push_back({{"output", route.output}, {"to", route.to}});
    // The loaded program, when it says more than the preset name.
    if (const std::string program = programName(slot.id); !program.empty() && program != slot.preset) j["program"] = program;
    const Instance* instance = find(slot.id);
    j["loaded"] = instance != nullptr && instance->inner != nullptr;
    if (instance != nullptr && instance->inner == nullptr) j["error"] = instance->error;
    if (instance != nullptr && instance->inner != nullptr) {
      j["loadMs"] = std::round(instance->loadMs);
      j["latencySamples"] = instance->processor->getLatencySamples();
      if (const auto ready = readiness(slot.id); ready && ready->settleSec > ready->loadedSec)
        j["settlingSec"] = std::ceil(ready->settleSec - ready->loadedSec);
      if (instance->window != nullptr) j["editor"] = true;
    }
    slots.push_back(std::move(j));
  };
  for (const auto& track : project.tracks) {
    if (track.instrument) add(*track.instrument, track.id, "instrument");
    for (const auto& slot : track.fx) add(slot, track.id, "fx");
  }
  for (const auto& slot : project.master.fx) add(slot, kMasterId, "fx");
  return slots;
}

std::vector<std::uint8_t> PluginHost::stateOf(std::string_view slotId) const { return readState(requireLoaded(slotId)); }

void PluginHost::setStateOf(std::string_view slotId, const std::vector<std::uint8_t>& state) {
  Instance& instance = requireLoaded(slotId);
  applyState(instance, state);
  reloadProgram(instance, state);
}

std::string PluginHost::programName(std::string_view slotId) const {
  const Instance* instance = find(slotId);
  if (instance == nullptr || instance->inner == nullptr) return {};
  juce::AudioProcessor& plugin = *instance->inner;
  const int count = plugin.getNumPrograms();
  const int current = plugin.getCurrentProgram();
  if (count <= 1 || current < 0 || current >= count) return {};
  return utf8(plugin.getProgramName(current).trim());
}

// --- Session hooks -----------------------------------------------------------------

void PluginHost::projectChanged(const ChangeSet& changes, const Project&) {
  // Comments, markers and the loop never touch a plugin.
  if (!changes.audible()) return;
  try {
    // Another project: its "p1" has nothing to do with the old one's.
    if (changes.reset) dropEverything();
    if (changes.reset || changes.structure || !changes.slots.empty()) sync(session_.project());
  } catch (const std::exception& e) {
    juce::Logger::writeToLog("PluginHost: sync failed: " + juce::String(e.what()));
  }
}

std::optional<std::vector<std::uint8_t>> PluginHost::captureState(const PluginSlot& slot) {
  Instance* instance = find(slot.id);
  if (instance == nullptr || instance->inner == nullptr) return std::nullopt;
  return readState(*instance);
}

void PluginHost::restoreState(const PluginSlot& slot, const std::vector<std::uint8_t>& state) {
  Instance* instance = find(slot.id);
  if (instance == nullptr || instance->inner == nullptr) return;
  // sync() already applied the file when it created the instance; do not make a
  // sample library load twice.
  if (instance->hasStateHash && instance->stateHash == hashOf(state)) return;
  applyState(*instance, state);
  reloadProgram(*instance, state);
}

// --- editor windows ----------------------------------------------------------------

json PluginHost::showEditor(std::string_view slotId) {
  Instance& instance = requireLoaded(slotId);
  const bool alreadyOpen = instance.window != nullptr;
  if (!alreadyOpen) {
    const std::string id(slotId);
    const juce::String title = instance.inner->getName() + " (" + fromUtf8(id) + ")";
    instance.window = std::make_unique<PluginEditorWindow>(*instance.inner, title, [this, id] { closeEditor(id); });
  }
  instance.window->setVisible(true);
  instance.window->setMinimised(false);
  instance.window->toFront(false);
  if (!editorsEnabled_) instance.window->setInputEnabled(false);
  json result = {{"slot", std::string(slotId)},
                 {"title", utf8(instance.window->getName())},
                 {"width", instance.window->getWidth()},
                 {"height", instance.window->getHeight()}};
  if (instance.window->isGenericEditor()) result["generic"] = true;
  if (alreadyOpen) result["alreadyOpen"] = true;
  return result;
}

bool PluginHost::closeEditor(std::string_view slotId) {
  Instance* instance = find(slotId);
  if (instance == nullptr || instance->window == nullptr) return false;
  instance->window.reset();
  return true;
}

bool PluginHost::isEditorOpen(std::string_view slotId) const {
  const Instance* instance = find(slotId);
  return instance != nullptr && instance->window != nullptr;
}

void PluginHost::setEditorsEnabled(bool enabled) {
  editorsEnabled_ = enabled;
  for (auto& [id, instance] : instances_)
    if (instance->window != nullptr) instance->window->setInputEnabled(enabled);
}

json PluginHost::screenshotEditor(std::string_view slotId, const std::filesystem::path& file) {
  Instance& instance = requireLoaded(slotId);
  if (instance.window == nullptr)
    throw CommandError(errc::state, "The editor of slot " + std::string(slotId) + " is not open", "Open it first: plugin.showEditor.");
  const auto [width, height] = captureWindowToPng(*instance.window, juce::File(fromUtf8(files::toUtf8(file))));
  return json{{"slot", std::string(slotId)}, {"file", files::toUtf8(file)}, {"width", width}, {"height", height}};
}

}  // namespace maxdaw
