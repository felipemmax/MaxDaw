#include "engine/plugins/PluginScanner.h"

#include <atomic>
#include <cstdlib>

#if JUCE_WINDOWS
#include <windows.h>
#endif

#include "core/commands/CommandError.h"
#include "core/util/Files.h"
#include "engine/plugins/PluginSelftest.h"

namespace maxdaw {

namespace {

std::string utf8(const juce::String& text) { return text.toStdString(); }
juce::String fromUtf8(const std::string& text) { return juce::String::fromUTF8(text.c_str()); }

std::string argumentAfter(const juce::StringArray& args, const char* flag) {
  const int index = args.indexOf(flag);
  return index >= 0 && index + 1 < args.size() ? utf8(args[index + 1].unquoted()) : std::string();
}

[[noreturn]] void endProcessNow(int code) {
#if JUCE_WINDOWS
  // Not ExitProcess: a plugin's DLL_PROCESS_DETACH is exactly the kind of code that
  // hangs or crashes, and the result is already on disk.
  TerminateProcess(GetCurrentProcess(), static_cast<UINT>(code));
#endif
  std::_Exit(code);
}

}  // namespace

std::vector<std::string> hostedPluginFormats() {
  std::vector<std::string> formats{"vst3"};
#if JUCE_PLUGINHOST_VST
  formats.push_back("vst2");
#endif
  return formats;
}

std::unique_ptr<juce::AudioPluginFormat> createPluginFormat(const std::string& format) {
  if (format == "vst3") return std::make_unique<juce::VST3PluginFormat>();
#if JUCE_PLUGINHOST_VST
  if (format == "vst2") return std::make_unique<juce::VSTPluginFormat>();
#endif
  return nullptr;
}

std::vector<PluginCandidate> findPluginFiles(const std::vector<std::string>& extraPaths) {
  std::vector<PluginCandidate> found;
  for (const auto& formatName : hostedPluginFormats()) {
    const auto format = createPluginFormat(formatName);
    juce::FileSearchPath path = format->getDefaultLocationsToSearch();
    for (const auto& extra : extraPaths) path.addIfNotAlreadyThere(juce::File(fromUtf8(extra)));
    path.removeNonExistentPaths();
    path.removeRedundantPaths();
    for (const auto& file : format->searchPathsForPlugins(path, true, false)) {
      PluginCandidate candidate{formatName, files::toUtf8(files::fromUtf8(utf8(file)))};
      const bool known = std::any_of(found.begin(), found.end(), [&](const PluginCandidate& other) {
        return other.format == candidate.format && other.file == candidate.file;
      });
      if (!known) found.push_back(std::move(candidate));
    }
  }
  return found;
}

std::optional<FileStamp> stampPluginFile(const std::string& path) {
  juce::File file(fromUtf8(path));
  if (!file.exists()) return std::nullopt;
  if (file.isDirectory()) {
    // A VST3 bundle: the binary inside is what changes on an update.
    const auto binaries = file.getChildFile("Contents").findChildFiles(juce::File::findFiles, true, "*.vst3");
    if (!binaries.isEmpty()) file = binaries.getFirst();
  }
  return FileStamp{file.getLastModificationTime().toMilliseconds(), file.isDirectory() ? 0 : file.getSize()};
}

juce::File pluginScannerExecutable() {
  const juce::File self = juce::File::getSpecialLocation(juce::File::currentExecutableFile);
  if (self.getFileNameWithoutExtension() == "maxdaw-host") return self;
  const juce::File sibling = self.getSiblingFile("maxdaw-host" + self.getFileExtension());
  return sibling.existsAsFile() ? sibling : juce::File();
}

ScanResult scanPluginInProcess(const PluginCandidate& candidate) {
  ScanResult result;
  const auto format = createPluginFormat(candidate.format);
  if (format == nullptr) {
    result.error = "this build cannot host " + candidate.format + " plugins";
    return result;
  }
  juce::OwnedArray<juce::PluginDescription> descriptions;
  format->findAllTypesForFile(descriptions, fromUtf8(candidate.file));
  for (const auto* description : descriptions) {
    ScannedPlugin plugin;
    plugin.name = utf8(description->name);
    plugin.vendor = utf8(description->manufacturerName);
    plugin.category = utf8(description->category);
    plugin.version = utf8(description->version);
    plugin.instrument = description->isInstrument;
    plugin.uid = utf8(juce::String::toHexString(description->uniqueId));
    if (const auto xml = description->createXml())
      plugin.descriptionXml = utf8(xml->toString(juce::XmlElement::TextFormat().singleLine().withoutHeader()));
    result.plugins.push_back(std::move(plugin));
  }
  result.ok = !result.plugins.empty();
  if (!result.ok) result.error = "no plugin found in the file (not a " + candidate.format + " plugin, or it refused to load)";
  return result;
}

ScanResult scanPluginInChildProcess(const juce::File& scannerExecutable, const PluginCandidate& candidate, int timeoutMs) {
  static std::atomic<int> counter{0};
  ScanResult result;
  const juce::File output = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                .getChildFile("maxdaw-scan-" + juce::String(juce::Random::getSystemRandom().nextInt64() & 0xffffffff) +
                                              "-" + juce::String(counter++) + ".json");
  output.deleteFile();

  juce::ChildProcess child;
  const juce::StringArray command{scannerExecutable.getFullPathName(), "--scan-plugin", fromUtf8(candidate.file),
                                  "--scan-format", fromUtf8(candidate.format), "--scan-out", output.getFullPathName()};
  if (!child.start(command, 0)) {
    result.error = "could not start the scanner process";
    return result;
  }
  const bool finished = child.waitForProcessToFinish(timeoutMs);
  if (!finished) child.kill();

  if (output.existsAsFile()) {
    // A result on disk counts even if the plugin then crashed on unload.
    result = scanResultFromJson(json::parse(utf8(output.loadFileAsString()), nullptr, false));
    output.deleteFile();
    return result;
  }
  if (!finished)
    result.error = "timed out after " + std::to_string(timeoutMs / 1000) + " s while scanning (hung, or waiting on a dialog)";
  else
    result.error = "crashed while scanning (exit code " + std::to_string(child.getExitCode()) + ")";
  return result;
}

bool runPluginScanChildIfRequested(const juce::StringArray& commandLine) {
  if (selftest::startSelftestChildIfRequested(commandLine)) return true;
  if (!commandLine.contains("--scan-plugin")) return false;
#if JUCE_WINDOWS
  // Die quietly: no "has stopped working" dialog for the parent to time out on.
  SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
#endif
  const PluginCandidate candidate{argumentAfter(commandLine, "--scan-format"), argumentAfter(commandLine, "--scan-plugin")};
  const std::string output = argumentAfter(commandLine, "--scan-out");
  int exitCode = 2;
  if (!candidate.file.empty() && !output.empty()) {
    ScanResult result;
    try {
      result = scanPluginInProcess(candidate.format.empty() ? PluginCandidate{"vst3", candidate.file} : candidate);
    } catch (const std::exception& e) {
      result.error = e.what();
    }
    try {
      files::writeTextAtomic(files::fromUtf8(output), scanResultToJson(result).dump());
      exitCode = result.ok ? 0 : 1;
    } catch (const std::exception&) {
      exitCode = 2;
    }
  }
  endProcessNow(exitCode);
}

}  // namespace maxdaw
