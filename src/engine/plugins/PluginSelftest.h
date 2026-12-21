#pragma once

#include <filesystem>
#include <functional>
#include <memory>
#include <string>

#include <juce_audio_processors/juce_audio_processors.h>

#include "core/Json.h"
#include "engine/plugins/PluginCatalog.h"

// The plugin self-test behind selftest.plugins: loads one real plugin the way a
// project would and reports whether each thing MaxDaw needs from it works on this
// machine (stereo layout, parameters, state round-trip, audio, editor, screenshot).
//
// By default each plugin is tested in a child process (maxdaw-host --selftest-plugin),
// like the scan: a plugin that crashes or hangs (for example on a dialog nobody
// answers) gives a row naming the step it reached instead of taking the host down.
// In-process mode runs the same steps inside the running host.

namespace maxdaw::selftest {

// What the plugins under test are prepared for.
inline constexpr double kSampleRate = 48000.0;
inline constexpr int kBlockSize = 512;

struct Options {
  bool editor = true;          // open the editor, take a screenshot, close it
  int editorWaitMs = 2500;     // time the editor gets to paint before the screenshot
  double noteSec = 1.0;        // how long the test notes are held
  double audioWaitSec = 20.0;  // how long a silent plugin gets to finish loading its sound
  std::filesystem::path dir;   // where screenshots go
};

using RunOnMessageThread = std::function<void(const std::function<void()>&)>;
using Instantiate = std::function<std::unique_ptr<juce::AudioProcessor>(const PluginInfo&)>;
using Progress = std::function<void(const std::string& step)>;

// Tests one plugin. Must be called from a thread that is NOT the message thread:
// loading, state, the editor and destruction go through `onMessageThread`, audio is
// processed on the calling thread as an offline render would. Never throws; a
// failure is the row's "error". `progress` is told each step before it starts.
json testPlugin(const PluginInfo& plugin, const Options& options, const Instantiate& instantiate,
                const RunOnMessageThread& onMessageThread, const Progress& progress = {});

// Runs testPlugin in a child `hostExecutable --selftest-plugin ...` and waits for it
// at most `timeoutMs`. Never throws.
json testPluginInChildProcess(const juce::File& hostExecutable, const PluginInfo& plugin, const Options& options,
                              int timeoutMs);

// Child side, called through runPluginScanChildIfRequested (PluginScanner.h). When
// the command line asks for a self-test it starts it on a background thread and
// returns true: the caller must return into the message loop without starting
// anything else; the process ends itself when the test is done.
bool startSelftestChildIfRequested(const juce::StringArray& commandLine);

}  // namespace maxdaw::selftest
