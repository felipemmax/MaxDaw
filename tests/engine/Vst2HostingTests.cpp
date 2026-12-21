#include <algorithm>
#include <map>
#include <thread>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "GraphTestSupport.h"
#include "PluginTestSupport.h"
#include "engine/plugins/PluginCatalog.h"
#include "engine/plugins/PluginPlayHead.h"
#include "engine/plugins/PluginScanner.h"

// VST2 hosting without a VST2 plugin: naming, the catalogue next to VST3 builds of
// the same plugins, and the transport plugins read from their play head.

using namespace maxdaw;
using Catch::Approx;

namespace {

ScannedPlugin scanned(const std::string& name, const std::string& uid) {
  ScannedPlugin plugin;
  plugin.name = name;
  plugin.vendor = "AIR Music Technology";
  plugin.category = "Synth";
  plugin.version = "1.2.0.0";
  plugin.instrument = true;
  plugin.uid = uid;
  plugin.descriptionXml = "<PLUGIN name=\"" + name + "\"/>";
  return plugin;
}

// Hype as VST3 and VST2, a VST2-only plugin, and a VST2 shell holding two plugins.
struct InstalledPlugins {
  std::map<std::string, ScanResult> files{
      {"C:/Program Files/Common Files/VST3/Hype.vst3", {true, {}, {scanned("Hype", "48797065")}}},
      {"C:/Program Files/Steinberg/VstPlugins/Hype_x64.dll", {true, {}, {scanned("Hype", "536d5379")}}},
      {"C:/Program Files/Steinberg/VstPlugins/MPC Beats64.dll", {true, {}, {scanned("MPC Beats", "4d706342")}}},
      {"C:/Program Files/VstPlugins/Shell.dll", {true, {}, {scanned("Alpha", "41000001"), scanned("Beta", "42000002")}}},
  };

  PluginCatalog::Summary installInto(PluginCatalog& catalog) const {
    std::vector<PluginCandidate> found;
    for (const auto& [file, result] : files) found.push_back({file.ends_with(".dll") ? "vst2" : "vst3", file});
    return catalog.update(
        found, [this](const PluginCandidate& candidate) { return files.at(candidate.file); },
        [](const std::string&) { return std::optional<FileStamp>(FileStamp{100, 1000}); }, {});
  }
};

std::vector<std::string> idsIn(const json& list) {
  std::vector<std::string> ids;
  for (const auto& plugin : list.at("plugins")) ids.push_back(plugin.at("id").get<std::string>());
  return ids;
}

bool contains(const std::vector<std::string>& ids, const std::string& id) {
  return std::find(ids.begin(), ids.end(), id) != ids.end();
}

// Records the position its play head reports while it is processed.
class PositionProbe final : public graphtest::TestProcessor {
 public:
  PositionProbe() : TestProcessor(true) {}
  void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override {
    buffer.clear();
    if (auto* head = getPlayHead()) seen = head->getPosition();
  }
  juce::Optional<juce::AudioPlayHead::PositionInfo> seen;
};

}  // namespace

TEST_CASE("the VST2 and VST3 builds of a plugin have the same comparable name", "[plugins][vst2]") {
  CHECK(comparablePluginName("Hype_x64") == "hype");
  CHECK(comparablePluginName("Hype") == "hype");
  CHECK(comparablePluginName("MPC Beats64") == comparablePluginName("MPC Beats"));
  CHECK(comparablePluginName("Essential Keyboards") == "essentialkeyboards");
  CHECK(comparablePluginName("Solid EQ") != comparablePluginName("Solid Bus Comp"));
}

TEST_CASE("a scanned VST2 plugin is named by what it calls itself, not by its file", "[plugins][vst2]") {
  juce::PluginDescription description;
  description.pluginFormatName = "VST";
  description.name = "Hype_x64";  // JUCE: the file name
  description.descriptiveName = "Hype";
  description.manufacturerName = "AIR Music Technology";
  description.isInstrument = true;
  description.uniqueId = description.deprecatedUid = 0x536d5379;
  description.fileOrIdentifier = "C:\\Program Files\\Steinberg\\VstPlugins\\Hype_x64.dll";

  const ScannedPlugin plugin = scannedPluginFrom(description);
  CHECK(plugin.name == "Hype");
  CHECK(plugin.vendor == "AIR Music Technology");
  CHECK(plugin.uid == "536d5379");
  CHECK(plugin.instrument);
  // What loads it later is JUCE's own description, file name and all.
  CHECK(plugin.descriptionXml.find("Hype_x64") != std::string::npos);

  description.descriptiveName = " ";
  CHECK(scannedPluginFrom(description).name == "Hype_x64");

  // A shell's sub-plugin already has its own name.
  description.hasSharedContainer = true;
  description.name = "Alpha";
  description.descriptiveName = "The Shell";
  CHECK(scannedPluginFrom(description).name == "Alpha");

  juce::PluginDescription vst3;
  vst3.pluginFormatName = "VST3";
  vst3.name = "Hype";
  vst3.descriptiveName = "Hype (AIR)";
  CHECK(scannedPluginFrom(vst3).name == "Hype");
}

TEST_CASE("the catalogue lists VST2 plugins after VST3 and links a plugin's two builds", "[plugins][catalog][vst2]") {
  PluginCatalog catalog;
  const auto summary = InstalledPlugins{}.installInto(catalog);
  CHECK(summary.plugins == 5);
  CHECK(summary.failed == 0);

  const auto plugins = catalog.plugins();
  std::vector<std::string> ids;
  for (const auto& info : plugins) ids.push_back(info.id);
  CHECK(ids == std::vector<std::string>{"vst3:Hype", "vst2:Alpha", "vst2:Beta", "vst2:Hype", "vst2:MPC Beats"});
  for (const auto& info : plugins) {
    INFO(info.id);
    CHECK(info.vst3 == (info.id == "vst2:Hype" ? "vst3:Hype" : ""));
    CHECK(info.format == info.id.substr(0, 4));
  }
  CHECK(plugins[1].file == "C:/Program Files/VstPlugins/Shell.dll");
  CHECK(plugins[2].file == "C:/Program Files/VstPlugins/Shell.dll");
}

TEST_CASE("plugin.list prefers a plugin's VST3 build and keeps its VST2 build addressable", "[plugins][vst2]") {
  test::EngineFixture f;
  InstalledPlugins{}.installInto(f.host().catalog());

  const json list = f.run("plugin.list", {{"kind", "instrument"}});
  const auto ids = idsIn(list);
  CHECK(contains(ids, "vst3:Hype"));
  CHECK(contains(ids, "vst2:MPC Beats"));
  CHECK(contains(ids, "vst2:Alpha"));
  CHECK_FALSE(contains(ids, "vst2:Hype"));
  CHECK(list.at("vst2Hidden") == 1);

  for (const json& params : {json{{"format", "vst2"}}, json{{"all", true}}}) {
    INFO(params.dump());
    const json more = f.run("plugin.list", params);
    CHECK(contains(idsIn(more), "vst2:Hype"));
    CHECK_FALSE(more.contains("vst2Hidden"));
    for (const auto& plugin : more.at("plugins"))
      if (plugin.at("id") == "vst2:Hype") CHECK(plugin.at("vst3") == "vst3:Hype");
  }
  CHECK(f.run("plugin.list", {{"format", "vst2"}})["plugins"].size() == 4);

  // Bare names resolve to the VST3 build; the VST2 one is there by id.
  CHECK(f.host().requirePlugin("Hype").id == "vst3:Hype");
  CHECK(f.host().requirePlugin("vst2:hype").id == "vst2:Hype");
  CHECK(f.host().requirePlugin("MPC Beats").id == "vst2:MPC Beats");
  CHECK(f.engine.plugins()->describePlugin("vst2:Hype")["vst3"] == "vst3:Hype");
  CHECK_FALSE(f.engine.plugins()->describePlugin("vst3:Hype").contains("vst3"));
}

TEST_CASE("plugins read the project's transport from their play head", "[graph][plugins]") {
  using namespace graphtest;
  Project project;
  project.tempo = {TempoPoint{0, 90.0}};
  project.timeSig = {TimeSigPoint{0, 3, 4}};
  project.loop = LoopRegion{0, 12, true};
  TestInstances instances;
  Track& track = addTrack(project);
  track.instrument = makeSlot(project);
  auto probe = instances.add<PositionProbe>(track.instrument->id);
  probe->setPlayHead(&PluginPlayHead::instance());  // what PluginHost does for every plugin it loads
  const auto graph = compile(project, &instances);

  // Beat 4 at 90 bpm: 4 * 60 / 90 s.
  const std::int64_t beat4 = 128000;
  play(*graph, beat4, kBlock);
  REQUIRE(probe->seen.hasValue());
  const auto& position = *probe->seen;
  CHECK(position.getTimeInSamples().orFallback(-1) == beat4);
  CHECK(position.getPpqPosition().orFallback(-1.0) == Approx(4.0));
  CHECK(position.getPpqPositionOfLastBarStart().orFallback(-1.0) == Approx(3.0));
  CHECK(position.getBpm().orFallback(0.0) == Approx(90.0));
  const auto signature = position.getTimeSignature().orFallback(juce::AudioPlayHead::TimeSignature{});
  CHECK(signature.numerator == 3);
  CHECK(signature.denominator == 4);
  CHECK(position.getIsPlaying());
  CHECK(position.getIsLooping());
  CHECK(position.getLoopPoints().orFallback(juce::AudioPlayHead::LoopPoints{}).ppqEnd == Approx(12.0));

  // Another thread (another render, the audio device) has its own position; one
  // that set none reports a stopped transport at the start.
  juce::Optional<juce::AudioPlayHead::PositionInfo> elsewhere;
  std::thread([&] { elsewhere = PluginPlayHead::instance().getPosition(); }).join();
  REQUIRE(elsewhere.hasValue());
  CHECK_FALSE(elsewhere->getIsPlaying());
  CHECK(elsewhere->getTimeInSamples().orFallback(-1) == 0);
  CHECK(elsewhere->getBpm().orFallback(0.0) == Approx(120.0));
}
