#include <map>

#include <catch2/catch_test_macros.hpp>

#include "PluginTestSupport.h"
#include "engine/plugins/PluginCatalog.h"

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

}  // namespace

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
