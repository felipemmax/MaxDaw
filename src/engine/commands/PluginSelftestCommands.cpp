#include <chrono>
#include <cmath>
#include <filesystem>
#include <memory>

#include <juce_audio_processors/juce_audio_processors.h>

#include "core/commands/CommandRegistry.h"
#include "core/commands/Schema.h"
#include "core/util/Files.h"
#include "engine/Engine.h"
#include "engine/plugins/PluginEditorWindow.h"
#include "engine/plugins/PluginHost.h"
#include "engine/plugins/StereoAdapter.h"

// selftest.plugins: loads real plugins the way a project would and reports, per
// plugin, whether each thing MaxDaw needs from it works on this machine. Nothing
// in the project is touched: every plugin is a private instance that is destroyed
// again. Tests never depend on this; it is the tool for "does my Kontakt work here?".

namespace maxdaw {

namespace {

constexpr double kSampleRate = 48000.0;
constexpr int kBlockSize = 512;

double elapsedMs(std::chrono::steady_clock::time_point since) {
  return std::round(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - since).count());
}

double toDb(float peak) { return peak <= 1.0e-6f ? -120.0 : std::round(200.0 * std::log10(static_cast<double>(peak))) / 10.0; }

std::string layoutText(juce::AudioProcessor& processor) {
  const auto describe = [&](bool input) {
    juce::String text;
    for (int i = 0; i < processor.getBusCount(input); ++i) {
      const auto* bus = processor.getBus(input, i);
      if (bus == nullptr || !bus->isEnabled()) continue;
      text << (text.isEmpty() ? "" : "+") << bus->getCurrentLayout().getDescription();
    }
    return text.isEmpty() ? juce::String("none") : text;
  };
  return (describe(true) + " -> " + describe(false)).toStdString();
}

// Plays into the plugin from this (non-message) thread, as a render would.
// Instruments get a few held notes, effects a sine; returns the output peak.
float measureOutput(juce::AudioProcessor& processor, bool instrument, double seconds) {
  const int channels = juce::jmax(2, processor.getTotalNumInputChannels(), processor.getTotalNumOutputChannels());
  juce::AudioBuffer<float> buffer(channels, kBlockSize);
  juce::MidiBuffer midi;
  const int noteBlocks = static_cast<int>(seconds * kSampleRate / kBlockSize) + 1;
  const int tailBlocks = static_cast<int>(0.4 * kSampleRate / kBlockSize) + 1;
  float peak = 0.0f;
  double phase = 0.0;
  for (int block = 0; block < noteBlocks + tailBlocks; ++block) {
    buffer.clear();
    midi.clear();
    if (instrument) {
      // C4 and E4 for pitched instruments, C1 (36) for drum kits mapped GM-style.
      if (block == 2)
        for (const int note : {60, 64, 36}) midi.addEvent(juce::MidiMessage::noteOn(1, note, static_cast<juce::uint8>(100)), 0);
      if (block == noteBlocks)
        for (const int note : {60, 64, 36}) midi.addEvent(juce::MidiMessage::noteOff(1, note), 0);
    } else if (block < noteBlocks) {
      for (int i = 0; i < kBlockSize; ++i) {
        const float sample = 0.25f * static_cast<float>(std::sin(phase));
        phase += 2.0 * 3.14159265358979323846 * 440.0 / kSampleRate;
        buffer.setSample(0, i, sample);
        buffer.setSample(1, i, sample);
      }
    }
    {
      const juce::ScopedLock lock(processor.getCallbackLock());
      processor.processBlock(buffer, midi);
    }
    for (int ch = 0; ch < 2; ++ch) peak = std::max(peak, buffer.getMagnitude(ch, 0, kBlockSize));
  }
  return peak;
}

// True when the screenshot is one flat colour (the plugin drew nothing we could capture).
bool isBlank(const juce::File& png) {
  const juce::Image image = juce::ImageFileFormat::loadFrom(png);
  if (!image.isValid()) return true;
  const juce::Colour first = image.getPixelAt(image.getWidth() / 2, image.getHeight() / 2);
  int different = 0;
  for (int y = 0; y < 48; ++y)
    for (int x = 0; x < 48; ++x)
      if (image.getPixelAt(x * image.getWidth() / 48, y * image.getHeight() / 48) != first) ++different;
  return different < 12;
}

struct Options {
  bool editor = true;
  int editorWaitMs = 2500;
  double noteSec = 1.0;
  std::filesystem::path dir;
};

json testPlugin(PluginHost& host, const Session& session, const PluginInfo& info, const Options& options) {
  json row = {{"id", info.id}, {"kind", info.instrument ? "instrument" : "effect"}, {"ok", false}};
  std::unique_ptr<juce::AudioProcessor> processor;
  juce::AudioProcessor* plugin = nullptr;
  std::unique_ptr<PluginEditorWindow> window;
  const auto onMain = [&](const std::function<void()>& job) { session.callOnMainThread(job); };
  // Whatever happens, the plugin and its window die on the message thread.
  const auto cleanup = [&] {
    onMain([&] {
      window.reset();
      processor.reset();
    });
  };

  try {
    // 1. Load and lay out.
    onMain([&] {
      const auto started = std::chrono::steady_clock::now();
      processor = host.instantiate(info, kSampleRate, kBlockSize);
      row["loadMs"] = elapsedMs(started);
      plugin = &StereoAdapter::unwrap(*processor);
      row["layout"] = layoutText(*plugin);
      row["channels"] = {{"in", processor->getTotalNumInputChannels()}, {"out", processor->getTotalNumOutputChannels()}};
      row["buses"] = {{"in", plugin->getBusCount(true)}, {"out", plugin->getBusCount(false)}};
      row["stereo"] = processor->getTotalNumOutputChannels() == 2;
      if (plugin != processor.get()) row["adapter"] = true;
      row["params"] = plugin->getParameters().size();
      row["programs"] = plugin->getNumPrograms();
      row["midiIn"] = plugin->acceptsMidi();
    });

    // 2. State out, in, and out again.
    onMain([&] {
      const auto started = std::chrono::steady_clock::now();
      juce::MemoryBlock first, second;
      plugin->getStateInformation(first);
      plugin->setStateInformation(first.getData(), static_cast<int>(first.getSize()));
      plugin->getStateInformation(second);
      row["state"] = {{"bytes", first.getSize()},
                      {"restored", first.getSize() > 0 && second.getSize() > 0},
                      {"identical", first == second},
                      {"ms", elapsedMs(started)}};
    });

    // 3. Audio.
    onMain([&] {
      processor->setNonRealtime(false);
      processor->prepareToPlay(kSampleRate, kBlockSize);
      row["latency"] = processor->getLatencySamples();
    });
    const float peak = measureOutput(*processor, info.instrument, options.noteSec);
    onMain([&] { processor->releaseResources(); });
    row["audio"] = {{"peakDb", toDb(peak)}, {"silent", peak < 1.0e-4f}};

    // 4. Editor and screenshot.
    if (options.editor) {
      json editor = {{"has", plugin->hasEditor()}};
      onMain([&] {
        const auto started = std::chrono::steady_clock::now();
        window = std::make_unique<PluginEditorWindow>(*plugin, plugin->getName() + " (selftest)", nullptr);
        editor["openMs"] = elapsedMs(started);
        if (window->isGenericEditor()) editor["generic"] = true;
      });
      juce::Thread::sleep(options.editorWaitMs);
      onMain([&] {
        juce::String name = juce::String::fromUTF8(info.id.c_str()).replaceCharacters(":#/\\ ", "_____");
        const juce::File png = juce::File(juce::String::fromUTF8(files::toUtf8(options.dir).c_str())).getChildFile(name + ".png");
        try {
          const auto [width, height] = captureWindowToPng(*window, png);
          editor["width"] = width;
          editor["height"] = height;
          editor["screenshot"] = files::toUtf8(files::fromUtf8(png.getFullPathName().toStdString()));
          if (isBlank(png)) editor["blank"] = true;
        } catch (const CommandError& e) {
          editor["screenshotError"] = e.what();
        }
        window.reset();
        editor["closed"] = true;
      });
      row["editor"] = std::move(editor);
    }
    row["ok"] = true;
  } catch (const CommandError& e) {
    row["error"] = e.what();
  } catch (const std::exception& e) {
    row["error"] = std::string("unexpected: ") + e.what();
  }
  cleanup();
  return row;
}

}  // namespace

void registerPluginSelftestCommands(CommandRegistry& registry, Engine& engine) {
  if (engine.plugins() == nullptr) return;
  PluginHost& host = pluginHost(engine);

  CommandSpec spec;
  spec.name = "selftest.plugins";
  spec.summary = "Load real plugins and check layout, parameters, state, audio and editor";
  spec.details =
      "For every selected plugin: instantiate it (time reported), lay it out as stereo, count parameters and "
      "programs, save and restore its state, send notes (instruments) or a sine (effects) through it and measure the "
      "output, open its editor, take a screenshot and close it. Uses private instances; the project is not touched. "
      "A sample player with nothing loaded is legitimately silent. A plugin that shows its own dialog (activation, "
      "login) blocks until someone answers it; run such a plugin alone with plugins=[id]. Default selection: every "
      "scanned third-party plugin (run plugin.scan first).";
  spec.params = schema::object({
      schema::array("plugins", "Plugin ids to test (default: all scanned plugins)").items({{"type", "string"}}),
      schema::str("query", "Only plugins whose id contains these words"),
      schema::boolean("builtin", "Include the built-in devices").def(false),
      schema::boolean("editor", "Open the editor and take a screenshot").def(true),
      schema::integer("editorWaitMs", "Time the editor gets to paint before the screenshot").min(0).max(60000).def(2500),
      schema::num("noteSec", "How long the test notes are held").min(0.1).max(30).def(1.0),
      schema::path("dir", "Directory for the screenshots (default: <temp>/maxdaw-selftest)"),
  });
  spec.thread = CommandThread::Worker;
  spec.examples = {"maxdaw selftest.plugins --timeout 900", "maxdaw selftest.plugins --plugins '[\"vst3:Kontakt 8\"]' --dir C:/Temp/shots"};
  registry.add(std::move(spec), [&host](CommandContext& context, const json& params) {
    Options options;
    options.editor = params.at("editor").get<bool>();
    options.editorWaitMs = params.at("editorWaitMs").get<int>();
    options.noteSec = params.at("noteSec").get<double>();
    options.dir = params.contains("dir") ? files::fromUtf8(params.at("dir").get<std::string>())
                                         : std::filesystem::temp_directory_path() / "maxdaw-selftest";
    if (options.editor) files::createDirectories(options.dir);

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

    json rows = json::array();
    int loaded = 0;
    for (const auto& info : selected) {
      rows.push_back(testPlugin(host, context.session(), info, options));
      if (rows.back().value("ok", false)) ++loaded;
    }
    json result = {{"tested", rows.size()}, {"ok", loaded}, {"failed", static_cast<int>(rows.size()) - loaded}, {"plugins", rows}};
    if (options.editor) result["dir"] = files::toUtf8(options.dir);
    return result;
  });
}

}  // namespace maxdaw
