#include <algorithm>
#include <cstdint>
#include <fstream>
#include <map>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "PluginTestSupport.h"
#include "engine/plugins/PluginCatalog.h"
#include "engine/plugins/PluginScanner.h"

using namespace maxdaw;
using namespace maxdaw::test;

namespace {

// Stands in for the file system and for the scanner child process.
struct FakeMachine {
  std::map<std::string, FileStamp> files;         // what exists
  std::map<std::string, ScanResult> behaviour;    // what scanning it gives
  std::vector<std::string> scanned;               // every scanner call, in order
  std::mutex mutex;

  void install(const std::string& file, std::vector<ScannedPlugin> plugins, long long mtime = 100) {
    files[file] = FileStamp{mtime, 1000};
    behaviour[file] = ScanResult{true, {}, std::move(plugins)};
  }
  void installBroken(const std::string& file, const std::string& error) {
    files[file] = FileStamp{100, 1000};
    behaviour[file] = ScanResult{false, error, {}};
  }

  std::vector<PluginCandidate> candidates() const {
    std::vector<PluginCandidate> found;
    for (const auto& [file, stamp] : files) found.push_back({file.find(".dll") != std::string::npos ? "vst2" : "vst3", file});
    return found;
  }
  PluginCatalog::Scanner scanner() {
    return [this](const PluginCandidate& candidate) {
      const std::lock_guard lock(mutex);
      scanned.push_back(candidate.file);
      return behaviour.at(candidate.file);
    };
  }
  PluginCatalog::Stamper stamper() {
    return [this](const std::string& file) -> std::optional<FileStamp> {
      const auto found = files.find(file);
      return found == files.end() ? std::nullopt : std::optional<FileStamp>(found->second);
    };
  }
  PluginCatalog::Summary update(PluginCatalog& catalog, PluginCatalog::UpdateOptions options = {}) {
    scanned.clear();
    return catalog.update(candidates(), scanner(), stamper(), options);
  }
};

ScannedPlugin plugin(const std::string& name, bool instrument, const std::string& uid, const std::string& vendor = "Vendor") {
  ScannedPlugin p;
  p.name = name;
  p.vendor = vendor;
  p.category = instrument ? "Instrument|Synth" : "Fx";
  p.version = "1.0";
  p.instrument = instrument;
  p.uid = uid;
  p.descriptionXml = "<PLUGIN name=\"" + name + "\"/>";
  return p;
}

std::vector<std::string> idsOf(const PluginCatalog& catalog) {
  std::vector<std::string> ids;
  for (const auto& info : catalog.plugins()) ids.push_back(info.id);
  return ids;
}

// The smallest DLL image the VST2 check reads: PE headers, one section holding an
// export directory with `exports` as its names. pe32Plus = 64-bit header layout.
void writePeImage(const std::filesystem::path& file, std::uint16_t machine, bool pe32Plus,
                  const std::vector<std::string>& exports) {
  std::vector<char> image(0x400, 0);
  const auto put16 = [&](std::size_t at, std::uint32_t value) {
    image[at] = static_cast<char>(value & 0xFF);
    image[at + 1] = static_cast<char>((value >> 8) & 0xFF);
  };
  const auto put32 = [&](std::size_t at, std::uint32_t value) {
    put16(at, value & 0xFFFF);
    put16(at + 2, value >> 16);
  };
  image[0] = 'M';
  image[1] = 'Z';
  put32(0x3C, 0x40);  // where the PE header is
  image[0x40] = 'P';
  image[0x41] = 'E';
  put16(0x44, machine);
  put16(0x46, 1);  // one section
  const std::uint16_t optionalSize = pe32Plus ? 240 : 224;
  put16(0x54, optionalSize);
  const std::size_t optional = 0x58;
  put16(optional, pe32Plus ? 0x20b : 0x10b);
  put32(optional + (pe32Plus ? 108 : 92), 16);  // data directory count
  const std::size_t directories = optional + (pe32Plus ? 112 : 96);
  put32(directories, 0x1000);  // export directory: RVA, size
  put32(directories + 4, 0x100);
  const std::size_t section = optional + optionalSize;
  put32(section + 8, 0x200);    // virtual size
  put32(section + 12, 0x1000);  // virtual address
  put32(section + 16, 0x200);   // raw size
  put32(section + 20, 0x200);   // raw offset
  put32(0x200 + 24, static_cast<std::uint32_t>(exports.size()));
  put32(0x200 + 32, 0x1040);  // the name pointer table
  for (std::size_t i = 0; i < exports.size(); ++i) {
    put32(0x240 + 4 * i, static_cast<std::uint32_t>(0x1080 + 0x20 * i));
    std::copy(exports[i].begin(), exports[i].end(), image.begin() + static_cast<std::ptrdiff_t>(0x280 + 0x20 * i));
  }
  std::filesystem::create_directories(file.parent_path());
  std::ofstream(file, std::ios::binary).write(image.data(), static_cast<std::streamsize>(image.size()));
}

}  // namespace

TEST_CASE("VST2 plugin files are recognised from their headers, not loaded", "[plugins][vst2]") {
  TempDir dir;
  const auto folder = dir.path() / files::fromUtf8("Plug-ins ção");
  writePeImage(folder / "Synth x64.dll", 0x8664, true, {"InitDll", "VSTPluginMain"});
  writePeImage(folder / "Old.dll", 0x014c, false, {"main"});
  writePeImage(folder / "Arm.dll", 0xAA64, true, {"VSTPluginMain"});
  writePeImage(folder / "sub" / "Deep.dll", 0x8664, true, {"VSTPluginMain"});
  writePeImage(folder / "Factory.dll", 0x8664, true, {"GetPluginFactory", "InitDll"});  // not VST2
  std::ofstream(folder / "readme.dll") << "not a DLL at all";

  // The machine's own VST2 folders are searched too: keep what is under this folder.
  const std::string leaf = files::toUtf8(dir.path().filename());
  std::map<std::string, json> found;
  for (const auto& entry : findUnhostedPluginFiles({files::toUtf8(folder)})) {
    const std::string file = entry.at("file").get<std::string>();
    if (file.find(leaf) == std::string::npos) continue;
    CHECK_THAT(file, Catch::Matchers::ContainsSubstring("Plug-ins ção"));
    found[file.substr(file.find_last_of("/\\") + 1)] = entry;
  }

  CHECK(inspectVst2Binary(juce::File(juce::String::fromUTF8(files::toUtf8(folder / "Synth x64.dll").c_str()))) == Vst2Binary::x64);
  CHECK(inspectVst2Binary(juce::File(juce::String::fromUTF8(files::toUtf8(folder / "Old.dll").c_str()))) == Vst2Binary::x86);
  CHECK(inspectVst2Binary(juce::File(juce::String::fromUTF8(files::toUtf8(folder / "Factory.dll").c_str()))) == Vst2Binary::notVst2);

  // Plugins for another processor are skipped in every build.
  CHECK_THAT(found.at("Old.dll").at("reason").get<std::string>(), Catch::Matchers::ContainsSubstring("32-bit"));
  CHECK_THAT(found.at("Arm.dll").at("reason").get<std::string>(), Catch::Matchers::ContainsSubstring("another processor"));
  CHECK(found.count("Factory.dll") == 0);
  CHECK(found.count("readme.dll") == 0);
  for (const auto& [name, entry] : found) CHECK(entry.at("format") == "vst2");

  // The x64 ones are scan candidates when VST2 is compiled in, skipped otherwise.
  std::vector<std::string> candidates;
  for (const auto& candidate : findPluginFiles({files::toUtf8(folder)}))
    if (candidate.format == "vst2" && candidate.file.find(leaf) != std::string::npos)
      candidates.push_back(candidate.file.substr(candidate.file.find_last_of("/\\") + 1));
  std::sort(candidates.begin(), candidates.end());
  const auto formats = hostedPluginFormats();
  if (std::find(formats.begin(), formats.end(), "vst2") != formats.end()) {
    CHECK(candidates == std::vector<std::string>{"Deep.dll", "Synth x64.dll"});
    CHECK(found.size() == 2);
    return;
  }
  CHECK(candidates.empty());
  REQUIRE(found.size() == 4);
  CHECK_THAT(found.at("Synth x64.dll").at("reason").get<std::string>(), Catch::Matchers::ContainsSubstring("MAXDAW_VST2"));
  CHECK_THAT(found.at("Deep.dll").at("reason").get<std::string>(), Catch::Matchers::ContainsSubstring("MAXDAW_VST2"));
}

TEST_CASE("skipped plugin files are kept in the plugin cache", "[plugins][catalog][vst2]") {
  TempDir dir;
  const json skipped = json::array({json{{"file", "C:/VstPlugins/Velho ção.dll"}, {"format", "vst2"}, {"reason", "r"}}});
  {
    PluginCatalog catalog(dir.path() / "plugin-cache.json");
    CHECK(catalog.skipped().empty());
    catalog.setSkipped(skipped.get<std::vector<json>>());
  }
  PluginCatalog reloaded(dir.path() / "plugin-cache.json");
  reloaded.load();
  REQUIRE(reloaded.skipped().size() == 1);
  CHECK(reloaded.skipped()[0] == skipped[0]);
}

TEST_CASE("the plugin cache scans only new and changed files", "[plugins][catalog]") {
  TempDir dir;
  FakeMachine machine;
  machine.install("C:/VST3/Kontakt 8.vst3", {plugin("Kontakt 8", true, "a1")});
  machine.install("C:/VST3/Solid EQ.vst3", {plugin("Solid EQ", false, "b2")});

  PluginCatalog catalog(dir.path() / "plugin-cache.json");
  auto summary = machine.update(catalog);
  CHECK(summary.files == 2);
  CHECK(summary.scanned == 2);
  CHECK(summary.cached == 0);
  CHECK(summary.plugins == 2);
  CHECK(idsOf(catalog) == std::vector<std::string>{"vst3:Kontakt 8", "vst3:Solid EQ"});
  CHECK(std::filesystem::exists(dir.path() / "plugin-cache.json"));

  // Nothing changed: nothing is scanned.
  summary = machine.update(catalog);
  CHECK(summary.scanned == 0);
  CHECK(summary.cached == 2);
  CHECK(machine.scanned.empty());

  // One file was updated, one is new.
  machine.install("C:/VST3/Solid EQ.vst3", {plugin("Solid EQ", false, "b2", "Native Instruments")}, 200);
  machine.install("C:/VST3/Hype.vst3", {plugin("Hype", true, "c3")});
  summary = machine.update(catalog);
  CHECK(summary.scanned == 2);
  CHECK(summary.cached == 1);
  CHECK(machine.scanned == std::vector<std::string>{"C:/VST3/Hype.vst3", "C:/VST3/Solid EQ.vst3"});
  const auto plugins = catalog.plugins();
  REQUIRE(plugins.size() == 3);
  CHECK(plugins[2].vendor == "Native Instruments");
  CHECK(plugins[2].file == "C:/VST3/Solid EQ.vst3");
  CHECK(plugins[0].instrument);
  CHECK_FALSE(plugins[2].instrument);

  // rescan ignores the cache.
  PluginCatalog::UpdateOptions rescan;
  rescan.rescan = true;
  rescan.parallelism = 3;
  summary = machine.update(catalog, rescan);
  CHECK(summary.scanned == 3);
  CHECK(machine.scanned.size() == 3);

  // An uninstalled plugin leaves the catalogue.
  machine.files.erase("C:/VST3/Hype.vst3");
  summary = machine.update(catalog);
  CHECK(summary.removed == 1);
  CHECK(idsOf(catalog) == std::vector<std::string>{"vst3:Kontakt 8", "vst3:Solid EQ"});

  // The cache survives a restart, and a second run still scans nothing.
  PluginCatalog reloaded(dir.path() / "plugin-cache.json");
  reloaded.load();
  CHECK(idsOf(reloaded) == idsOf(catalog));
  CHECK(reloaded.plugins()[0].descriptionXml == catalog.plugins()[0].descriptionXml);
  summary = machine.update(reloaded);
  CHECK(summary.scanned == 0);
  CHECK(summary.cached == 2);
}

TEST_CASE("a plugin that fails to scan is blacklisted until asked again", "[plugins][catalog]") {
  TempDir dir;
  FakeMachine machine;
  machine.install("C:/VST3/Good.vst3", {plugin("Good", true, "a1")});
  machine.installBroken("C:/VST3/Crashy.vst3", "crashed while scanning (exit code -1073741819)");

  PluginCatalog catalog(dir.path() / "plugin-cache.json");
  auto summary = machine.update(catalog);
  CHECK(summary.scanned == 2);
  CHECK(summary.failed == 1);
  REQUIRE(summary.failures.size() == 1);
  CHECK(summary.failures[0]["file"] == "C:/VST3/Crashy.vst3");
  CHECK(summary.failures[0]["error"] == "crashed while scanning (exit code -1073741819)");
  CHECK(idsOf(catalog) == std::vector<std::string>{"vst3:Good"});
  CHECK(catalog.failures().size() == 1);

  // Not tried again on an ordinary scan, also not after a restart.
  PluginCatalog reloaded(dir.path() / "plugin-cache.json");
  reloaded.load();
  summary = machine.update(reloaded);
  CHECK(summary.scanned == 0);
  CHECK(summary.failed == 1);
  CHECK(machine.scanned.empty());

  // retryFailed tries the blacklisted file only; this time it works.
  machine.behaviour["C:/VST3/Crashy.vst3"] = ScanResult{true, {}, {plugin("Crashy", false, "f0")}};
  PluginCatalog::UpdateOptions retry;
  retry.retryFailed = true;
  summary = machine.update(reloaded, retry);
  CHECK(machine.scanned == std::vector<std::string>{"C:/VST3/Crashy.vst3"});
  CHECK(summary.failed == 0);
  CHECK(idsOf(reloaded) == std::vector<std::string>{"vst3:Crashy", "vst3:Good"});

  // An update of the file (new mtime) is also a reason to try a blacklisted one again.
  machine.installBroken("C:/VST3/Hang.vst3", "timed out after 90 s");
  machine.update(reloaded);
  machine.files["C:/VST3/Hang.vst3"].mtime = 999;
  machine.behaviour["C:/VST3/Hang.vst3"] = ScanResult{true, {}, {plugin("Hang", false, "aa")}};
  summary = machine.update(reloaded);
  CHECK(machine.scanned == std::vector<std::string>{"C:/VST3/Hang.vst3"});
  CHECK(summary.failed == 0);

  // A scanner that throws is a failed scan, not a failed command.
  machine.install("C:/VST3/Thrower.vst3", {});
  auto throwing = [](const PluginCandidate&) -> ScanResult { throw std::runtime_error("boom"); };
  summary = reloaded.update(machine.candidates(), throwing, machine.stamper(), {});
  CHECK(summary.failed == 1);
  CHECK(summary.failures[0]["error"] == "boom");
}

TEST_CASE("plugin ids: shells, duplicate names, formats and duplicate installs", "[plugins][catalog]") {
  FakeMachine machine;
  // A shell file holds several plugins.
  machine.install("C:/VST3/Reaktor 6.vst3", {plugin("Reaktor 6", true, "10"), plugin("Reaktor 6 FX", false, "11"), plugin("Reaktor 6 MIDIFX", false, "12")});
  // Two different plugins with one name.
  machine.install("C:/VST3/A/Comp.vst3", {plugin("Comp", false, "aaaa", "Vendor A")});
  machine.install("C:/VST3/B/Comp.vst3", {plugin("Comp", false, "bbbb", "Vendor B")});
  // The same plugin installed twice, and its VST2 twin.
  machine.install("C:/VST3/Electric.vst3", {plugin("Electric", true, "e1")});
  machine.install("C:/VST3/copy/Electric.vst3", {plugin("Electric", true, "e1")});
  machine.install("C:/VstPlugins/Electric.dll", {plugin("Electric", true, "e1")});

  PluginCatalog catalog;  // in memory
  machine.update(catalog);
  CHECK(idsOf(catalog) == std::vector<std::string>{"vst3:Comp#aaaa", "vst3:Comp#bbbb", "vst3:Electric", "vst3:Reaktor 6",
                                                   "vst3:Reaktor 6 FX", "vst3:Reaktor 6 MIDIFX", "vst2:Electric"});
  CHECK(catalog.plugins()[2].file == "C:/VST3/Electric.vst3");

  // Extra search paths are remembered once each.
  TempDir dir;
  PluginCatalog persisted(dir.path() / "cache.json");
  persisted.addExtraPaths({"D:/MoreVst", "D:/MoreVst", "E:/Other"});
  PluginCatalog reloaded(dir.path() / "cache.json");
  reloaded.load();
  CHECK(reloaded.extraPaths() == std::vector<std::string>{"D:/MoreVst", "E:/Other"});

  // A damaged cache file is an empty catalogue, not an error.
  files::writeTextAtomic(dir.path() / "cache.json", "{ this is not json");
  PluginCatalog damaged(dir.path() / "cache.json");
  damaged.load();
  CHECK(damaged.plugins().empty());

  // The scanner result survives its trip through the child's JSON file.
  ScanResult result{true, {}, {plugin("Reaktor 6", true, "10")}};
  const ScanResult back = scanResultFromJson(json::parse(scanResultToJson(result).dump()));
  CHECK(back.ok);
  REQUIRE(back.plugins.size() == 1);
  CHECK(back.plugins[0] == result.plugins[0]);
  CHECK_FALSE(scanResultFromJson(json()).ok);
}
