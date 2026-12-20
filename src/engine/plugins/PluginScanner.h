#pragma once

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <juce_audio_processors/juce_audio_processors.h>

#include "engine/plugins/PluginCatalog.h"

// Finding and scanning plugin files. A scan loads the plugin's code, which may crash
// or hang, so the host never scans in its own process: it starts
//   maxdaw-host --scan-plugin <file> --scan-format vst3 --scan-out <json file>
// for every file, with a timeout. A child that crashes, hangs or writes nothing
// blacklists that one file and nothing else.

namespace maxdaw {

// Formats this build can host: "vst3", plus "vst2" when built with JUCE_PLUGINHOST_VST.
std::vector<std::string> hostedPluginFormats();
// nullptr for a format this build cannot host.
std::unique_ptr<juce::AudioPluginFormat> createPluginFormat(const std::string& format);

// Plugin files in the formats' standard locations plus `extraPaths` (recursive).
// Only looks at the file system; loads nothing.
std::vector<PluginCandidate> findPluginFiles(const std::vector<std::string>& extraPaths);
// Size and modification time of a plugin file or bundle; nullopt when it is gone.
std::optional<FileStamp> stampPluginFile(const std::string& file);

// The executable that implements --scan-plugin: this process's own executable when
// it is maxdaw-host, otherwise the maxdaw-host next to it. Empty when there is none.
juce::File pluginScannerExecutable();
// Scans one file in a child process. Never throws; a failure is in the result.
ScanResult scanPluginInChildProcess(const juce::File& scannerExecutable, const PluginCandidate& candidate,
                                    int timeoutMs);
// Scans in THIS process (what the child does; also used by tests of the plumbing).
ScanResult scanPluginInProcess(const PluginCandidate& candidate);

// Child side of the scan and of the plugin self-test (PluginSelftest.h). Call first
// thing in the host's initialise(): when the command line asks for a child job,
// nothing of the host may be started. A scan runs right here, writes its result and
// ends the process; a self-test starts on a background thread and this returns
// true, so the caller returns into the message loop the test needs (the process
// ends itself when the test is done). Returns false for a normal host start.
bool runPluginScanChildIfRequested(const juce::StringArray& commandLine);

}  // namespace maxdaw
