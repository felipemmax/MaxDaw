#include <algorithm>
#include <set>

#include <catch2/catch_approx.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "engine/GraphTestSupport.h"
#include "engine/PluginTestSupport.h"
#include "engine/io/ProcessorPreparer.h"
#include "engine/plugins/PluginBuses.h"
#include "engine/plugins/StereoAdapter.h"

// Sidechain inputs and extra outputs, from opening a plugin's buses to what comes out of
// a render. The buses are those of test processors and of the built-in devices.

using namespace maxdaw;
using namespace maxdaw::graphtest;
using Catch::Approx;
using Catch::Matchers::ContainsSubstring;
using test::expectError;

namespace {

const auto kStereo = juce::AudioChannelSet::stereo();
const auto kMono = juce::AudioChannelSet::mono();

// What a processor accepts when its buses are laid out.
enum class Manners {
  Easy,       // any extra bus on or off, mono or stereo
  OneByOne,   // only one bus changed per request
  OwnLayout,  // extra buses only as declared
  Fixed,      // nothing changes (a VST2 plugin with several outputs)
};

class BusProcessor : public juce::AudioProcessor {
 public:
  BusProcessor(const BusesProperties& buses, Manners manners, bool instrument)
      : juce::AudioProcessor(buses), manners_(manners), instrument_(instrument) {}

  const juce::String getName() const override { return "buses"; }
  void prepareToPlay(double, int) override {
    ++prepareCalls;
    active = true;
  }
  void releaseResources() override { active = false; }
  bool isBusesLayoutSupported(const BusesLayout& layouts) const override {
    CHECK_FALSE(active);  // a VST3 plugin must not be laid out while it is active
    const auto now = getBusesLayout();
    if (manners_ == Manners::Fixed) return layouts == now;
    int changed = 0;
    for (const bool input : {true, false}) {
      const auto& wanted = input ? layouts.inputBuses : layouts.outputBuses;
      const auto& current = input ? now.inputBuses : now.outputBuses;
      for (int i = 0; i < wanted.size(); ++i) {
        const auto& set = wanted.getReference(i);
        if (set != current.getReference(i)) ++changed;
        if (i == 0 || set.isDisabled()) continue;
        if (manners_ == Manners::OwnLayout && set != getBus(input, i)->getDefaultLayout()) return false;
      }
    }
    return manners_ != Manners::OneByOne || changed <= 1;
  }
  double getTailLengthSeconds() const override { return 0; }
  bool acceptsMidi() const override { return instrument_; }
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

  int prepareCalls = 0;
  bool active = false;

 private:
  Manners manners_;
  bool instrument_;
};

// Effect whose output is its main input minus its sidechain, per channel.
class DuckFx final : public BusProcessor {
 public:
  explicit DuckFx(Manners manners = Manners::Easy, bool mono = false)
      : BusProcessor(BusesProperties()
                         .withInput("In", kStereo)
                         .withInput("Key", mono ? kMono : kStereo, false)
                         .withOutput("Out", kStereo),
                     manners, false) {}
  void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override {
    const BusSpan key = sidechainSpan(*this);
    if (key.count == 0) return;
    for (int ch = 0; ch < 2; ++ch)
      buffer.addFrom(ch, 0, buffer, key.first + std::min(ch, key.count - 1), 0, buffer.getNumSamples(), -1.0f);
  }
};

// Instrument that holds, while a note sounds, level n on output n (its right side at
// minus that), n = 1..4; output 3 is mono. An output that is off is not written.
class FourOut final : public BusProcessor {
 public:
  explicit FourOut(Manners manners = Manners::Easy, bool on = false)
      : BusProcessor(BusesProperties()
                         .withOutput("Main", kStereo)
                         .withOutput("Two", kStereo, on)
                         .withOutput("Three", kMono, on)
                         .withOutput("Four", kStereo, on),
                     manners, true) {}
  void reset() override { held_.clear(); }
  void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override {
    buffer.clear();
    auto it = midi.begin();
    for (int i = 0; i < buffer.getNumSamples(); ++i) {
      for (; it != midi.end() && (*it).samplePosition <= i; ++it) {
        const auto message = (*it).getMessage();
        if (message.isNoteOn()) held_.insert(message.getNoteNumber());
        if (message.isNoteOff()) held_.erase(message.getNoteNumber());
      }
      if (held_.empty()) continue;
      for (int output = 1; output <= 4; ++output) {
        const BusSpan span = outputSpan(*this, output);
        if (span.count > 0) buffer.setSample(span.first, i, static_cast<float>(output));
        if (span.count > 1) buffer.setSample(span.first + 1, i, static_cast<float>(-output));
      }
    }
  }

 private:
  std::set<int> held_;
};

BusRequest keyRequest() { return {true, {}}; }

// Prepares the project's processors as the transport does, then compiles.
std::shared_ptr<const PlaybackGraph> build(const Project& project, TestInstances& instances, ProcessorPreparer& preparer,
                                           const PlaybackGraph* previous = nullptr) {
  preparer.prepareAll(project, instances, kRate, kBlock, true);
  return compile(project, &instances, nullptr, {}, true, previous);
}

template <typename T, typename... Args>
std::shared_ptr<T> put(TestInstances& instances, const std::string& slotId, Args&&... args) {
  auto processor = std::make_shared<T>(std::forward<Args>(args)...);
  instances.processors[slotId] = processor;  // not prepared yet, like a plugin just loaded
  return processor;
}

}  // namespace

TEST_CASE("extra buses open as far as the plugin lets them", "[buses]") {
  SECTION("all at once") {
    FourOut plugin;
    CHECK(busesMatch(plugin, {}));
    applyBusRequest(plugin, {false, {2, 4}});
    CHECK(busesMatch(plugin, {false, {2, 4}}));
    CHECK(outputSpan(plugin, 1) == BusSpan{0, 2});
    CHECK(outputSpan(plugin, 2) == BusSpan{2, 2});
    CHECK(outputSpan(plugin, 3) == BusSpan{});
    CHECK(outputSpan(plugin, 4) == BusSpan{4, 2});
    CHECK(processChannels(plugin) == 6);
    applyBusRequest(plugin, {});
    CHECK(busesMatch(plugin, {}));
    CHECK(processChannels(plugin) == 2);
  }
  SECTION("one bus per request") {
    FourOut plugin(Manners::OneByOne);
    applyBusRequest(plugin, {false, {2, 3, 4}});
    CHECK(busesMatch(plugin, {false, {2, 3, 4}}));
    CHECK(outputSpan(plugin, 3) == BusSpan{4, 1});
  }
  SECTION("a bus keeps the layout the plugin declares") {
    FourOut plugin(Manners::OwnLayout);
    applyBusRequest(plugin, {false, {3}});
    CHECK(outputSpan(plugin, 3) == BusSpan{2, 1});
  }
  SECTION("a bus that does not exist does not keep the others shut") {
    FourOut plugin;
    applyBusRequest(plugin, {false, {2, 9}});
    CHECK(outputSpan(plugin, 2).count == 2);
    CHECK(outputSpan(plugin, 9).count == 0);
    CHECK_FALSE(busesMatch(plugin, {false, {2, 9}}));
    CHECK_FALSE(hasSidechainInput(plugin));
  }
  SECTION("sidechain input") {
    DuckFx plugin;
    CHECK(hasSidechainInput(plugin));
    CHECK(sidechainSpan(plugin).count == 0);
    applyBusRequest(plugin, keyRequest());
    CHECK(sidechainSpan(plugin) == BusSpan{2, 2});
  }
  SECTION("what is offered") {
    const auto outputs = pluginOutputs(FourOut());
    REQUIRE(outputs.size() == 4);
    CHECK(outputs[2].number == 3);
    CHECK(outputs[2].name == "Three");
    CHECK(outputs[2].channels == 1);
  }
}

TEST_CASE("a stereo adapter hands on sidechain and extra outputs", "[buses]") {
  SECTION("outputs of a plugin that cannot turn them off") {
    auto owned = std::make_unique<FourOut>(Manners::Fixed, true);
    StereoAdapter adapter(std::move(owned), true);
    CHECK(adapter.getTotalNumOutputChannels() == 2);
    const auto play = [&] {
      adapter.releaseResources();
      adapter.setRateAndBufferSizeDetails(kRate, kBlock);
      adapter.prepareToPlay(kRate, kBlock);
      adapter.reset();
      juce::AudioBuffer<float> buffer(processChannels(adapter), 64);
      juce::MidiBuffer midi;
      midi.addEvent(juce::MidiMessage::noteOn(1, 60, 1.0f), 0);
      adapter.processBlock(buffer, midi);
      std::vector<float> levels;
      for (int ch = 0; ch < buffer.getNumChannels(); ++ch) levels.push_back(buffer.getSample(ch, 63));
      return levels;
    };
    CHECK(play() == std::vector<float>{1, -1});
    adapter.releaseResources();
    applyBusRequest(adapter, {false, {3, 4}});
    CHECK(busesMatch(adapter, {false, {3, 4}}));
    CHECK(play() == std::vector<float>{1, -1, 3, 3, 4, -4});  // the mono output on both sides
  }
  SECTION("a mono sidechain gets both sides") {
    StereoAdapter adapter(std::make_unique<DuckFx>(Manners::OwnLayout, true), false);
    applyBusRequest(adapter, keyRequest());
    REQUIRE(sidechainSpan(adapter) == BusSpan{2, 2});
    adapter.setRateAndBufferSizeDetails(kRate, kBlock);
    adapter.prepareToPlay(kRate, kBlock);
    juce::AudioBuffer<float> buffer(4, 32);
    for (int ch = 0; ch < 4; ++ch) juce::FloatVectorOperations::fill(buffer.getWritePointer(ch), ch == 3 ? 0.5f : 1.0f, 32);
    juce::MidiBuffer midi;
    adapter.processBlock(buffer, midi);
    CHECK(buffer.getSample(0, 31) == Approx(0.25));
    CHECK(buffer.getSample(1, 31) == Approx(0.25));
    CHECK(buffer.getSample(2, 31) == 0.0f);
  }
}

TEST_CASE("processors are prepared again only when their buses change", "[buses]") {
  ProcessorPreparer preparer;
  const auto plugin = std::make_shared<DuckFx>();
  CHECK(preparer.prepare(plugin, kRate, kBlock, false));
  CHECK_FALSE(preparer.prepare(plugin, kRate, kBlock, false));
  CHECK(preparer.prepare(plugin, kRate, kBlock, false, false, keyRequest()));
  CHECK(sidechainSpan(*plugin).count == 2);
  CHECK(plugin->active);
  CHECK_FALSE(preparer.prepare(plugin, kRate, kBlock, false, false, keyRequest()));
  CHECK(preparer.prepare(plugin, kRate, kBlock, false));
  CHECK(sidechainSpan(*plugin).count == 0);
  CHECK(plugin->prepareCalls == 3);

  // A plugin that refuses is asked once, not at every edit.
  const auto stubborn = std::make_shared<DuckFx>(Manners::Fixed);
  CHECK(preparer.prepare(stubborn, kRate, kBlock, false, false, keyRequest()));
  CHECK_FALSE(preparer.prepare(stubborn, kRate, kBlock, false, false, keyRequest()));
  CHECK(stubborn->active);
}

TEST_CASE("an effect hears its sidechain source", "[graph][routing]") {
  // kick (level 0.5 from beat 1 to 2) keys the ducker on the pad (level 1 throughout).
  Project project;
  TestInstances instances;
  ProcessorPreparer preparer;
  addSynthTrack(project, instances, {{0, 8, 60, 127}});
  addSynthTrack(project, instances, {{1, 1, 60, 127}});
  Track& pad = project.tracks[0];
  Track& kick = project.tracks[1];
  kick.fx.push_back(makeSlot(project));
  *instances.add<GainFx>(kick.fx[0].id)->gain = 0.25f;
  kick.mute = true;  // a ghost: heard by the ducker only
  pad.fx.push_back(makeSlot(project));
  const std::string duck = pad.fx[0].id;
  const auto plugin = put<DuckFx>(instances, duck);
  pad.fx[0].sidechain = kick.id;
  constexpr std::size_t kBefore = 20000, kDuring = 30000, kAfter = 60000;
  const auto render = [&] {
    for (auto& entry : instances.processors) entry.second->reset();
    const auto graph = build(project, instances, preparer);
    CHECK(graph->warnings().empty());
    return play(*graph, 0, 70000);
  };

  SECTION("before the source's fader, mute and pan, after its effects") {
    kick.volumeDb = -40;
    kick.pan = 1;
    const Stereo out = render();
    CHECK(out.left[kBefore] == Approx(1.0));
    CHECK(out.left[kDuring] == Approx(0.5));
    CHECK(out.right[kDuring] == Approx(0.5));
    CHECK(out.left[kAfter] == Approx(1.0));
  }
  SECTION("also with the effect's track soloed, without the source being heard") {
    kick.mute = false;
    CHECK(render().left[kDuring] == Approx(1.0));  // 0.5 + the kick itself
    pad.solo = true;
    CHECK(render().left[kDuring] == Approx(0.5));
  }
  SECTION("disconnected, the plugin runs as if it had no sidechain") {
    pad.fx[0].sidechain.clear();
    CHECK(render().left[kDuring] == Approx(1.0));
    CHECK(processChannels(*plugin) == 2);
  }
  SECTION("a mono sidechain input gets the average of both sides") {
    put<DuckFx>(instances, duck, Manners::OwnLayout, true);
    CHECK(render().left[kDuring] == Approx(0.5));
  }
  SECTION("on the master") {
    project.master.fx = std::move(pad.fx);
    pad.fx.clear();
    CHECK(render().left[kDuring] == Approx(0.5));
  }
  SECTION("whatever the track order") {
    std::swap(project.tracks[0], project.tracks[1]);
    CHECK(render().left[kDuring] == Approx(0.5));
  }
}

TEST_CASE("a sidechain arrives together with the signal it keys", "[graph][routing][latency]") {
  // Both tracks play the same note, and the ducker subtracts the one from the other: any
  // misalignment shows as a spike at the edges.
  Project project;
  TestInstances instances;
  ProcessorPreparer preparer;
  addSynthTrack(project, instances, {{1, 1, 60, 127}});
  addSynthTrack(project, instances, {{1, 1, 60, 127}});
  Track& pad = project.tracks[0];
  Track& kick = project.tracks[1];
  kick.mute = true;
  const auto addLatency = [&](std::vector<PluginSlot>& chain, int samples) {
    chain.push_back(makeSlot(project));
    instances.add<LatencyFx>(chain.back().id, samples);
  };
  const auto addDuck = [&](std::vector<PluginSlot>& chain) {
    chain.push_back(makeSlot(project));
    chain.back().sidechain = kick.id;
    put<DuckFx>(instances, chain.back().id);
  };
  int expected = 0;
  SECTION("late source") {
    addLatency(kick.fx, 100);
    addDuck(pad.fx);
    expected = 100;
  }
  SECTION("late signal") {
    addLatency(pad.fx, 100);
    addDuck(pad.fx);
    expected = 100;
  }
  SECTION("both, and something after") {
    addLatency(kick.fx, 100);
    addLatency(pad.fx, 30);
    addDuck(pad.fx);
    addLatency(pad.fx, 7);
    expected = 107;
  }
  SECTION("two duckers in one chain") {
    addLatency(kick.fx, 50);
    addDuck(pad.fx);
    addLatency(pad.fx, 20);
    expected = 70;
  }
  SECTION("on the master") {
    addLatency(kick.fx, 100);
    addLatency(project.master.fx, 9);
    addDuck(project.master.fx);
    expected = 109;
  }
  const auto graph = build(project, instances, preparer);
  CHECK(graph->latencySamples() == (project.master.fx.empty() ? expected : std::max(expected, 109)));
  const Stereo out = play(*graph, 0, 60000);
  const auto loudest = [](const std::vector<float>& signal) {
    float peak = 0;
    for (const float v : signal) peak = std::max(peak, std::abs(v));
    return peak;
  };
  CHECK(loudest(out.left) == 0.0f);
}

TEST_CASE("extra outputs of an instrument play on other tracks", "[graph][routing]") {
  // FourOut holds level n on output n. The instrument's track is a, output 2 goes to b.
  Project project;
  TestInstances instances;
  ProcessorPreparer preparer;
  Track& source = addTrack(project, "Kit");
  source.instrument = makeSlot(project);
  const std::string slot = source.instrument->id;
  auto kit = put<FourOut>(instances, slot);
  addMidiClip(project, source, 0, 16, {{0, 16, 60, 127}});
  addTrack(project, "Two");
  addTrack(project, "Other");
  Track& a = project.tracks[0];
  Track& b = project.tracks[1];
  Track& other = project.tracks[2];
  a.instrument->outputs = {{2, b.id}};
  const auto level = [&] {
    for (auto& entry : instances.processors) entry.second->reset();
    const auto graph = build(project, instances, preparer);
    CHECK(graph->warnings().empty());
    const Stereo out = play(*graph, 0, 4096);
    return std::pair<double, double>(out.left[4000], out.right[4000]);
  };

  SECTION("each output is mixed by the track it is on") {
    CHECK(level().first == Approx(1.0 + 2.0));
    CHECK(level().second == Approx(-1.0 - 2.0));
    b.mute = true;
    CHECK(level().first == Approx(1.0));
    b.mute = false;
    a.mute = true;
    CHECK(level().first == Approx(2.0));
  }
  SECTION("through the effects of the destination, not of the instrument's track") {
    a.fx.push_back(makeSlot(project));
    *instances.add<GainFx>(a.fx[0].id)->gain = 0.0f;
    b.fx.push_back(makeSlot(project));
    *instances.add<GainFx>(b.fx[0].id)->gain = 0.25f;
    CHECK(level().first == Approx(1.0));
  }
  SECTION("a mono output plays on both sides, and outputs may share a track") {
    a.mute = true;
    a.instrument->outputs = {{3, b.id}, {4, b.id}};
    CHECK(level().first == Approx(3.0 + 4.0));
    CHECK(level().second == Approx(3.0 - 4.0));
  }
  SECTION("solo") {
    addSynthTrack(project, instances, {{0, 16, 60, 127}});
    project.tracks[0].solo = true;  // the instrument's track: the whole kit
    CHECK(level().first == Approx(3.0));
    project.tracks[0].solo = false;
    project.tracks[1].solo = true;  // one output
    CHECK(level().first == Approx(2.0));
  }
  SECTION("processed after the instrument, whatever the track order") {
    std::swap(project.tracks[0], project.tracks[2]);
    CHECK(level().first == Approx(3.0));
  }
  SECTION("a bypassed instrument is silent everywhere") {
    a.instrument->bypass = true;
    CHECK(level().first == Approx(0.0));
  }
  SECTION("latency: the outputs stay together") {
    a.fx.push_back(makeSlot(project));
    instances.add<LatencyFx>(a.fx[0].id, 100);
    other.output = b.id;
    kit->setLatencySamples(40);
    const auto graph = build(project, instances, preparer);
    CHECK(graph->latencySamples() == 140);
    CHECK(graph->trackLatency(0) == 140);
    CHECK(graph->trackLatency(1) == 40);
    const Stereo out = play(*graph, 0, 1024);
    // FourOut itself is not late, it only says so: what matters is the 100 between paths.
    CHECK(out.left[99] == 0.0f);
    CHECK(out.left[100] == Approx(3.0));
  }
  SECTION("an output taken away while the old graph still runs is skipped, not misread") {
    const auto graph = build(project, instances, preparer);
    CHECK(play(*graph, 0, 1024).left[1000] == Approx(3.0));
    a.instrument->outputs = {{4, b.id}};
    preparer.prepareAll(project, instances, kRate, kBlock, true);
    CHECK(play(*graph, 1024, 1024).left[1000] == 0.0f);
    const auto next = compile(project, &instances, nullptr, {}, true, graph.get());
    CHECK(play(*next, 0, 1024).left[1000] == Approx(1.0 + 4.0));
  }
}

TEST_CASE("routes a plugin cannot serve are reported and left out", "[graph][routing]") {
  Project project;
  TestInstances instances;
  ProcessorPreparer preparer;
  addSynthTrack(project, instances, {{0, 8, 60, 127}});
  addSynthTrack(project, instances, {{0, 8, 60, 127}});
  project.tracks[0].instrument->outputs = {{2, project.tracks[1].id}};  // GateSynth has one output
  project.tracks[0].fx.push_back(makeSlot(project));
  *instances.add<GainFx>(project.tracks[0].fx[0].id)->gain = 0.25f;
  project.tracks[0].fx[0].sidechain = project.tracks[1].id;  // and GainFx no sidechain; also a loop
  const auto graph = build(project, instances, preparer);
  REQUIRE(graph->warnings().size() == 2);
  CHECK_THAT(graph->warnings()[0], ContainsSubstring("did not open output 2; track " + project.tracks[1].id + " gets nothing"));
  CHECK_THAT(graph->warnings()[1], ContainsSubstring("did not open a sidechain input"));
  CHECK(play(*graph, 0, 4096).left[4000] == Approx(0.5 + 1.0));
}

TEST_CASE("builtin:compressor listens to its sidechain when it is on", "[devices][routing]") {
  const auto compressor = devices::createBuiltinDevice("compressor");
  REQUIRE(compressor != nullptr);
  REQUIRE(hasSidechainInput(*compressor));
  CHECK(processChannels(*compressor) == 2);
  applyBusRequest(*compressor, keyRequest());
  REQUIRE(sidechainSpan(*compressor) == BusSpan{2, 2});
  compressor->prepareToPlay(kRate, kBlock);
  // A quiet tone, far below the threshold of -18 dB; the key is loud in the middle third.
  const auto levelAfter = [&](float key) {
    juce::AudioBuffer<float> buffer(4, kBlock);
    juce::MidiBuffer midi;
    for (int block = 0; block < 40; ++block) {
      for (int ch = 0; ch < 4; ++ch) juce::FloatVectorOperations::fill(buffer.getWritePointer(ch), ch < 2 ? 0.05f : key, kBlock);
      compressor->processBlock(buffer, midi);
    }
    return juce::Decibels::gainToDecibels(buffer.getSample(0, kBlock - 1) / 0.05f);
  };
  CHECK(levelAfter(0.0f) == Approx(0.0).margin(0.01));
  CHECK(levelAfter(1.0f) == Approx(-13.5).margin(0.1));  // 18 dB over at 4:1
  CHECK(levelAfter(0.0f) == Approx(0.0).margin(1.5));    // and it lets go again
}

TEST_CASE("builtin:drums plays groups of pieces on their own outputs", "[devices][routing]") {
  const std::vector<test::MidiEvent> beat = {test::noteOn(0.0, 36), test::noteOn(0.05, 42), test::noteOn(0.1, 38)};
  const auto renderKit = [&](const BusRequest& buses, float drive) {
    const auto kit = devices::createBuiltinDevice("drums");
    for (auto* parameter : kit->getParameters())
      if (parameter->getName(64) == "Drive") parameter->setValue(drive);
    applyBusRequest(*kit, buses);
    REQUIRE(busesMatch(*kit, buses));
    kit->setRateAndBufferSizeDetails(test::kRate, 4800);
    kit->prepareToPlay(test::kRate, 4800);
    juce::AudioBuffer<float> buffer(processChannels(*kit), 4800 * 2);
    for (int start = 0; start < buffer.getNumSamples(); start += 4800) {
      juce::AudioBuffer<float> view(buffer.getArrayOfWritePointers(), buffer.getNumChannels(), start, 4800);
      juce::MidiBuffer midi;
      for (const auto& event : beat)
        if (const int at = static_cast<int>(event.seconds * test::kRate) - start; at >= 0 && at < 4800) midi.addEvent(event.message, at);
      kit->processBlock(view, midi);
    }
    return buffer;
  };
  const auto pluginNames = pluginOutputs(*devices::createBuiltinDevice("drums"));
  REQUIRE(pluginNames.size() == 7);
  CHECK(pluginNames[1].name == "Kick");
  CHECK(pluginNames[6].name == "Percussion");

  const auto whole = renderKit({}, 0.0f);
  const auto split = renderKit({false, {2, 3}}, 0.0f);
  REQUIRE(split.getNumChannels() == 6);
  // The kick is alone on output 2, the snare on output 3 from 0.1 s on, the hat stays.
  CHECK(split.getMagnitude(2, 0, 2400) > 0.1f);
  CHECK(split.getMagnitude(0, 0, 2400) == 0.0f);
  CHECK(split.getMagnitude(0, 2400, 2400) > 0.01f);
  CHECK(split.getMagnitude(4, 0, 4800) == 0.0f);
  CHECK(split.getMagnitude(4, 4800, 4800) > 0.05f);
  float difference = 0;
  for (int i = 0; i < whole.getNumSamples(); ++i)
    difference = std::max(difference, std::abs(whole.getSample(0, i) - split.getSample(0, i) - split.getSample(2, i) - split.getSample(4, i)));
  CHECK(difference < 1e-5f);  // together they are the kit

  // Each output is saturated by itself: the kick alone sounds as it does in a kit that
  // plays nothing else.
  const auto driven = renderKit({false, {2}}, 0.5f);
  CHECK(driven.getMagnitude(2, 0, 2400) > split.getMagnitude(2, 0, 2400) * 0.2f);
}

TEST_CASE("fx.setSidechain, plugin.setOutput and plugin.buses", "[plugins][routing]") {
  test::EngineFixture f;
  const std::string kit = f.run("track.add", {{"name", "Kit"}, {"color", "#112233"}})["id"];
  const std::string pad = f.run("track.add", {{"name", "Pad"}})["id"];
  const std::string drums = f.run("track.setInstrument", {{"track", kit}, {"plugin", "builtin:drums"}})["slot"];
  const std::string synth = f.run("track.setInstrument", {{"track", pad}, {"plugin", "builtin:synth"}})["slot"];
  const std::string duck = f.run("fx.add", {{"track", pad}, {"plugin", "builtin:compressor"}})["slot"];
  const std::string reverb = f.run("fx.add", {{"track", pad}, {"plugin", "builtin:reverb"}})["slot"];

  SECTION("sidechain") {
    CHECK(f.run("plugin.buses", {{"slot", duck}})["sidechain"] == json{{"name", "Sidechain"}, {"from", nullptr}});
    CHECK(f.run("plugin.buses", {{"slot", reverb}})["sidechain"].is_null());
    const json result = f.run("fx.setSidechain", {{"slot", duck}, {"from", kit}});
    CHECK(result == json{{"slot", duck}, {"track", pad}, {"sidechain", kit}});
    CHECK(f.project().requireSlot(duck).slot->sidechain == kit);
    // The transport has opened the input, so nothing is marked closed.
    CHECK(f.run("plugin.buses", {{"slot", duck}})["sidechain"] == json{{"name", "Sidechain"}, {"from", kit}});
    CHECK(sidechainSpan(*f.host().processorFor(duck)).count == 2);
    for (const auto& row : f.run("plugin.slots")["slots"])
      if (row["slot"] == duck) CHECK(row["sidechain"] == kit);
    f.session.undo();
    CHECK(sidechainSpan(*f.host().processorFor(duck)).count == 0);
    f.session.redo();
    CHECK(f.run("fx.setSidechain", {{"slot", duck}, {"none", true}})["sidechain"].is_null());
    CHECK(f.project().requireSlot(duck).slot->sidechain.empty());
  }
  SECTION("sidechain mistakes change nothing") {
    const Project before = f.project();
    const auto fails = [&](const json& params) { return expectError([&] { f.run("fx.setSidechain", params); }); };
    CHECK_THAT(fails({{"slot", reverb}, {"from", kit}}).what(), ContainsSubstring("builtin:reverb has no sidechain input"));
    CHECK(fails({{"slot", duck}, {"from", pad}}).code == errc::invalid);
    CHECK(fails({{"slot", synth}, {"from", kit}}).code == errc::invalid);
    CHECK(fails({{"slot", duck}, {"from", "t99"}}).code == errc::notFound);
    CHECK(fails({{"slot", duck}}).code == errc::invalid);
    CHECK(fails({{"slot", duck}, {"from", kit}, {"none", true}}).code == errc::invalid);
    f.run("track.set", {{"id", pad}, {"output", kit}});
    CHECK_THAT(fails({{"slot", duck}, {"from", kit}}).what(), ContainsSubstring("feedback loop"));
    f.session.undo();
    CHECK(test::sameContent(f.project(), before));
  }
  SECTION("outputs to new and existing tracks") {
    const json first = f.run("plugin.setOutput", {{"slot", drums}, {"output", 2}, {"to", "new"}});
    const std::string kick = first["to"];
    CHECK(first["name"] == "Kick");
    CHECK(first["created"] == json{{"id", kick}, {"name", "Kit Kick"}, {"index", 1}});
    CHECK(f.project().requireTrack(kick).color == "#112233");
    const std::string snare = f.run("plugin.setOutput", {{"slot", drums}, {"output", 3}, {"to", "new"}})["to"];
    CHECK(f.project().trackIds() == std::vector<std::string>{kit, kick, snare, pad});
    f.run("plugin.setOutput", {{"slot", drums}, {"output", 4}, {"to", snare}});
    const json rows = f.run("plugin.buses", {{"slot", drums}})["outputs"];
    REQUIRE(rows.size() == 7);
    CHECK(rows[0]["to"] == kit);
    CHECK(rows[1] == json{{"output", 2}, {"name", "Kick"}, {"channels", 2}, {"to", kick}});
    CHECK(rows[3]["to"] == snare);
    CHECK(rows[4]["to"].is_null());
    CHECK(processChannels(*f.host().processorFor(drums)) == 8);

    // Another sound of the same plugin keeps the routes, another plugin loses them.
    const json same = f.run("track.setInstrument", {{"track", kit}, {"instrument", "Tight Kit"}});
    CHECK_FALSE(same.contains("removedOutputs"));
    CHECK(f.project().requireTrack(kit).instrument->outputs.size() == 3);
    const json changed = f.run("track.setInstrument", {{"track", kit}, {"plugin", "builtin:synth"}});
    CHECK(changed["removedOutputs"].size() == 3);
    f.session.undo();

    const std::string now = f.project().requireTrack(kit).instrument->id;
    CHECK(f.run("plugin.setOutput", {{"slot", now}, {"output", 3}, {"none", true}})["to"].is_null());
    CHECK(f.project().requireTrack(kit).instrument->outputs == std::vector<OutputRoute>{{2, kick}, {4, snare}});
  }
  SECTION("output mistakes change nothing") {
    const Project before = f.project();
    const auto fails = [&](const json& params) { return expectError([&] { f.run("plugin.setOutput", params); }); };
    CHECK_THAT(fails({{"slot", synth}, {"output", 2}, {"to", "new"}}).what(), ContainsSubstring("builtin:synth has 1 output; there is no output 2"));
    CHECK_THAT(fails({{"slot", drums}, {"output", 8}, {"to", "new"}}).what(), ContainsSubstring("has 7 outputs"));
    CHECK(fails({{"slot", drums}, {"output", 1}, {"to", "new"}}).code == errc::invalid);
    CHECK(fails({{"slot", drums}, {"output", 2}, {"to", kit}}).code == errc::invalid);
    CHECK(fails({{"slot", drums}, {"output", 2}, {"to", "t99"}}).code == errc::notFound);
    CHECK(fails({{"slot", drums}, {"output", 2}, {"none", true}}).code == errc::state);
    CHECK(fails({{"slot", drums}, {"output", 2}}).code == errc::invalid);
    CHECK(fails({{"slot", duck}, {"output", 2}, {"to", kit}}).code == errc::invalid);
    f.run("track.set", {{"id", pad}, {"output", kit}});
    CHECK_THAT(fails({{"slot", drums}, {"output", 2}, {"to", pad}}).what(), ContainsSubstring("feedback loop"));
    f.session.undo();
    CHECK(test::sameContent(f.project(), before));
  }
}

TEST_CASE("a rendered kit split over tracks, its kick ducking a pad", "[render][routing]") {
  test::EngineFixture f;
  test::TempDir dir;
  const std::string kit = f.run("track.add", {{"name", "Kit"}})["id"];
  const std::string pad = f.run("track.add", {{"name", "Pad"}})["id"];
  const std::string drums = f.run("track.setInstrument", {{"track", kit}, {"plugin", "builtin:drums"}})["slot"];
  f.run("track.setInstrument", {{"track", pad}, {"plugin", "builtin:synth"}});
  f.run("clip.add", {{"track", kit}, {"start", 0}, {"length", 8}, {"notes", "(kick:q r)*4"}});
  f.run("clip.add", {{"track", pad}, {"start", 0}, {"length", 8}, {"notes", "C4:8"}});
  const std::string kick = f.run("plugin.setOutput", {{"slot", drums}, {"output", 2}, {"to", "new"}})["to"];
  const auto render = [&](const std::string& name) {
    return f.run("render", {{"file", files::toUtf8(dir.path() / name)}, {"tailSec", 0}});
  };
  const json open = render("open.wav");
  CHECK(open["perTrack"][kit]["silent"] == true);
  CHECK(open["perTrack"][kick]["silent"] == false);
  // The kit's notes sound on the kick's track, so nothing is missing.
  CHECK_FALSE(open.contains("warnings"));

  const std::string duck = f.run("fx.add", {{"track", pad}, {"plugin", "builtin:compressor"}})["slot"];
  f.run("plugin.setParam", {{"slot", duck}, {"param", "threshold"}, {"value", 0.3}});
  const double unkeyed = render("unkeyed.wav")["perTrack"][pad]["rmsDb"];
  f.run("fx.setSidechain", {{"slot", duck}, {"from", kick}});
  const json ducked = render("ducked.wav");
  CHECK_FALSE(ducked.contains("warnings"));
  CHECK(std::abs(ducked["perTrack"][pad]["rmsDb"].get<double>() - unkeyed) > 0.5);
  // The same project renders the same file again.
  render("again.wav");
  CHECK(files::readText(dir.path() / "ducked.wav") == files::readText(dir.path() / "again.wav"));
}
