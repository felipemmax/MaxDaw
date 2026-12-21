#include "engine/plugins/PluginScanner.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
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

// --- VST2 files ------------------------------------------------------------------------
// Recognised from their PE headers, without loading them: a VST2 plugin is a DLL that
// exports VSTPluginMain (or, older, "main"). The VST2 folders also hold helper DLLs,
// and only plugins MaxDaw can load (x64, VST2 compiled in) are worth a scanner process.

class PeReader {
 public:
  explicit PeReader(const juce::File& file) : stream_(file) {}

  Vst2Binary inspect() {
    if (!stream_.openedOk() || u16(0) != 0x5A4D) return Vst2Binary::notVst2;  // "MZ"
    const std::uint32_t pe = u32(0x3C);
    if (u32(pe) != 0x00004550) return Vst2Binary::notVst2;  // "PE\0\0"
    const std::uint16_t machine = u16(pe + 4);
    const std::uint16_t sectionCount = u16(pe + 6);
    const std::uint16_t optionalSize = u16(pe + 20);
    const std::uint32_t optional = pe + 24;
    const std::uint16_t magic = u16(optional);
    if (magic != 0x10b && magic != 0x20b) return Vst2Binary::notVst2;
    const std::uint32_t directories = optional + (magic == 0x20b ? 112u : 96u);
    if (u32(optional + (magic == 0x20b ? 108u : 92u)) < 1) return Vst2Binary::notVst2;
    const std::uint32_t exportRva = u32(directories);
    sections_ = optional + optionalSize;
    sectionCount_ = std::min<std::uint16_t>(sectionCount, 96);
    const auto exports = offsetOf(exportRva);
    if (exportRva == 0 || !exports) return Vst2Binary::notVst2;
    const std::uint32_t nameCount = std::min<std::uint32_t>(u32(*exports + 24), 65536);
    const auto names = offsetOf(u32(*exports + 32));
    if (!names) return Vst2Binary::notVst2;
    for (std::uint32_t i = 0; i < nameCount; ++i) {
      const auto name = offsetOf(u32(*names + 4 * i));
      if (!name) continue;
      const std::string exported = text(*name, 32);
      if (exported == "VSTPluginMain" || exported == "main") {
        if (machine == 0x8664) return Vst2Binary::x64;
        if (machine == 0x014c) return Vst2Binary::x86;
        return Vst2Binary::other;
      }
    }
    return Vst2Binary::notVst2;
  }

 private:
  std::uint32_t u32(std::int64_t at) {
    std::uint8_t bytes[4] = {};
    if (!read(at, bytes, 4)) return 0;
    return static_cast<std::uint32_t>(bytes[0] | (bytes[1] << 8) | (bytes[2] << 16)) |
           (static_cast<std::uint32_t>(bytes[3]) << 24);
  }
  std::uint16_t u16(std::int64_t at) {
    std::uint8_t bytes[2] = {};
    if (!read(at, bytes, 2)) return 0;
    return static_cast<std::uint16_t>(bytes[0] | (bytes[1] << 8));
  }
  std::string text(std::int64_t at, int maxLength) {
    char buffer[64] = {};
    const int length = std::min(maxLength, static_cast<int>(sizeof(buffer)) - 1);
    if (!stream_.setPosition(at)) return {};
    const int got = stream_.read(buffer, length);
    return std::string(buffer, static_cast<std::size_t>(std::max(0, got))).c_str();
  }
  bool read(std::int64_t at, std::uint8_t* out, int count) {
    return stream_.setPosition(at) && stream_.read(out, count) == count;
  }
  // File offset of a relative virtual address, through the section table.
  std::optional<std::uint32_t> offsetOf(std::uint32_t rva) {
    for (std::uint16_t i = 0; i < sectionCount_; ++i) {
      const std::uint32_t header = sections_ + 40u * i;
      const std::uint32_t address = u32(header + 12);
      const std::uint32_t size = std::max(u32(header + 8), u32(header + 16));
      if (rva >= address && rva < address + size) return rva - address + u32(header + 20);
    }
    return std::nullopt;
  }

  juce::FileInputStream stream_;
  std::uint32_t sections_ = 0;
  std::uint16_t sectionCount_ = 0;
};

// Where VST2 plugins are installed on Windows: what JUCE's VST2 format searches
// (VST_PATH, the registry's VSTPluginsPath, Program Files\Steinberg\VstPlugins and
// Program Files\VstPlugins) plus the newer Common Files\VST2.
juce::FileSearchPath vst2Locations(const std::vector<std::string>& extraPaths) {
  juce::FileSearchPath path;
#if JUCE_WINDOWS
  for (const auto& entry : juce::StringArray::fromTokens(juce::SystemStats::getEnvironmentVariable("VST_PATH", {}), ";", ""))
    if (entry.trim().isNotEmpty()) path.addIfNotAlreadyThere(juce::File(entry.trim()));
  for (const char* key : {"HKEY_LOCAL_MACHINE\\Software\\VST\\VSTPluginsPath", "HKEY_CURRENT_USER\\Software\\VST\\VSTPluginsPath"})
    if (const auto value = juce::WindowsRegistry::getValue(key); value.isNotEmpty() && juce::File::isAbsolutePath(value))
      path.addIfNotAlreadyThere(juce::File(value));
  const auto programFiles = juce::File::getSpecialLocation(juce::File::globalApplicationsDirectory);
  path.addIfNotAlreadyThere(programFiles.getChildFile("Steinberg").getChildFile("VstPlugins"));
  path.addIfNotAlreadyThere(programFiles.getChildFile("VstPlugins"));
  path.addIfNotAlreadyThere(programFiles.getChildFile("Common Files").getChildFile("VST2"));
#endif
  for (const auto& extra : extraPaths) path.addIfNotAlreadyThere(juce::File(fromUtf8(extra)));
  path.removeNonExistentPaths();
  path.removeRedundantPaths();
  return path;
}

struct Vst2File {
  std::string file;  // UTF-8, as the catalogue stores it
  Vst2Binary binary = Vst2Binary::notVst2;
};

// Every VST2 plugin binary (of any processor) under the VST2 locations.
std::vector<Vst2File> findVst2Files(const std::vector<std::string>& extraPaths) {
  const juce::FileSearchPath path = vst2Locations(extraPaths);
  std::vector<Vst2File> found;
  std::vector<std::string> seen;
  for (int i = 0; i < path.getNumPaths(); ++i) {
    for (const auto& file : path[i].findChildFiles(juce::File::findFiles, true, "*.dll")) {
      std::string name = files::toUtf8(files::fromUtf8(utf8(file.getFullPathName())));
      if (std::find(seen.begin(), seen.end(), name) != seen.end()) continue;
      seen.push_back(name);
      const Vst2Binary binary = PeReader(file).inspect();
      if (binary != Vst2Binary::notVst2) found.push_back({std::move(name), binary});
    }
  }
  return found;
}

bool vst2IsHosted() {
  const auto formats = hostedPluginFormats();
  return std::find(formats.begin(), formats.end(), "vst2") != formats.end();
}

// What the catalogue calls a scanned plugin. JUCE names a VST2 plugin after its file
// ("Hype_x64", "MPC Beats64"); the name the plugin gives itself ("Hype") is what a
// user types and what its VST3 build is called. A shell's sub-plugins already carry
// their own names.
std::string catalogNameOf(const juce::PluginDescription& description) {
  if (description.pluginFormatName == "VST" && !description.hasSharedContainer && description.descriptiveName.trim().isNotEmpty())
    return utf8(description.descriptiveName.trim());
  return utf8(description.name);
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

Vst2Binary inspectVst2Binary(const juce::File& file) { return PeReader(file).inspect(); }

std::vector<PluginCandidate> findPluginFiles(const std::vector<std::string>& extraPaths) {
  std::vector<PluginCandidate> found;
  for (const auto& formatName : hostedPluginFormats()) {
#if JUCE_WINDOWS
    if (formatName == "vst2") {
      // Not JUCE's search, which offers every DLL in the folders (and splits VST_PATH
      // at the drive letter's colon).
      for (auto& vst2 : findVst2Files(extraPaths))
        if (vst2.binary == Vst2Binary::x64) found.push_back({formatName, std::move(vst2.file)});
      continue;
    }
#endif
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

std::vector<json> findUnhostedPluginFiles(const std::vector<std::string>& extraPaths) {
  std::vector<json> skipped;
  const bool hosted = vst2IsHosted();
  for (auto& vst2 : findVst2Files(extraPaths)) {
    if (vst2.binary == Vst2Binary::x64 && hosted) continue;
    // Short: an agent reads one per file. AGENTS.md explains MAXDAW_VST2.
    std::string reason = "VST2 hosting not compiled in (configure with -DMAXDAW_VST2=ON)";
    if (vst2.binary == Vst2Binary::x86) reason = "32-bit VST2; MaxDaw is 64-bit";
    if (vst2.binary == Vst2Binary::other) reason = "VST2 for another processor; MaxDaw is x64";
    skipped.push_back(json{{"file", std::move(vst2.file)}, {"format", "vst2"}, {"reason", std::move(reason)}});
  }
  return skipped;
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

ScannedPlugin scannedPluginFrom(const juce::PluginDescription& description) {
  ScannedPlugin plugin;
  plugin.name = catalogNameOf(description);
  plugin.vendor = utf8(description.manufacturerName);
  plugin.category = utf8(description.category);
  plugin.version = utf8(description.version);
  plugin.instrument = description.isInstrument;
  plugin.uid = utf8(juce::String::toHexString(description.uniqueId));
  if (const auto xml = description.createXml())
    plugin.descriptionXml = utf8(xml->toString(juce::XmlElement::TextFormat().singleLine().withoutHeader()));
  return plugin;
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
  for (const auto* description : descriptions) result.plugins.push_back(scannedPluginFrom(*description));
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
