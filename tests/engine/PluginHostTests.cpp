#include <functional>
#include <string>
#include <utility>
#include <vector>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "PluginTestSupport.h"
#include "engine/plugins/PluginInstances.h"
#include "engine/plugins/PluginParameters.h"
#include "engine/plugins/StereoAdapter.h"

using namespace maxdaw;
using namespace maxdaw::test;
using Catch::Approx;

TEST_CASE("the plugin module lists the built-in devices and resolves ids", "[plugins]") {
  EngineFixture f;
  REQUIRE(f.engine.plugins() != nullptr);
  CHECK(&pluginInstances(f.engine) == static_cast<PluginInstances*>(&f.host()));
  CHECK(f.run("engine.status")["plugins"] == true);

  PluginService& service = *f.engine.plugins();
  for (const char* id : {"builtin:synth", "builtin:drums", "builtin:sampler", "builtin:gain", "builtin:eq", "builtin:compressor",
                         "builtin:limiter", "builtin:reverb", "builtin:delay", "builtin:chorus"}) {
    INFO(id);
    CHECK(service.isKnownPlugin(id));
  }
  CHECK_FALSE(service.isKnownPlugin("vst3:No Such Plugin"));
  const json synth = service.describePlugin("builtin:synth");
  CHECK(synth["kind"] == "instrument");
  CHECK(synth["format"] == "builtin");
  CHECK(service.describePlugin("builtin:reverb")["kind"] == "effect");
  // Lenient: case, and the bare device name.
  CHECK(f.host().requirePlugin("Builtin:Synth").id == "builtin:synth");
  CHECK(f.host().requirePlugin("drums").id == "builtin:drums");
  const CommandError unknown = expectError([&] { service.describePlugin("vst3:Kontakt 99"); });
  CHECK(unknown.code == errc::notFound);
  CHECK_FALSE(unknown.hint.empty());
  CHECK(expectError([&] { f.host().requirePlugin("builtin:rever"); }).hint.find("builtin:reverb") != std::string::npos);

  const json instruments = f.run("plugin.list", {{"kind", "instrument"}, {"format", "builtin"}});
  CHECK(instruments["plugins"].size() == 3);
  CHECK(f.run("plugin.list", {{"query", "limit"}})["plugins"][0]["id"] == "builtin:limiter");
  CHECK(f.run("plugin.list", {{"format", "builtin"}})["plugins"].size() == 10);
}

TEST_CASE("track.setInstrument and fx.* create live plugins and undo brings them back", "[plugins]") {
  EngineFixture f;
  PluginInstances& instances = pluginInstances(f.engine);
  const std::string track = f.run("track.add", {{"name", "Keys"}})["id"];

  const json set = f.run("track.setInstrument", {{"track", track}, {"plugin", "builtin:synth"}});
  const std::string synth = set["slot"];
  CHECK(set["plugin"] == "builtin:synth");
  REQUIRE(f.project().tracks[0].instrument.has_value());
  CHECK(f.project().tracks[0].instrument->plugin == "builtin:synth");
  const auto processor = instances.processorFor(synth);
  REQUIRE(processor != nullptr);
  CHECK(processor->acceptsMidi());
  CHECK(processor->getTotalNumOutputChannels() == 2);
  CHECK(instances.sync(f.project()).empty());         // already in sync: nothing to do
  CHECK(instances.processorFor(synth) == processor);  // and the instance is kept
  CHECK(peakOf(renderProcessor(*processor, {noteOn(0.0, 60)}, 0.3)) > 0.01f);

  // Effects on the track and on the master, with positions.
  const std::string reverb = f.run("fx.add", {{"track", track}, {"plugin", "builtin:reverb"}})["slot"];
  const std::string eq = f.run("fx.add", {{"track", track}, {"plugin", "eq"}, {"index", 0}})["slot"];
  const std::string limiter = f.run("fx.add", {{"track", "master"}, {"plugin", "builtin:limiter"}})["slot"];
  CHECK(f.project().tracks[0].fx[0].id == eq);
  CHECK(f.project().tracks[0].fx[1].id == reverb);
  CHECK(f.project().master.fx[0].id == limiter);
  for (const auto& slot : {reverb, eq, limiter}) CHECK(instances.processorFor(slot) != nullptr);
  CHECK(instances.processorFor(reverb)->getTotalNumInputChannels() == 2);

  const json moved = f.run("fx.move", {{"slot", reverb}, {"index", 0}});
  CHECK(moved["chain"] == json::array({reverb, eq}));
  CHECK(f.run("fx.set", {{"slot", eq}, {"bypass", true}})["bypass"] == true);
  CHECK(f.project().tracks[0].fx[1].bypass);
  CHECK(instances.processorFor(eq) != nullptr);  // bypass is the graph's business; the plugin stays loaded

  // Tweak the reverb, remove it, undo: the same settings are back.
  f.run("plugin.setParam", {{"slot", reverb}, {"param", "size"}, {"value", 0.9}});
  const auto reverbBefore = instances.processorFor(reverb);
  CHECK(f.run("fx.remove", {{"slot", reverb}})["chain"] == json::array({eq}));
  CHECK(instances.processorFor(reverb) == nullptr);
  CHECK(expectError([&] { f.run("plugin.params", {{"slot", reverb}}); }).code == errc::notFound);
  REQUIRE(f.session.undo());
  REQUIRE(instances.processorFor(reverb) != nullptr);
  CHECK(instances.processorFor(reverb) == reverbBefore);  // recently removed plugins stay loaded
  CHECK(f.run("plugin.getParam", {{"slot", reverb}, {"param", "size"}})["value"].get<double>() == Approx(0.9).margin(1.0e-4));
  REQUIRE(f.session.redo());
  CHECK(instances.processorFor(reverb) == nullptr);
  REQUIRE(f.session.undo());

  // Replacing the instrument parks the old one; undo restores it with its sound.
  f.run("plugin.setParam", {{"slot", synth}, {"param", "cutoff"}, {"valueText", "777"}});
  const json replaced = f.run("track.setInstrument", {{"track", track}, {"plugin", "builtin:drums"}});
  CHECK(replaced["replaced"] == synth);
  CHECK(instances.processorFor(synth) == nullptr);
  CHECK(instances.processorFor(replaced["slot"].get<std::string>()) != nullptr);
  REQUIRE(f.session.undo());
  CHECK(instances.processorFor(replaced["slot"].get<std::string>()) == nullptr);
  CHECK(f.run("plugin.getParam", {{"slot", synth}, {"param", "cutoff"}})["text"] == "777 Hz");

  CHECK(f.run("track.setInstrument", {{"track", track}, {"none", true}})["replaced"] == synth);
  CHECK_FALSE(f.project().tracks[0].instrument.has_value());
  CHECK(instances.processorFor(synth) == nullptr);

  // Removing a track takes its plugins with it; undo brings all of them back.
  REQUIRE(f.session.undo());
  f.run("track.remove", {{"id", track}});
  CHECK(instances.processorFor(synth) == nullptr);
  CHECK(instances.processorFor(eq) == nullptr);
  CHECK(instances.processorFor(limiter) != nullptr);
  REQUIRE(f.session.undo());
  CHECK(instances.processorFor(synth) != nullptr);
  CHECK(instances.processorFor(eq) != nullptr);
  CHECK(f.run("plugin.getParam", {{"slot", synth}, {"param", "cutoff"}})["text"] == "777 Hz");

  const json slots = f.run("plugin.slots")["slots"];
  REQUIRE(slots.size() == 4);
  CHECK(slots[0]["role"] == "instrument");
  CHECK(slots[0]["loaded"] == true);
  CHECK(slots[3]["owner"] == "master");
}

TEST_CASE("many removed plugins come back from their saved state", "[plugins]") {
  EngineFixture f;
  const std::string track = f.run("track.add")["id"];
  // More effects than the host keeps loaded after removal.
  std::vector<std::string> slots;
  for (int i = 0; i < 7; ++i) {
    slots.push_back(f.run("fx.add", {{"track", track}, {"plugin", "builtin:delay"}})["slot"]);
    f.run("plugin.setParam", {{"slot", slots.back()}, {"param", "feedback"}, {"valueText", std::to_string(0.1 * (i + 1))}});
  }
  f.run("track.remove", {{"id", track}});
  for (const auto& slot : slots) CHECK(pluginInstances(f.engine).processorFor(slot) == nullptr);
  REQUIRE(f.session.undo());
  for (int i = 0; i < 7; ++i) {
    INFO(slots[static_cast<std::size_t>(i)]);
    auto& processor = f.host().requireProcessor(slots[static_cast<std::size_t>(i)]);
    CHECK(realValue(processor, "feedback") == Approx(0.1 * (i + 1)).margin(1.0e-3));
  }
}

TEST_CASE("plugin commands reject what cannot work and change nothing", "[plugins]") {
  EngineFixture f;
  const std::string track = f.run("track.add")["id"];
  const Project before = f.project();

  CHECK(expectError([&] { f.run("track.setInstrument", {{"track", track}, {"plugin", "vst3:Not Installed"}}); }).code == errc::notFound);
  CHECK(expectError([&] { f.run("track.setInstrument", {{"track", track}, {"plugin", "builtin:reverb"}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("track.setInstrument", {{"track", track}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("track.setInstrument", {{"track", track}, {"plugin", "synth"}, {"none", true}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("track.setInstrument", {{"track", track}, {"none", true}}); }).code == errc::state);
  CHECK(expectError([&] { f.run("track.setInstrument", {{"track", "t99"}, {"plugin", "synth"}}); }).code == errc::notFound);
  CHECK(expectError([&] { f.run("fx.add", {{"track", track}, {"plugin", "vst3:Nope"}}); }).code == errc::notFound);
  CHECK(expectError([&] { f.run("fx.add", {{"track", "t99"}, {"plugin", "builtin:eq"}}); }).code == errc::notFound);
  CHECK(sameContent(before, f.project()));
  CHECK(f.session.undoLabels().size() == 1);  // only track.add

  const std::string synth = f.run("track.setInstrument", {{"track", track}, {"plugin", "synth"}})["slot"];
  const CommandError notFx = expectError([&] { f.run("fx.remove", {{"slot", synth}}); });
  CHECK(notFx.code == errc::invalid);
  CHECK(notFx.hint.find("track.setInstrument") != std::string::npos);
  CHECK(expectError([&] { f.run("fx.move", {{"slot", synth}, {"index", 0}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("fx.remove", {{"slot", "p99"}}); }).code == errc::notFound);
  CHECK(expectError([&] { f.run("plugin.params", {{"slot", "p99"}}); }).code == errc::notFound);
}

TEST_CASE("plugin parameters by index, id and fuzzy name; values as numbers or text", "[plugins]") {
  EngineFixture f;
  const std::string track = f.run("track.add")["id"];
  const std::string slot = f.run("track.setInstrument", {{"track", track}, {"plugin", "builtin:synth"}})["slot"];

  const json all = f.run("plugin.params", {{"slot", slot}, {"limit", 500}});
  CHECK(all["total"].get<int>() >= 20);
  CHECK(all["params"].size() == all["total"].get<std::size_t>());
  const json first = all["params"][0];
  CHECK(first["index"] == 0);
  CHECK(first.contains("id"));
  CHECK(first.contains("name"));
  CHECK(first["value"].get<double>() >= 0.0);
  CHECK(first["value"].get<double>() <= 1.0);
  CHECK(first["text"].is_string());

  // Paging and searching.
  const json page = f.run("plugin.params", {{"slot", slot}, {"limit", 5}, {"offset", 2}});
  CHECK(page["params"].size() == 5);
  CHECK(page["params"][0]["index"] == 2);
  CHECK(page["more"].get<int>() == all["total"].get<int>() - 7);
  const json filters = f.run("plugin.params", {{"slot", slot}, {"query", "filter attack"}});
  REQUIRE(filters["params"].size() == 1);
  CHECK(filters["params"][0]["id"] == "filterAttack");

  // By id, by exact name, by unique partial name, by index (number or digits).
  const int cutoffIndex = f.run("plugin.getParam", {{"slot", slot}, {"param", "cutoff"}})["index"];
  CHECK(f.run("plugin.getParam", {{"slot", slot}, {"param", "Filter cutoff"}})["index"] == cutoffIndex);
  CHECK(f.run("plugin.getParam", {{"slot", slot}, {"param", "filter cut"}})["index"] == cutoffIndex);
  CHECK(f.run("plugin.getParam", {{"slot", slot}, {"param", cutoffIndex}})["id"] == "cutoff");
  CHECK(f.run("plugin.getParam", {{"slot", slot}, {"param", std::to_string(cutoffIndex)}})["id"] == "cutoff");
  const CommandError ambiguous = expectError([&] { f.run("plugin.getParam", {{"slot", slot}, {"param", "osc"}}); });
  CHECK(ambiguous.code == errc::invalid);
  CHECK(ambiguous.hint.find("Osc 1 wave") != std::string::npos);
  CHECK(expectError([&] { f.run("plugin.getParam", {{"slot", slot}, {"param", "flux capacitor"}}); }).code == errc::notFound);
  CHECK(expectError([&] { f.run("plugin.getParam", {{"slot", slot}, {"param", 9999}}); }).code == errc::notFound);

  // Normalised value.
  json set = f.run("plugin.setParam", {{"slot", slot}, {"param", "resonance"}, {"value", 0.75}});
  CHECK(set["value"].get<double>() == Approx(0.75));
  CHECK(realValue(f.host().requireProcessor(slot), "resonance") == Approx(0.75f));
  // Text in the plugin's units, and choice names.
  set = f.run("plugin.setParam", {{"slot", slot}, {"param", "cutoff"}, {"valueText", "1200 Hz"}});
  CHECK(set["text"] == "1200 Hz");
  CHECK(realValue(f.host().requireProcessor(slot), "cutoff") == Approx(1200.0f).margin(0.5));
  set = f.run("plugin.setParam", {{"slot", slot}, {"param", "osc1Wave"}, {"valueText", "Square"}});
  CHECK(set["text"] == "square");
  CHECK(set["steps"] == 5);
  CHECK(f.run("plugin.setParam", {{"slot", slot}, {"param", "gain"}, {"valueText", "-12"}})["text"] == "-12.0 dB");
  CHECK(expectError([&] { f.run("plugin.setParam", {{"slot", slot}, {"param", "cutoff"}, {"valueText", "bright"}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("plugin.setParam", {{"slot", slot}, {"param", "cutoff"}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("plugin.setParam", {{"slot", slot}, {"param", "cutoff"}, {"value", 0.5}, {"valueText", "1"}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("plugin.setParam", {{"slot", slot}, {"param", "cutoff"}, {"value", 1.5}}); }).code == errc::invalid);

  // Factory programs.
  const json presets = f.run("plugin.presets", {{"slot", slot}});
  CHECK(presets["current"] == 0);
  CHECK(presets["programs"].size() >= 6);
  CHECK(f.run("plugin.setProgram", {{"slot", slot}, {"program", "warm pad"}})["name"] == "Warm Pad");
  CHECK(f.run("plugin.presets", {{"slot", slot}})["current"] == 1);
  CHECK(f.run("plugin.setProgram", {{"slot", slot}, {"program", 0}})["name"] == "Keys");
  CHECK(f.run("plugin.setProgram", {{"slot", slot}, {"program", "bass"}})["name"] == "Sub Bass");
  CHECK(expectError([&] { f.run("plugin.setProgram", {{"slot", slot}, {"program", 99}}); }).code == errc::notFound);

  // The sampler's file is a text property.
  TempDir dir;
  writeSineWav(dir.path() / "a.wav", 440.0, 0.5);
  const std::string track2 = f.run("track.add")["id"];
  const std::string sampler = f.run("track.setInstrument", {{"track", track2}, {"plugin", "builtin:sampler"}})["slot"];
  CHECK(f.run("plugin.params", {{"slot", sampler}})["properties"]["file"] == "");
  const std::string wav = files::toUtf8(dir.path() / "a.wav");
  CHECK(f.run("plugin.setParam", {{"slot", sampler}, {"param", "file"}, {"valueText", wav}})["text"] == wav);
  CHECK(f.run("plugin.getParam", {{"slot", sampler}, {"param", "file"}})["text"] == wav);
  CHECK(expectError([&] { f.run("plugin.setParam", {{"slot", sampler}, {"param", "file"}, {"value", 0.5}}); }).code == errc::invalid);
  CHECK(peakOf(renderProcessor(*pluginInstances(f.engine).processorFor(sampler), {noteOn(0.0, 60)}, 0.2)) > 0.05f);
}

TEST_CASE("plugin state: file round-trip and saving with the project", "[plugins]") {
  TempDir dir;
  const std::string projectDir = files::toUtf8(dir.path() / "Song");
  std::string synth, delay;
  {
    EngineFixture f;
    const std::string track = f.run("track.add")["id"];
    synth = f.run("track.setInstrument", {{"track", track}, {"plugin", "builtin:synth"}})["slot"];
    delay = f.run("fx.add", {{"track", "master"}, {"plugin", "builtin:delay"}})["slot"];
    f.run("plugin.setProgram", {{"slot", synth}, {"program", "Pluck"}});
    f.run("plugin.setParam", {{"slot", synth}, {"param", "cutoff"}, {"valueText", "333"}});
    f.run("plugin.setParam", {{"slot", delay}, {"param", "time"}, {"valueText", "123 ms"}});

    // plugin.saveState / loadState.
    const std::string stateFile = files::toUtf8(dir.path() / "states" / "synth.state");
    CHECK(f.run("plugin.saveState", {{"slot", synth}, {"file", stateFile}})["bytes"].get<int>() > 10);
    f.run("plugin.setParam", {{"slot", synth}, {"param", "cutoff"}, {"valueText", "5000"}});
    f.run("plugin.loadState", {{"slot", synth}, {"file", stateFile}});
    CHECK(realValue(f.host().requireProcessor(synth), "cutoff") == Approx(333.0f).margin(0.5));
    CHECK(expectError([&] { f.run("plugin.loadState", {{"slot", synth}, {"file", files::toUtf8(dir.path() / "nope.state")}}); }).code == errc::notFound);

    f.run("project.save", {{"dir", projectDir}});
    CHECK(std::filesystem::exists(dir.path() / "Song" / "plugin-state" / (synth + ".bin")));
    CHECK(std::filesystem::exists(dir.path() / "Song" / "plugin-state" / (delay + ".bin")));
    CHECK(f.project().tracks[0].instrument->state == "plugin-state/" + synth + ".bin");
  }
  {
    // A new host opens the project: the plugins come back as they were saved.
    EngineFixture f;
    f.run("project.open", {{"dir", projectDir}});
    auto& processor = f.host().requireProcessor(synth);
    CHECK(processor.getCurrentProgram() == 5);
    CHECK(realValue(processor, "cutoff") == Approx(333.0f).margin(0.5));
    CHECK(realValue(f.host().requireProcessor(delay), "time") == Approx(123.0f).margin(0.5));

    // Opening another project drops the old instances.
    f.run("project.new", {{"name", "Other"}});
    CHECK(pluginInstances(f.engine).processorFor(synth) == nullptr);
  }
}

TEST_CASE("a project naming an unknown plugin still loads; the slot reports why", "[plugins]") {
  EngineFixture f;
  Project project;
  Track track;
  track.id = project.allocId(idPrefix::track);
  track.name = "Strings";
  track.color = "#4F9DDE";
  track.instrument = PluginSlot{project.allocId(idPrefix::pluginSlot), "vst3:Not On This Machine", false, "", "", json::object()};
  track.fx.push_back({project.allocId(idPrefix::pluginSlot), "builtin:eq", false, "", "", json::object()});
  project.tracks.push_back(track);
  f.session.newProject(project);

  PluginInstances& instances = pluginInstances(f.engine);
  CHECK(instances.sync(f.project()) == std::vector<std::string>{"p2"});
  CHECK(instances.processorFor("p2") == nullptr);
  CHECK(instances.processorFor("p3") != nullptr);
  const json slots = f.run("plugin.slots")["slots"];
  CHECK(slots[0]["loaded"] == false);
  CHECK(slots[0]["error"].get<std::string>().find("Not On This Machine") != std::string::npos);
  CHECK(slots[1]["loaded"] == true);
  const CommandError error = expectError([&] { f.run("plugin.params", {{"slot", "p2"}}); });
  CHECK(error.code == errc::plugin);
  // Saving keeps going: there is simply no state for the dead slot.
  TempDir dir;
  f.run("project.save", {{"dir", dir.utf8()}});
  CHECK_FALSE(std::filesystem::exists(dir.path() / "plugin-state" / "p2.bin"));
  CHECK(std::filesystem::exists(dir.path() / "plugin-state" / "p3.bin"));
}

TEST_CASE("plugin editors open and close per slot", "[plugins]") {
  EngineFixture f;
  const std::string track = f.run("track.add")["id"];
  const std::string slot = f.run("track.setInstrument", {{"track", track}, {"plugin", "builtin:synth"}})["slot"];

  const json shown = f.run("plugin.showEditor", {{"slot", slot}});
  CHECK(shown["generic"] == true);
  CHECK(shown["width"].get<int>() > 50);
  CHECK(f.host().isEditorOpen(slot));
  CHECK(f.run("plugin.showEditor", {{"slot", slot}})["alreadyOpen"] == true);
  CHECK(f.run("plugin.slots")["slots"][0]["editor"] == true);
  CHECK(f.run("plugin.closeEditor", {{"slot", slot}})["closed"] == true);
  CHECK(f.run("plugin.closeEditor", {{"slot", slot}})["closed"] == false);
  CHECK_FALSE(f.host().isEditorOpen(slot));
  CHECK(expectError([&] { f.host().screenshotEditor(slot, std::filesystem::temp_directory_path() / "x.png"); }).code == errc::state);

  // Removing the slot closes its window.
  f.run("plugin.showEditor", {{"slot", slot}});
  f.run("track.setInstrument", {{"track", track}, {"none", true}});
  CHECK_FALSE(f.host().isEditorOpen(slot));
  CHECK(expectError([&] { f.run("plugin.showEditor", {{"slot", slot}}); }).code == errc::notFound);
}

namespace {

// A plugin that insists on mono in and out.
struct MonoProcessor final : juce::AudioProcessor {
  MonoProcessor()
      : juce::AudioProcessor(BusesProperties()
                                 .withInput("In", juce::AudioChannelSet::mono(), true)
                                 .withOutput("Out", juce::AudioChannelSet::mono(), true)) {}
  const juce::String getName() const override { return "Mono"; }
  void prepareToPlay(double, int) override {}
  void releaseResources() override {}
  void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override { buffer.applyGain(0.5f); }
  double getTailLengthSeconds() const override { return 0; }
  bool acceptsMidi() const override { return false; }
  bool producesMidi() const override { return false; }
  juce::AudioProcessorEditor* createEditor() override { return nullptr; }
  bool hasEditor() const override { return false; }
  int getNumPrograms() override { return 1; }
  int getCurrentProgram() override { return 0; }
  void setCurrentProgram(int) override {}
  const juce::String getProgramName(int) override { return {}; }
  void changeProgramName(int, const juce::String&) override {}
  void getStateInformation(juce::MemoryBlock&) override {}
  void setStateInformation(const void*, int) override {}
};

}  // namespace

TEST_CASE("a plugin that cannot be laid out as stereo is adapted", "[plugins]") {
  juce::ScopedJuceInitialiser_GUI gui;
  StereoAdapter adapter(std::make_unique<MonoProcessor>(), false);
  CHECK(adapter.getTotalNumOutputChannels() == 2);
  CHECK(adapter.getTotalNumInputChannels() == 2);
  CHECK(&StereoAdapter::unwrap(adapter) == &adapter.inner());
  const auto tone = sineBuffer(440.0, 0.2, 0.5f);
  const auto out = renderProcessor(adapter, {}, 0.2, &tone);
  CHECK(out.getMagnitude(0, 0, out.getNumSamples()) == Approx(0.25).margin(0.001));
  CHECK(out.getMagnitude(1, 0, out.getNumSamples()) == Approx(0.25).margin(0.001));
}

namespace {

// A mono plugin whose latency is its block size once prepared, the first byte of a
// state it is given, or whatever it announces on its own.
struct LatentMono final : juce::AudioProcessor {
  LatentMono()
      : juce::AudioProcessor(BusesProperties()
                                 .withInput("In", juce::AudioChannelSet::mono(), true)
                                 .withOutput("Out", juce::AudioChannelSet::mono(), true)) {}
  void announce(int samples) { setLatencySamples(samples); }
  const juce::String getName() const override { return "Latent mono"; }
  void prepareToPlay(double, int block) override { setLatencySamples(block); }
  void releaseResources() override {}
  void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override {}
  double getTailLengthSeconds() const override { return 0; }
  bool acceptsMidi() const override { return false; }
  bool producesMidi() const override { return false; }
  juce::AudioProcessorEditor* createEditor() override { return nullptr; }
  bool hasEditor() const override { return false; }
  int getNumPrograms() override { return 1; }
  int getCurrentProgram() override { return 0; }
  void setCurrentProgram(int) override {}
  const juce::String getProgramName(int) override { return {}; }
  void changeProgramName(int, const juce::String&) override {}
  void getStateInformation(juce::MemoryBlock&) override {}
  void setStateInformation(const void* data, int size) override {
    if (size >= 1) setLatencySamples(static_cast<const std::uint8_t*>(data)[0]);
  }
};

struct LatencyListener final : juce::AudioProcessorListener {
  int changes = 0;
  void audioProcessorChanged(juce::AudioProcessor*, const ChangeDetails& details) override {
    if (details.latencyChanged) ++changes;
  }
  void audioProcessorParameterChanged(juce::AudioProcessor*, int, float) override {}
};

}  // namespace

TEST_CASE("an adapted plugin's latency is the adapter's, also when it changes later", "[plugins][latency]") {
  juce::ScopedJuceInitialiser_GUI gui;
  auto owned = std::make_unique<LatentMono>();
  owned->announce(10);
  LatentMono* plugin = owned.get();
  StereoAdapter adapter(std::move(owned), false);
  CHECK(adapter.getLatencySamples() == 10);  // from the start

  adapter.setRateAndBufferSizeDetails(48000, 256);
  adapter.prepareToPlay(48000, 256);
  CHECK(plugin->getLatencySamples() == 256);
  CHECK(adapter.getLatencySamples() == 256);

  LatencyListener listener;
  adapter.addListener(&listener);
  plugin->announce(300);  // on its own, e.g. a lookahead switched on in its editor
  CHECK(adapter.getLatencySamples() == 300);
  CHECK(listener.changes == 1);  // whoever watches the adapter hears of it

  const std::uint8_t state[] = {42};
  adapter.setStateInformation(state, 1);
  CHECK(adapter.getLatencySamples() == 42);
  plugin->setStateInformation(state, 1);  // the host applies states to the plugin itself
  CHECK(adapter.getLatencySamples() == 42);
  CHECK(listener.changes == 2);
  adapter.removeListener(&listener);
}

TEST_CASE("plugin.params and plugin.slots report the latency the graph compensates", "[plugins][latency]") {
  EngineFixture f;
  const std::string track = f.run("track.add")["id"];
  const std::string slot = f.run("fx.add", {{"track", track}, {"plugin", "builtin:delay"}})["slot"];
  const json params = f.run("plugin.params", {{"slot", slot}, {"limit", 1}});
  REQUIRE(params.contains("latencySamples"));
  CHECK(params["latencySamples"] == f.host().processorFor(slot)->getLatencySamples());
  const json slots = f.run("plugin.slots")["slots"];
  REQUIRE(slots.size() == 1);
  CHECK(slots[0]["latencySamples"] == params["latencySamples"]);
  CHECK_FALSE(slots[0].contains("settlingSec"));  // built-in devices need no settling
}

namespace {

// A float parameter shown as "<number> <unit>" through `show`, whose own text parser
// is the one JUCE falls back to for a VST3 controller without one: the leading number
// taken as the normalised value ("-10 dB" -> -10). `live`: like some VST3 plugins,
// getText ignores the value it is given and shows the value the plugin last
// processed, which changes only when `flush()` is called.
class TextParam final : public juce::AudioProcessorParameter {
 public:
  TextParam(std::string name, std::function<juce::String(float)> show, bool live = false)
      : name_(std::move(name)), show_(std::move(show)), live_(live) {}
  float getValue() const override { return value_; }
  void setValue(float value) override { value_ = value; }
  float getDefaultValue() const override { return 0.5f; }
  juce::String getName(int) const override { return name_; }
  juce::String getLabel() const override { return {}; }
  float getValueForText(const juce::String& text) const override { return text.getFloatValue(); }
  juce::String getText(float value, int) const override { return show_(live_ ? processed_ : value); }
  void flush() { processed_ = value_; }

 private:
  std::string name_;
  std::function<juce::String(float)> show_;
  bool live_;
  float value_ = 0.5f;
  float processed_ = 0.5f;
};

class TextParamProcessor final : public juce::AudioProcessor {
 public:
  TextParamProcessor() {
    const auto decibels = [](float v) { return juce::String(-60.0f + 60.0f * v, 1) + " dB"; };
    const auto time = [](float v) {
      const float ms = 1.0f + 1999.0f * v;
      return ms < 1000.0f ? juce::String(juce::roundToInt(ms)) + " ms" : juce::String(ms / 1000.0f, 2) + " s";
    };
    addParameter(threshold = new TextParam("Threshold", decibels));
    addParameter(release = new TextParam("Release", time));
    addParameter(liveThreshold = new TextParam("Live threshold", decibels, true));
  }
  const juce::String getName() const override { return "text params"; }
  void prepareToPlay(double, int) override {}
  void releaseResources() override {}
  void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override {}
  double getTailLengthSeconds() const override { return 0; }
  bool acceptsMidi() const override { return false; }
  bool producesMidi() const override { return false; }
  juce::AudioProcessorEditor* createEditor() override { return nullptr; }
  bool hasEditor() const override { return false; }
  int getNumPrograms() override { return static_cast<int>(names.size()); }
  int getCurrentProgram() override { return current; }
  void setCurrentProgram(int index) override { current = index; }
  const juce::String getProgramName(int index) override { return names.at(static_cast<std::size_t>(index)); }
  void changeProgramName(int, const juce::String&) override {}
  void getStateInformation(juce::MemoryBlock&) override {}
  void setStateInformation(const void*, int) override {}

  TextParam* threshold = nullptr;
  TextParam* release = nullptr;
  TextParam* liveThreshold = nullptr;
  std::vector<juce::String> names;
  int current = 0;
};

}  // namespace

TEST_CASE("setting a parameter by text lands on the value that shows that text", "[plugins][params]") {
  TextParamProcessor processor;
  const std::function<void()> noFlush;

  // The plugin's parser would take "-10 dB" as the value 0 (-60 dB); the text is checked.
  json set = pluginparams::setText(processor, 0, "-10 dB", noFlush);
  CHECK(processor.threshold->getValue() == Approx(50.0 / 60.0).margin(1e-3));
  CHECK(set["text"] == "-10.0 dB");
  CHECK_FALSE(set.contains("requested"));
  pluginparams::setText(processor, 0, "-24,5 dB", noFlush);  // a decimal comma
  CHECK(processor.threshold->getText(processor.threshold->getValue(), 32) == "-24.5 dB");
  pluginparams::setText(processor, 0, "-6", noFlush);  // the unit it shows is assumed
  CHECK(processor.threshold->getValue() == Approx(54.0 / 60.0).margin(1e-3));

  // ms and s are one quantity; the nearest value it can show is reported.
  set = pluginparams::setText(processor, 1, "1.5 s", noFlush);
  CHECK(set["text"] == "1.50 s");
  set = pluginparams::setText(processor, 1, "250ms", noFlush);
  CHECK(set["text"] == "250 ms");

  // Outside the range, other units, not a value: refused, nothing changed.
  const float before = processor.threshold->getValue();
  const auto refused = [&](const std::string& text) {
    const CommandError error = expectError([&] { pluginparams::setText(processor, 0, text, noFlush); });
    CHECK(error.code == errc::invalid);
    return std::string(error.what()) + " " + error.hint;
  };
  CHECK(refused("-80 dB").find("-60.0 dB") != std::string::npos);
  CHECK(refused("200 Hz").find("dB") != std::string::npos);
  CHECK(refused("loud").find("dB") != std::string::npos);
  CHECK(processor.threshold->getValue() == before);

  // A parameter whose text only follows what was processed: probed live through flush.
  TextParam& live = *processor.liveThreshold;
  const std::function<void()> flush = [&live] { live.flush(); };
  set = pluginparams::setText(processor, 2, "-10 dB", flush);
  CHECK(live.getValue() == Approx(50.0 / 60.0).margin(2e-3));
  CHECK(set["text"] == "-10.0 dB");
}

TEST_CASE("plugin programs can be searched, paged and summarised by category", "[plugins][params]") {
  TextParamProcessor processor;
  for (const char* name : {"Lead - Soft Saw", "Lead - Hard Sync", "Pad - Glass", "Pad - Warm Strings", "Bass - Sub",
                           "Bass - Acid Lead", "Keys - EP"})
    processor.names.emplace_back(name);
  processor.current = 2;

  json all = pluginparams::programs(processor);
  CHECK(all["total"] == 7);
  CHECK(all["currentName"] == "Pad - Glass");
  CHECK(all["programs"].size() == 7);
  CHECK_FALSE(all.contains("categories"));  // nothing was cut

  json page = pluginparams::programs(processor, {}, 2, 3);
  CHECK(page["offset"] == 2);
  CHECK(page["programs"].size() == 3);
  CHECK(page["programs"][0] == json{{"index", 2}, {"name", "Pad - Glass"}});
  CHECK(page["more"] == 2);
  CHECK(page["categories"] == json{{"Bass", 2}, {"Keys", 1}, {"Lead", 2}, {"Pad", 2}});

  json leads = pluginparams::programs(processor, "lead", 0, 10);
  CHECK(leads["matched"] == 3);
  CHECK(leads["programs"][2]["name"] == "Bass - Acid Lead");
  CHECK(pluginparams::programs(processor, "lead saw")["programs"] == json::array({json{{"index", 0}, {"name", "Lead - Soft Saw"}}}));
  CHECK(pluginparams::currentProgramName(processor) == "Pad - Glass");
}
