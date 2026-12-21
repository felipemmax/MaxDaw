#include <filesystem>

#include <juce_core/juce_core.h>

#include "core/commands/CommandRegistry.h"
#include "core/commands/Schema.h"
#include "core/util/Files.h"
#include "engine/Engine.h"
#include "engine/plugins/PluginHost.h"
#include "engine/plugins/PluginScanner.h"
#include "engine/plugins/PluginSelftest.h"

// selftest.plugins: loads real plugins the way a project would and reports, per
// plugin, whether each thing MaxDaw needs from it works on this machine. The project
// is never touched. Tests never depend on this; it answers "does my Kontakt work here?".

namespace maxdaw {

void registerPluginSelftestCommands(CommandRegistry& registry, Engine& engine) {
  if (engine.plugins() == nullptr) return;
  PluginHost& host = pluginHost(engine);

  CommandSpec spec;
  spec.name = "selftest.plugins";
  spec.summary = "Load real plugins and check layout, parameters, state, audio and editor";
  spec.details =
      "For every selected plugin: instantiate it (time reported), lay it out as stereo, count parameters and programs, "
      "render notes with CC1/CC11 (instruments) or a sine (effects) offline and measure the output (a silent plugin is "
      "kept running and tried again once a second for audioWaitSec; audio.nonFinite marks NaN or infinite samples), "
      "save and restore its state, open its editor while "
      "it is being processed, take a screenshot (again while it is one flat colour, up to 10 s), close it and unload "
      "it. Each plugin runs in its own child process by default, so "
      "one that crashes or hangs (e.g. on an activation dialog nobody answers) is reported with the step it reached; "
      "inProcess=true runs them inside this host instead. A sample player with nothing loaded is legitimately silent. "
      "Default selection: every scanned third-party plugin (run plugin.scan first). Give the CLI a long --timeout. "
      "Progress (plugin by plugin) goes to the caller as it happens.";
  spec.params = schema::object({
      schema::array("plugins", "Plugin ids to test (default: all scanned plugins)").items({{"type", "string"}}),
      schema::str("query", "Only plugins whose id contains these words"),
      schema::boolean("builtin", "Include the built-in devices").def(false),
      schema::boolean("editor", "Open the editor and take a screenshot").def(true),
      schema::integer("editorWaitMs", "Time the editor gets to paint before the screenshot").min(0).max(60000).def(2500),
      schema::num("noteSec", "How long the test notes are held").min(0.1).max(30).def(1.0),
      schema::num("audioWaitSec", "How long a silent plugin gets to finish loading its sound").min(0).max(120).def(20),
      schema::boolean("inProcess", "Test inside this host instead of one child process per plugin").def(false),
      schema::integer("pluginTimeoutSec", "Child process mode: seconds one plugin may take in total").min(10).max(3600).def(180),
      schema::path("dir", "Directory for the screenshots (default: <temp>/maxdaw-selftest)"),
  });
  spec.thread = CommandThread::Worker;
  spec.examples = {"maxdaw selftest.plugins --timeout 1800",
                   "maxdaw selftest.plugins --plugins '[\"vst3:Kontakt 8\"]' --dir C:/Temp/shots",
                   "maxdaw selftest.plugins --builtin --query reverb --no-editor"};
  registry.add(std::move(spec), [&host](CommandContext& context, const json& params) {
    selftest::Options options;
    options.editor = params.at("editor").get<bool>();
    options.editorWaitMs = params.at("editorWaitMs").get<int>();
    options.noteSec = params.at("noteSec").get<double>();
    options.audioWaitSec = params.at("audioWaitSec").get<double>();
    options.dir = params.contains("dir") ? files::fromUtf8(params.at("dir").get<std::string>())
                                         : std::filesystem::temp_directory_path() / "maxdaw-selftest";
    files::createDirectories(options.dir);
    const bool inProcess = params.at("inProcess").get<bool>();
    const juce::File executable = pluginScannerExecutable();
    if (!inProcess && !executable.existsAsFile())
      throw CommandError(errc::unsupported, "The test process (maxdaw-host) was not found next to this program",
                         "Pass inProcess=true, or run the self-test through the host.");

    std::vector<PluginInfo> selected;
    if (const auto ids = params.find("plugins"); ids != params.end() && !ids->empty()) {
      for (const auto& id : *ids) selected.push_back(host.requirePlugin(id.get<std::string>()));
    } else {
      const juce::String query = juce::String::fromUTF8(params.value("query", std::string()).c_str());
      const bool builtin = params.at("builtin").get<bool>();
      for (const auto& info : host.plugins()) {
        if (info.format == "builtin" && !builtin) continue;
        bool matches = true;
        for (const auto& word : juce::StringArray::fromTokens(query, " ", ""))
          matches = matches && juce::String::fromUTF8(info.id.c_str()).containsIgnoreCase(word);
        if (matches) selected.push_back(info);
      }
    }
    if (selected.empty())
      throw CommandError(errc::state, "No plugin to test", "Run plugin.scan first, or pass builtin=true to test the built-in devices.");

    // In-process, the step each plugin reached is logged so that a crash of the host
    // itself still tells which plugin and step it was.
    const juce::File log = juce::File(juce::String::fromUTF8(files::toUtf8(options.dir).c_str())).getChildFile("selftest-progress.log");
    log.deleteFile();
    const Session& session = context.session();
    json rows = json::array();
    int ok = 0;
    const auto total = static_cast<double>(selected.size());
    for (const auto& info : selected) {
      context.progress(static_cast<double>(rows.size()) / total, "testing " + info.id + " (" +
                                                                    std::to_string(rows.size() + 1) + " of " +
                                                                    std::to_string(selected.size()) + ")");
      if (inProcess) {
        rows.push_back(selftest::testPlugin(
            info, options, [&](const PluginInfo& plugin) { return host.instantiate(plugin, selftest::kSampleRate, selftest::kBlockSize); },
            [&](const std::function<void()>& job) { session.callOnMainThread(job); },
            [&](const std::string& step) { log.appendText(juce::String::fromUTF8((info.id + ": " + step + "\n").c_str())); }));
      } else {
        rows.push_back(selftest::testPluginInChildProcess(executable, info, options, params.at("pluginTimeoutSec").get<int>() * 1000));
      }
      if (rows.back().value("ok", false)) ++ok;
    }
    context.progress(1.0, "done");
    json result = {{"tested", rows.size()}, {"ok", ok}, {"failed", static_cast<int>(rows.size()) - ok}, {"plugins", rows}};
    result["dir"] = files::toUtf8(options.dir);
    return result;
  });
}

}  // namespace maxdaw
