#include <algorithm>
#include <filesystem>
#include <functional>

#include <juce_core/juce_core.h>

#include "core/commands/CommandRegistry.h"
#include "core/commands/Schema.h"
#include "core/util/Files.h"
#include "engine/Engine.h"
#include "engine/devices/BuiltinDevice.h"
#include "engine/plugins/PluginHost.h"
#include "engine/plugins/PluginParameters.h"

// plugin.*: the catalogue, and the live plugin in a slot (parameters, programs,
// state, editor window). Adding and removing slots is track.setInstrument / fx.*.

namespace maxdaw {

namespace {

schema::Param slotParam() { return schema::str("slot", "Plugin slot id, e.g. p3 (see plugin.slots)").required(); }

std::string slotOf(const json& params) { return params.at("slot").get<std::string>(); }

// Settings of a built-in device that are not numbers (the sampler's file).
json propertiesOf(juce::AudioProcessor& processor) {
  json properties = json::object();
  if (auto* device = dynamic_cast<devices::BuiltinDevice*>(&processor))
    for (const auto& name : device->propertyNames()) properties[name] = device->property(name);
  return properties;
}

json pluginList(PluginHost& host, const json& params) {
  const std::string query = juce::String::fromUTF8(params.value("query", std::string()).c_str()).toLowerCase().toStdString();
  const std::string kind = params.value("kind", std::string());
  const std::string format = params.value("format", std::string());
  const bool everyBuild = params.value("all", false);
  json plugins = json::array();
  int vst2Hidden = 0;
  for (const auto& info : host.plugins()) {
    if (!kind.empty() && (kind == "instrument") != info.instrument) continue;
    if (!format.empty() && format != info.format) continue;
    if (!query.empty()) {
      const juce::String haystack = juce::String::fromUTF8((info.id + " " + info.name + " " + info.vendor + " " + info.category).c_str());
      bool all = true;
      for (const auto& word : juce::StringArray::fromTokens(juce::String::fromUTF8(query.c_str()), " ", ""))
        all = all && haystack.containsIgnoreCase(word);
      if (!all) continue;
    }
    // A plugin installed as VST3 and VST2 is listed once, as the VST3 it prefers.
    if (!info.vst3.empty() && format != "vst2" && !everyBuild) {
      ++vst2Hidden;
      continue;
    }
    json j = {{"id", info.id}, {"name", info.name}, {"vendor", info.vendor},
              {"kind", info.instrument ? "instrument" : "effect"}, {"format", info.format}};
    if (!info.description.empty()) j["description"] = info.description;
    if (!info.vst3.empty()) j["vst3"] = info.vst3;
    plugins.push_back(std::move(j));
  }
  json result = {{"plugins", plugins}};
  if (vst2Hidden > 0) result["vst2Hidden"] = vst2Hidden;
  if (const auto failures = host.catalog().failures(); !failures.empty()) result["blacklisted"] = failures.size();
  if (const auto skipped = host.skippedPluginFiles(); !skipped.empty() && (format.empty() || format == "vst2"))
    result["skipped"] = skipped;
  return result;
}

json pluginParams(PluginHost& host, const json& params) {
  const std::string slot = slotOf(params);
  juce::AudioProcessor& processor = host.requireProcessor(slot);
  json result = pluginparams::list(processor, params.value("query", std::string()), params.at("offset").get<int>(),
                                   params.at("limit").get<int>());
  result["slot"] = slot;
  result["latencySamples"] = host.latencySamples(slot);
  if (const json properties = propertiesOf(processor); !properties.empty()) result["properties"] = properties;
  return result;
}

json pluginSetParam(PluginHost& host, const json& params) {
  const std::string slot = slotOf(params);
  juce::AudioProcessor& processor = host.requireProcessor(slot);
  const bool hasValue = params.contains("value");
  const bool hasText = params.contains("valueText");
  if (hasValue == hasText)
    throw CommandError(errc::invalid, "plugin.setParam needs exactly one of value and valueText",
                       "value is normalised 0..1; valueText is what the plugin displays, e.g. \"-6 dB\".");

  const json& ref = params.at("param");
  if (auto* device = dynamic_cast<devices::BuiltinDevice*>(&processor); device != nullptr && ref.is_string()) {
    const auto names = device->propertyNames();
    const std::string name = ref.get<std::string>();
    if (std::find(names.begin(), names.end(), name) != names.end()) {
      if (!hasText)
        throw CommandError(errc::invalid, "'" + name + "' is a text setting",
                           "Pass it with valueText, e.g. --valueText C:/samples/piano.wav.");
      device->setProperty(name, params.at("valueText").get<std::string>());
      return json{{"slot", slot}, {"property", name}, {"text", device->property(name)}};
    }
  }
  const int index = pluginparams::find(processor, ref);
  // A VST3 plugin shows the new value's text only once it has processed the change.
  const std::function<void()> flush = [&host, &slot] { host.flushParameters(slot); };
  json result;
  if (hasValue) {
    pluginparams::setValue(processor, index, params.at("value").get<double>());
    flush();
    result = pluginparams::describe(processor, index);
  } else {
    result = pluginparams::setText(processor, index, params.at("valueText").get<std::string>(), flush);
  }
  result["slot"] = slot;
  return result;
}

json pluginGetParam(PluginHost& host, const json& params) {
  const std::string slot = slotOf(params);
  juce::AudioProcessor& processor = host.requireProcessor(slot);
  const json& ref = params.at("param");
  if (auto* device = dynamic_cast<devices::BuiltinDevice*>(&processor); device != nullptr && ref.is_string()) {
    const auto names = device->propertyNames();
    const std::string name = ref.get<std::string>();
    if (std::find(names.begin(), names.end(), name) != names.end())
      return json{{"slot", slot}, {"property", name}, {"text", device->property(name)}};
  }
  json result = pluginparams::describe(processor, pluginparams::find(processor, ref));
  result["slot"] = slot;
  return result;
}

json pluginSetProgram(PluginHost& host, const json& params) {
  const std::string slot = slotOf(params);
  juce::AudioProcessor& processor = host.requireProcessor(slot);
  const int count = processor.getNumPrograms();
  const json& program = params.at("program");
  int index = -1;
  if (program.is_number_integer()) {
    index = program.get<int>();
  } else if (program.is_string()) {
    const juce::String wanted = juce::String::fromUTF8(program.get<std::string>().c_str()).trim();
    if (wanted.isNotEmpty() && wanted.containsOnly("0123456789")) index = wanted.getIntValue();
    for (int i = 0; i < count && index < 0; ++i)
      if (processor.getProgramName(i).trim().equalsIgnoreCase(wanted)) index = i;
    for (int i = 0; i < count && index < 0; ++i)
      if (processor.getProgramName(i).containsIgnoreCase(wanted)) index = i;
  }
  if (index < 0 || index >= count)
    throw CommandError(errc::notFound, "Slot " + slot + " has no program " + program.dump(),
                       "It has " + std::to_string(count) + " factory programs; list them with plugin.presets.");
  // Selecting the current program again loads it again (its factory settings come
  // back); most plugins ignore a change to the value they already have.
  if (index == processor.getCurrentProgram() && count > 1) {
    processor.setCurrentProgram(index == 0 ? 1 : 0);
    host.flushParameters(slot);
  }
  processor.setCurrentProgram(index);
  host.flushParameters(slot);  // the program's parameter values now read back
  return json{{"slot", slot}, {"program", index}, {"name", processor.getProgramName(index).toStdString()}};
}

}  // namespace

void registerPluginCommands(CommandRegistry& registry, Engine& engine) {
  // No plugin module in this build: none of these commands exist.
  if (engine.plugins() == nullptr) return;
  PluginHost& host = pluginHost(engine);

  {
    CommandSpec spec;
    spec.name = "plugin.scan";
    spec.summary = "Find installed plugins (new or changed files only, each in a safe child process)";
    spec.details =
        "Scans the standard VST3 and VST2 folders (VST2: VST_PATH, Program Files\\VstPlugins, Program "
        "Files\\Steinberg\\VstPlugins, Common Files\\VST2) plus any extra paths (remembered for later scans). Every "
        "plugin file is loaded in a separate process with a timeout, so a plugin that crashes or hangs is blacklisted "
        "instead of taking the host down. Results are cached in <data>/plugin-cache.json by path, size and modification "
        "time, so a second scan is instant. Run it after installing plugins; then plugin.list. Plugin files this build "
        "cannot host (32-bit VST2; any VST2 when built with MAXDAW_VST2=OFF) are listed under skipped "
        "[{file, format, reason, vst3?}], vst3 naming an installed VST3 version of the same plugin. Progress "
        "(file by file) goes to the caller as it happens.";
    spec.params = schema::object({
        schema::array("paths", "Extra directories to search (absolute)").items({{"type", "string"}, {"format", "path"}}),
        schema::boolean("rescan", "Scan every file again, ignoring the cache").def(false),
        schema::boolean("retryFailed", "Scan blacklisted files again").def(false),
        schema::integer("timeoutSec", "Seconds a single plugin file may take").min(5).max(600).def(90),
    });
    spec.thread = CommandThread::Worker;
    spec.examples = {"maxdaw plugin.scan", "maxdaw plugin.scan --retryFailed --timeoutSec 180"};
    spec.lockedByExport = true;
    registry.add(std::move(spec), [&host](CommandContext& context, const json& params) {
      PluginHost::ScanOptions options;
      if (const auto paths = params.find("paths"); paths != params.end())
        for (const auto& path : *paths) options.paths.push_back(path.get<std::string>());
      options.rescan = params.at("rescan").get<bool>();
      options.retryFailed = params.at("retryFailed").get<bool>();
      options.timeoutSec = params.at("timeoutSec").get<int>();
      options.progress = [&context](double fraction, const std::string& message) { context.progress(fraction, message); };
      json result = host.scan(options);
      // Slots that were waiting for a plugin that is now known get loaded.
      context.session().callOnMainThread([&] { host.sync(context.session().project()); });
      return result;
    });
  }
  {
    CommandSpec spec;
    spec.name = "plugin.list";
    spec.summary = "Known plugins: built-in devices and scanned VST plugins";
    spec.details =
        "Ids are what track.setInstrument and fx.add take: builtin:<name>, vst3:<name>, vst2:<name>. A plugin "
        "installed both as VST3 and as VST2 is listed once, as VST3 (bare names resolve to it too); its VST2 build "
        "stays usable by id and is listed with format=vst2 or all=true, with vst3 naming the VST3 build. vst2Hidden "
        "counts the VST2 builds left out. skipped: plugin files the last plugin.scan saw but this build cannot host "
        "([{file, format, reason, vst3?}]).";
    spec.params = schema::object({
        schema::str("query", "Words that must appear in the id, name, vendor or category"),
        schema::str("kind", "Only instruments or only effects").oneOf({"instrument", "effect"}),
        schema::str("format", "Only one format").oneOf({"builtin", "vst3", "vst2"}),
        schema::boolean("all", "Also list the VST2 build of plugins that are installed as VST3 too").def(false),
    });
    spec.examples = {"maxdaw plugin.list --kind instrument", "maxdaw plugin.list --query kontakt"};
    registry.add(std::move(spec), [&host](CommandContext&, const json& params) { return pluginList(host, params); });
  }
  {
    CommandSpec spec;
    spec.name = "plugin.slots";
    spec.summary = "Every plugin slot of the project: owner, plugin, loaded or why not";
    spec.details =
        "Rows: {slot, plugin, owner, role, bypass?, preset?, sidechain?, outputs?, program?, loaded, error?, loadMs?, "
        "latencySamples?, settlingSec?, editor?}. sidechain, outputs: routes made with fx.setSidechain and "
        "plugin.setOutput. preset: the instrument-library sound the slot was set up with; program: the "
        "factory program the plugin is on now (plugins with more than one). latencySamples: what the graph "
        "compensates for the slot. settlingSec (only while > 0): seconds until a freshly loaded sample player "
        "has settled; an offline render started now pre-rolls that long first.";
    spec.params = schema::none();
    spec.examples = {"maxdaw plugin.slots"};
    registry.add(std::move(spec), [&host](CommandContext& context, const json&) {
      return json{{"slots", host.slotStatus(context.project())}};
    });
  }
  {
    CommandSpec spec;
    spec.name = "plugin.params";
    spec.summary = "List a plugin's parameters (value 0..1 and display text); filter with query";
    spec.details =
        "Large plugins expose thousands of parameters: use query and limit/offset. 'text' is what the plugin "
        "itself displays for the value (MaxDaw only adds the unit label): a plugin may word it oddly, e.g. an "
        "on/off switch whose text reads inverted, so check the effect by ear or with analyze when in doubt. "
        "'properties' lists the text settings of built-in devices (the sampler's file and folder). "
        "latencySamples is the plugin's current latency, the one playback and render compensate for.";
    spec.params = schema::object({
        slotParam(),
        schema::str("query", "Words that must appear in the parameter name or id"),
        schema::integer("limit", "Maximum number of parameters returned").min(1).max(2000).def(50),
        schema::integer("offset", "Skip this many matches").min(0).def(0),
    });
    spec.examples = {"maxdaw plugin.params --slot p1", "maxdaw plugin.params --slot p1 --query cutoff"};
    registry.add(std::move(spec), [&host](CommandContext&, const json& params) { return pluginParams(host, params); });
  }
  {
    CommandSpec spec;
    spec.name = "plugin.setParam";
    spec.summary = "Set a plugin parameter by index or name, as 0..1 value or display text";
    spec.details =
        "param is an index, a parameter id or a (partial, case-insensitive) name. Pass value (normalised 0..1) or "
        "valueText in the plugin's own units (\"-6 dB\", \"50 ms\", \"Saw\", \"440\"; ms/s and Hz/kHz convert, a "
        "bare number is in the units the plugin shows). valueText is checked: the value set is the one whose "
        "display text reads back as the request (searching the plugin's texts when its own parser gets it "
        "wrong); a text outside the parameter's range or in other units fails with E_INVALID and changes "
        "nothing. The result is read back after the plugin processed the change; 'requested' appears when the "
        "nearest value the parameter can take shows something else. Parameter changes live in the plugin's "
        "state, which is saved with the project; they are not undo steps.";
    spec.params = schema::object({
        slotParam(),
        schema::any("param", "Parameter index, id or name").required(),
        schema::num("value", "Normalised value").min(0).max(1),
        schema::str("valueText", "Value as the plugin displays it (or the text of a property such as the sampler's file)"),
    });
    spec.examples = {"maxdaw plugin.setParam --slot p1 --param cutoff --valueText 800",
                     "maxdaw plugin.setParam --slot p2 --param 3 --value 0.5"};
    spec.lockedByExport = true;
    registry.add(std::move(spec), [&host](CommandContext&, const json& params) { return pluginSetParam(host, params); });
  }
  {
    CommandSpec spec;
    spec.name = "plugin.getParam";
    spec.summary = "One plugin parameter: index, id, name, value 0..1, display text";
    spec.params = schema::object({slotParam(), schema::any("param", "Parameter index, id or name").required()});
    spec.examples = {"maxdaw plugin.getParam --slot p1 --param cutoff"};
    registry.add(std::move(spec), [&host](CommandContext&, const json& params) { return pluginGetParam(host, params); });
  }
  {
    CommandSpec spec;
    spec.name = "plugin.presets";
    spec.summary = "Factory programs of the plugin in a slot, and the current one";
    spec.details =
        "Result: {current, currentName?, total, matched?, programs: [{index, name}], more?, categories?, slot}. "
        "query keeps the programs whose name has every word; limit/offset page through them (synths can have "
        "thousands). Without a query, a long list of \"Category - Name\" programs also gets categories "
        "{category: count}: query one of them next. Sample players usually expose none (total 0): their sound "
        "is chosen in their own editor (plugin.showEditor / plugin.screenshot) and kept with instrument.save; "
        "see instrument.list.";
    spec.params = schema::object({
        slotParam(),
        schema::str("query", "Words that must all appear in the program name, e.g. \"lead soft\""),
        schema::integer("limit", "Maximum number of programs returned").min(1).max(5000).def(50),
        schema::integer("offset", "Skip this many matches").min(0).def(0),
    });
    spec.examples = {"maxdaw plugin.presets --slot p1", "maxdaw plugin.presets --slot p1 --query lead --limit 20"};
    registry.add(std::move(spec), [&host](CommandContext&, const json& params) {
      json result = pluginparams::programs(host.requireProcessor(slotOf(params)), params.value("query", std::string()),
                                           params.at("offset").get<int>(), params.at("limit").get<int>());
      if (result["total"] == 0)
        result["hint"] =
            "No factory programs: choose the sound in the plugin's editor (plugin.showEditor), then instrument.save it.";
      result["slot"] = slotOf(params);
      return result;
    });
  }
  {
    CommandSpec spec;
    spec.name = "plugin.setProgram";
    spec.summary = "Switch the plugin in a slot to a factory program (index or name)";
    spec.details =
        "A name picks the exact name (ignoring case), else the first program containing it. Selecting the "
        "current program again reloads it: edits made since are lost.";
    spec.params = schema::object({slotParam(), schema::any("program", "Program index or (part of) its name").required()});
    spec.examples = {"maxdaw plugin.setProgram --slot p1 --program \"Warm Pad\""};
    spec.lockedByExport = true;
    registry.add(std::move(spec), [&host](CommandContext&, const json& params) { return pluginSetProgram(host, params); });
  }
  {
    CommandSpec spec;
    spec.name = "plugin.saveState";
    spec.summary = "Write a plugin's complete state to a file";
    spec.params = schema::object({slotParam(), schema::path("file", "Destination file").required()});
    spec.examples = {"maxdaw plugin.saveState --slot p1 --file C:/Music/pad.state"};
    registry.add(std::move(spec), [&host](CommandContext&, const json& params) {
      const auto state = host.stateOf(slotOf(params));
      const auto file = files::fromUtf8(params.at("file").get<std::string>());
      files::createDirectories(file.parent_path());
      files::writeBytesAtomic(file, state);
      return json{{"slot", slotOf(params)}, {"file", files::toUtf8(file)}, {"bytes", state.size()}};
    });
  }
  {
    CommandSpec spec;
    spec.name = "plugin.loadState";
    spec.summary = "Restore a plugin's state from a file written by plugin.saveState";
    spec.details = "The file must come from the same plugin. Not an undo step.";
    spec.params = schema::object({slotParam(), schema::path("file", "State file").required()});
    spec.examples = {"maxdaw plugin.loadState --slot p1 --file C:/Music/pad.state"};
    spec.lockedByExport = true;
    registry.add(std::move(spec), [&host](CommandContext&, const json& params) {
      const auto state = files::readBytes(files::fromUtf8(params.at("file").get<std::string>()));
      if (state.empty()) throw CommandError(errc::invalid, "The state file is empty");
      host.setStateOf(slotOf(params), state);
      return json{{"slot", slotOf(params)}, {"bytes", state.size()}};
    });
  }
  {
    CommandSpec spec;
    spec.name = "plugin.showEditor";
    spec.summary = "Open the plugin's own editor window (works on a headless host too)";
    spec.details = "A plugin without an editor gets a generic parameter list. Look at it with plugin.screenshot.";
    spec.params = schema::object({slotParam()});
    spec.examples = {"maxdaw plugin.showEditor --slot p1"};
    spec.lockedByExport = true;
    registry.add(std::move(spec), [&host](CommandContext&, const json& params) { return host.showEditor(slotOf(params)); });
  }
  {
    CommandSpec spec;
    spec.name = "plugin.closeEditor";
    spec.summary = "Close a plugin's editor window";
    spec.params = schema::object({slotParam()});
    spec.examples = {"maxdaw plugin.closeEditor --slot p1"};
    registry.add(std::move(spec), [&host](CommandContext&, const json& params) {
      return json{{"slot", slotOf(params)}, {"closed", host.closeEditor(slotOf(params))}};
    });
  }
  {
    CommandSpec spec;
    spec.name = "plugin.screenshot";
    spec.summary = "Save a PNG of a plugin's editor window, so an agent can see it";
    spec.details =
        "Captures what the plugin draws, including OpenGL/Direct2D content. Opens the editor first when it is not "
        "open and waits waitMs for the plugin to paint. Needs an interactive desktop session.";
    spec.params = schema::object({
        slotParam(),
        schema::path("file", "PNG file to write (default: a file in the temp directory)"),
        schema::integer("waitMs", "Time to let the editor paint before capturing (default: 1500 if just opened, else 150)")
            .min(0)
            .max(60000),
    });
    spec.thread = CommandThread::Worker;
    spec.examples = {"maxdaw plugin.screenshot --slot p1 --file C:/Music/kontakt.png"};
    registry.add(std::move(spec), [&host](CommandContext& context, const json& params) {
      const std::string slot = slotOf(params);
      const Session& session = context.session();
      std::filesystem::path file;
      if (const auto given = params.find("file"); given != params.end())
        file = files::fromUtf8(given->get<std::string>());
      else
        file = std::filesystem::temp_directory_path() / files::fromUtf8("maxdaw-editor-" + slot + ".png");

      // The editor paints from the message loop, so the wait must happen off it.
      bool opened = false;
      session.callOnMainThread([&] {
        if (!host.isEditorOpen(slot)) {
          host.showEditor(slot);
          opened = true;
        }
      });
      juce::Thread::sleep(params.value("waitMs", opened ? 1500 : 150));
      json result;
      session.callOnMainThread([&] { result = host.screenshotEditor(slot, file); });
      if (opened) result["openedEditor"] = true;
      return result;
    });
  }
}

}  // namespace maxdaw
