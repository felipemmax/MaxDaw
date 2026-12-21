#include "engine/plugins/PluginSelftest.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <thread>

#if JUCE_WINDOWS
#include <windows.h>
#endif

#include "core/commands/CommandError.h"
#include "core/rpc/MessageThreadDispatcher.h"
#include "core/util/Files.h"
#include "engine/plugins/PluginEditorWindow.h"
#include "engine/plugins/PluginHost.h"
#include "engine/plugins/PluginScanner.h"
#include "engine/plugins/StereoAdapter.h"

namespace maxdaw::selftest {

namespace {

constexpr float kAudible = 1.0e-4f;  // -80 dBFS
constexpr double kTailSec = 0.5;
constexpr int kBlankRetries = 10;

using Clock = std::chrono::steady_clock;

double elapsedMs(Clock::time_point since) {
  return std::round(std::chrono::duration<double, std::milli>(Clock::now() - since).count());
}

double toDb(float peak) { return peak <= 1.0e-6f ? -120.0 : std::round(200.0 * std::log10(static_cast<double>(peak))) / 10.0; }

std::string utf8(const juce::String& text) { return text.toStdString(); }
juce::String fromUtf8(const std::string& text) { return juce::String::fromUTF8(text.c_str()); }

std::string argumentAfter(const juce::StringArray& args, const char* flag) {
  const int index = args.indexOf(flag);
  return index >= 0 && index + 1 < args.size() ? utf8(args[index + 1].unquoted()) : std::string();
}

[[noreturn]] void endProcessNow(int code) {
#if JUCE_WINDOWS
  // Not ExitProcess: plugin DLLs unloading is exactly the code that hangs or crashes,
  // and the result is already on disk.
  TerminateProcess(GetCurrentProcess(), static_cast<UINT>(code));
#endif
  std::_Exit(code);
}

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
  return utf8(describe(true) + " -> " + describe(false));
}

// One pass of test audio through the processor on this thread, as a render would:
// instruments get CC1/CC11 and C4, E4 and C1 (a GM kick) held for `noteSec`,
// effects a 440 Hz sine. Returns the peak of the finite output samples; `seconds` is
// the wall-clock time it took, `nonFinite` is set when any sample was NaN or infinite.
float playOnce(juce::AudioProcessor& processor, bool instrument, double noteSec, double& seconds, bool& nonFinite) {
  const int channels = juce::jmax(2, processor.getTotalNumInputChannels(), processor.getTotalNumOutputChannels());
  juce::AudioBuffer<float> buffer(channels, kBlockSize);
  juce::MidiBuffer midi;
  const int noteBlocks = static_cast<int>(std::ceil(noteSec * kSampleRate / kBlockSize));
  const int tailBlocks = static_cast<int>(std::ceil(kTailSec * kSampleRate / kBlockSize));
  float peak = 0.0f;
  double phase = 0.0;
  const auto started = Clock::now();
  for (int block = 0; block < noteBlocks + tailBlocks; ++block) {
    buffer.clear();
    midi.clear();
    if (instrument) {
      if (block == 0) {
        // Orchestral libraries (BBC Symphony Orchestra) take the loudness of their
        // sustained notes from the mod wheel and expression, which start at 0.
        midi.addEvent(juce::MidiMessage::controllerEvent(1, 1, 100), 0);
        midi.addEvent(juce::MidiMessage::controllerEvent(1, 11, 127), 0);
        for (const int note : {60, 64, 36}) midi.addEvent(juce::MidiMessage::noteOn(1, note, static_cast<juce::uint8>(100)), 0);
      }
      if (block == noteBlocks)
        for (const int note : {60, 64, 36}) midi.addEvent(juce::MidiMessage::noteOff(1, note), 0);
    } else if (block < noteBlocks) {
      for (int i = 0; i < kBlockSize; ++i) {
        const auto sample = static_cast<float>(0.25 * std::sin(phase));
        phase += 2.0 * 3.14159265358979323846 * 440.0 / kSampleRate;
        buffer.setSample(0, i, sample);
        buffer.setSample(1, i, sample);
      }
    }
    {
      const juce::ScopedLock lock(processor.getCallbackLock());
      processor.processBlock(buffer, midi);
    }
    for (int ch = 0; ch < 2; ++ch) {
      const float* samples = buffer.getReadPointer(ch);
      for (int i = 0; i < kBlockSize; ++i) {
        if (!std::isfinite(samples[i])) {
          nonFinite = true;
          continue;
        }
        peak = std::max(peak, std::abs(samples[i]));
      }
    }
  }
  seconds = std::chrono::duration<double>(Clock::now() - started).count();
  return peak;
}

// What the engine's ProcessorPreparer does before the graph or a render runs a
// processor. Message thread only.
void prepare(juce::AudioProcessor& processor, bool offline, bool wasPrepared) {
  const juce::ScopedLock lock(processor.getCallbackLock());
  if (wasPrepared) processor.releaseResources();
  processor.setNonRealtime(offline);
  processor.setRateAndBufferSizeDetails(kSampleRate, kBlockSize);
  processor.prepareToPlay(kSampleRate, kBlockSize);
  processor.reset();
}

// Keeps calling processBlock with silence at about real-time pace on its own thread,
// as the audio device does in a project, for as long as it lives: the editor is
// tested the way it is used, next to a running audio thread.
class Playback {
 public:
  explicit Playback(juce::AudioProcessor& processor) : processor_(processor), thread_([this] { run(); }) {}
  ~Playback() {
    stop_ = true;
    thread_.join();
  }
  Playback(const Playback&) = delete;
  Playback& operator=(const Playback&) = delete;

 private:
  void run() {
    const int channels = juce::jmax(2, processor_.getTotalNumInputChannels(), processor_.getTotalNumOutputChannels());
    juce::AudioBuffer<float> buffer(channels, kBlockSize);
    juce::MidiBuffer midi;
    const auto period = std::chrono::microseconds(static_cast<long long>(1.0e6 * kBlockSize / kSampleRate));
    auto next = Clock::now();
    while (!stop_) {
      buffer.clear();
      midi.clear();
      {
        const juce::ScopedLock lock(processor_.getCallbackLock());
        processor_.processBlock(buffer, midi);
      }
      next += period;
      std::this_thread::sleep_until(next);
    }
  }

  juce::AudioProcessor& processor_;
  std::atomic<bool> stop_{false};
  std::thread thread_;
};

// Sample players often load their sound in the background after they are created,
// so a silent first pass is repeated (once a second) until sound comes out or
// `waitSec` has passed.
json checkAudio(juce::AudioProcessor& processor, bool instrument, const Options& options) {
  const auto started = Clock::now();
  float peak = 0.0f;
  int attempts = 0;
  double speed = 0.0;
  bool audible = false;
  bool nonFinite = false;
  for (;;) {
    ++attempts;
    double seconds = 0.0;
    const float pass = playOnce(processor, instrument, options.noteSec, seconds, nonFinite);
    // How many times faster than real time the plugin rendered (first pass).
    if (attempts == 1) speed = std::round((options.noteSec + kTailSec) / std::max(seconds, 1.0e-6) * 10.0) / 10.0;
    peak = std::max(peak, pass);
    audible = pass >= kAudible;
    if (audible || std::chrono::duration<double>(Clock::now() - started).count() >= options.audioWaitSec) break;
    // Kept running meanwhile: some (BBC Symphony Orchestra) only load their samples
    // while they are being processed.
    const Playback playback(processor);
    juce::Thread::sleep(1000);
  }
  json audio = {{"peakDb", toDb(peak)}, {"silent", !audible}, {"speed", speed}};
  // NaN or infinite samples: a broken plugin, or a host interface it disagrees with.
  if (nonFinite) audio["nonFinite"] = true;
  if (attempts > 1) {
    audio["attempts"] = attempts;
    audio["waitedMs"] = elapsedMs(started);
  }
  return audio;
}

// True when the screenshot is one flat colour (the plugin drew nothing we could see).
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

json infoToJson(const PluginInfo& info) {
  return json{{"id", info.id},     {"name", info.name},         {"vendor", info.vendor},
              {"format", info.format}, {"category", info.category}, {"version", info.version},
              {"file", info.file}, {"instrument", info.instrument}, {"descriptionXml", info.descriptionXml}};
}

PluginInfo infoFromJson(const json& j) {
  PluginInfo info;
  info.id = j.value("id", std::string());
  info.name = j.value("name", std::string());
  info.vendor = j.value("vendor", std::string());
  info.format = j.value("format", std::string());
  info.category = j.value("category", std::string());
  info.version = j.value("version", std::string());
  info.file = j.value("file", std::string());
  info.instrument = j.value("instrument", false);
  info.descriptionXml = j.value("descriptionXml", std::string());
  return info;
}

json optionsToJson(const Options& options) {
  return json{{"editor", options.editor},
              {"editorWaitMs", options.editorWaitMs},
              {"noteSec", options.noteSec},
              {"audioWaitSec", options.audioWaitSec},
              {"dir", files::toUtf8(options.dir)}};
}

Options optionsFromJson(const json& j) {
  Options options;
  options.editor = j.value("editor", true);
  options.editorWaitMs = j.value("editorWaitMs", 2500);
  options.noteSec = j.value("noteSec", 1.0);
  options.audioWaitSec = j.value("audioWaitSec", 20.0);
  options.dir = files::fromUtf8(j.value("dir", std::string()));
  return options;
}

std::string lastLineOf(const juce::File& file) {
  juce::StringArray lines;
  lines.addLines(file.loadFileAsString());
  lines.removeEmptyStrings();
  return lines.isEmpty() ? std::string("start") : utf8(lines[lines.size() - 1]);
}

}  // namespace

json testPlugin(const PluginInfo& info, const Options& options, const Instantiate& instantiate,
                const RunOnMessageThread& onMessageThread, const Progress& progress) {
  json row = {{"id", info.id}, {"kind", info.instrument ? "instrument" : "effect"}, {"ok", false}};
  std::unique_ptr<juce::AudioProcessor> processor;
  juce::AudioProcessor* plugin = nullptr;  // the plugin itself, inside a StereoAdapter if it needed one
  std::unique_ptr<PluginEditorWindow> window;
  std::string step;
  const auto begin = [&](const char* name) {
    step = name;
    if (progress) progress(step);
  };

  try {
    begin("load");
    onMessageThread([&] {
      const auto started = Clock::now();
      processor = instantiate(info);
      row["loadMs"] = elapsedMs(started);
      plugin = &StereoAdapter::unwrap(*processor);
      row["layout"] = layoutText(*plugin);
      row["buses"] = {{"in", plugin->getBusCount(true)}, {"out", plugin->getBusCount(false)}};
      row["channels"] = {{"in", processor->getTotalNumInputChannels()}, {"out", processor->getTotalNumOutputChannels()}};
      row["stereo"] = processor->getTotalNumOutputChannels() == 2;
      if (plugin != processor.get()) row["adapter"] = true;
      row["params"] = plugin->getParameters().size();
      row["programs"] = plugin->getNumPrograms();
      row["midiIn"] = plugin->acceptsMidi();
    });

    begin("prepare");
    onMessageThread([&] {
      // Offline, as a render runs it: sample players then wait for their disk streaming.
      prepare(*processor, true, false);
      row["latency"] = processor->getLatencySamples();
    });
    begin("audio");
    row["audio"] = checkAudio(*processor, info.instrument, options);

    // After the audio check: a sample player that is still loading its default sound
    // has a nearly empty state, and restoring that one cancels the sound
    // (BBC Symphony Orchestra stays silent).
    begin("state");
    onMessageThread([&] {
      const auto started = Clock::now();
      juce::MemoryBlock first, second;
      plugin->getStateInformation(first);
      {
        const juce::ScopedLock lock(processor->getCallbackLock());
        plugin->setStateInformation(first.getData(), static_cast<int>(first.getSize()));
      }
      plugin->getStateInformation(second);
      row["state"] = {{"bytes", first.getSize()},
                      {"restored", first.getSize() > 0 && second.getSize() > 0},
                      {"identical", first == second},
                      {"ms", elapsedMs(started)}};
    });

    if (options.editor) {
      // As in a project: realtime, with the audio device processing the plugin while
      // its editor is open.
      onMessageThread([&] { prepare(*processor, false, true); });
      const Playback playback(*processor);
      json editor = json::object();
      begin("editor");
      onMessageThread([&] {
        // Not hasEditor() from this thread: for a VST3 it creates the plugin's view,
        // and Guitar Rig 7 crashes when that happens off the message thread.
        const auto started = Clock::now();
        window = std::make_unique<PluginEditorWindow>(*plugin, plugin->getName() + " (selftest)", nullptr);
        editor["openMs"] = elapsedMs(started);
        editor["has"] = !window->isGenericEditor();
        if (window->isGenericEditor()) editor["generic"] = true;
      });
      juce::Thread::sleep(options.editorWaitMs);
      begin("screenshot");
      // Editors that draw with the GPU or load their artwork late can still be one flat
      // colour: those get up to kBlankRetries more seconds.
      const juce::String name = fromUtf8(info.id).replaceCharacters(":#/\\ ", "_____");
      const juce::File png = juce::File(fromUtf8(files::toUtf8(options.dir))).getChildFile(name + ".png");
      bool blank = false;
      for (int retry = 0;; ++retry) {
        onMessageThread([&] {
          try {
            const auto [width, height] = captureWindowToPng(*window, png);
            editor["width"] = width;
            editor["height"] = height;
            editor["screenshot"] = files::toUtf8(files::fromUtf8(utf8(png.getFullPathName())));
            editor.erase("screenshotError");
            blank = isBlank(png);
          } catch (const CommandError& e) {
            editor["screenshotError"] = e.what();
            blank = false;
          }
        });
        if (!blank || retry == kBlankRetries) break;
        juce::Thread::sleep(1000);
        editor["screenshotRetries"] = retry + 1;
      }
      if (blank) editor["blank"] = true;
      begin("closeEditor");
      onMessageThread([&] { window.reset(); });
      editor["closed"] = true;
      row["editor"] = std::move(editor);
    }

    begin("release");
    onMessageThread([&] { processor->releaseResources(); });
    begin("unload");
    onMessageThread([&] {
      const auto started = Clock::now();
      processor.reset();
      row["unloadMs"] = elapsedMs(started);
    });
    row["ok"] = true;
  } catch (const CommandError& e) {
    row["error"] = std::string(e.what()) + (e.hint.empty() ? "" : " (" + e.hint + ")");
    row["failedAt"] = step;
  } catch (const std::exception& e) {
    row["error"] = std::string("unexpected: ") + e.what();
    row["failedAt"] = step;
  }

  if (window != nullptr || processor != nullptr) {
    try {
      onMessageThread([&] {
        window.reset();
        processor.reset();
      });
    } catch (const std::exception&) {
      // The message thread is gone (host shutting down): a plugin must not be
      // destroyed on this thread, so it is leaked instead.
      (void)window.release();
      (void)processor.release();
    }
  }
  return row;
}

json testPluginInChildProcess(const juce::File& hostExecutable, const PluginInfo& info, const Options& options,
                              int timeoutMs) {
  static std::atomic<int> counter{0};
  json row = {{"id", info.id}, {"kind", info.instrument ? "instrument" : "effect"}, {"ok", false}};
  const juce::String base = "maxdaw-selftest-" + juce::String(juce::Random::getSystemRandom().nextInt64() & 0xffffffff) + "-" +
                            juce::String(counter++);
  const juce::File temp = juce::File::getSpecialLocation(juce::File::tempDirectory);
  const juce::File input = temp.getChildFile(base + ".in.json");
  const juce::File output = temp.getChildFile(base + ".out.json");
  const juce::File progress = temp.getChildFile(base + ".progress");
  const auto cleanup = [&] {
    input.deleteFile();
    output.deleteFile();
    progress.deleteFile();
  };

  const auto started = Clock::now();
  try {
    files::writeTextAtomic(files::fromUtf8(utf8(input.getFullPathName())),
                           json{{"plugin", infoToJson(info)}, {"options", optionsToJson(options)}}.dump());
  } catch (const CommandError& e) {
    row["error"] = std::string("cannot hand the plugin to the test process: ") + e.what();
    return row;
  }
  juce::ChildProcess child;
  const juce::StringArray command{hostExecutable.getFullPathName(), "--selftest-plugin", input.getFullPathName(),
                                  "--selftest-out", output.getFullPathName(), "--selftest-progress", progress.getFullPathName()};
  if (!child.start(command, 0)) {
    row["error"] = "could not start the test process " + utf8(hostExecutable.getFullPathName());
    cleanup();
    return row;
  }
  const bool finished = child.waitForProcessToFinish(timeoutMs);
  if (!finished) child.kill();

  const json result = output.existsAsFile() ? json::parse(utf8(output.loadFileAsString()), nullptr, false) : json();
  if (result.is_object()) {
    row = result;
  } else {
    const std::string step = lastLineOf(progress);
    row["failedAt"] = step;
    if (finished)
      row["error"] = "the plugin crashed the test process during '" + step + "' (exit code " +
                     std::to_string(child.getExitCode()) + ")";
    else
      row["error"] = "no answer after " + std::to_string(timeoutMs / 1000) + " s during '" + step +
                     "' (hung, or waiting for a dialog nobody answered)";
  }
  row["processMs"] = elapsedMs(started);
  cleanup();
  return row;
}

bool startSelftestChildIfRequested(const juce::StringArray& commandLine) {
  if (!commandLine.contains("--selftest-plugin")) return false;
#if JUCE_WINDOWS
  // Die quietly: no "has stopped working" dialog for the parent to wait on.
  SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
#endif
  const std::string input = argumentAfter(commandLine, "--selftest-plugin");
  const std::string output = argumentAfter(commandLine, "--selftest-out");
  const std::string progressPath = argumentAfter(commandLine, "--selftest-progress");
  std::thread([input, output, progressPath] {
    int code = 2;
    try {
      const json request = json::parse(files::readText(files::fromUtf8(input)));
      const PluginInfo info = infoFromJson(request.at("plugin"));
      const Options options = optionsFromJson(request.at("options"));
      juce::AudioPluginFormatManager formats;
      for (const auto& format : hostedPluginFormats()) formats.addFormat(createPluginFormat(format));
      const MessageThreadDispatcher dispatcher;
      const juce::File progressFile(fromUtf8(progressPath));
      const json row = testPlugin(
          info, options, [&](const PluginInfo& plugin) { return instantiatePlugin(formats, plugin, kSampleRate, kBlockSize); },
          dispatcher.asFunction(), [&](const std::string& step) {
            if (progressPath.empty()) return;
            progressFile.appendText(fromUtf8(step) + "\n");
          });
      files::writeTextAtomic(files::fromUtf8(output), row.dump());
      code = 0;
    } catch (const std::exception&) {
      code = 2;
    }
    endProcessNow(code);
  }).detach();
  return true;
}

}  // namespace maxdaw::selftest
