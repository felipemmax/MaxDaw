#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "GraphTestSupport.h"
#include "core/LiveTestSupport.h"
#include "core/live/RecordingWriter.h"
#include "engine/render/Renderer.h"

// What an export lets others hear while it is made (RenderMonitor), and what it says of itself.

using namespace maxdaw;
using namespace maxdaw::graphtest;
using Catch::Approx;
using test::expectError;

namespace {

// Keeps what it is told, export after export.
class Listener final : public RenderMonitor {
 public:
  struct Heard {
    Recording recording;
    std::vector<float> left, right;
    int ends = 0;
    std::string file;
  };
  void recordingBegins(const Recording& recording) override {
    heard.push_back({recording, {}, {}, 0, {}});
  }
  void recordingAudio(const float* left, const float* right, int numSamples) override {
    heard.back().left.insert(heard.back().left.end(), left, left + numSamples);
    heard.back().right.insert(heard.back().right.end(), right, right + numSamples);
  }
  void recordingEnds(const std::string& file) override {
    ++heard.back().ends;
    heard.back().file = file;
  }

  std::vector<Heard> heard;
};

// Instrument that stops at one of its blocks until released: a render that is certainly in the
// middle of it.
class HeldSynth final : public TestProcessor {
 public:
  HeldSynth() : TestProcessor(true) {}
  void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override {
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
      juce::FloatVectorOperations::fill(buffer.getWritePointer(ch), 0.25f, buffer.getNumSamples());
    std::unique_lock<std::mutex> lock(mutex_);
    if (++blocks_ != 20) return;
    held_ = true;
    changed_.notify_all();
    changed_.wait_for(lock, std::chrono::seconds(20), [&] { return released_; });
  }
  bool waitUntilHeld() {
    std::unique_lock<std::mutex> lock(mutex_);
    return changed_.wait_for(lock, std::chrono::seconds(20), [&] { return held_; });
  }
  void release() {
    const std::lock_guard<std::mutex> lock(mutex_);
    released_ = true;
    changed_.notify_all();
  }

 private:
  std::mutex mutex_;
  std::condition_variable changed_;
  int blocks_ = 0;
  bool held_ = false;
  bool released_ = false;
};

struct Rig {
  test::TempDir dir;
  Session session;
  TestInstances instances;
  Renderer renderer{session, &instances, nullptr};
  Listener listener;
  std::vector<std::thread> threads;

  Rig() { renderer.setMonitor(&listener); }
  ~Rig() { join(); }
  void join() {
    for (auto& thread : threads)
      thread.join();
    threads.clear();
  }

  std::string file(const std::string& name) const {
    return files::toUtf8(dir.path() / files::fromUtf8(name));
  }

  // A track that plays one note from `start` to `end`. Returns its id.
  std::string addPart(const std::string& name, double start, double end) {
    std::string id;
    session.transact("setup", [&](Project& project) {
      Track& track = addTrack(project, name);
      id = track.id;
      track.instrument =
          makeSlot(project, "builtin:test");  // others get half a second of silence first
      instances.add<GateSynth>(track.instrument->id);
      addMidiClip(project, track, start, end - start, {{0, end - start, 60, 64}});
    });
    return id;
  }
  std::shared_ptr<HeldSynth> addHeldPart() {
    const std::string id = addPart("Violas", 0, 8);
    return instances.add<HeldSynth>(session.project().requireTrack(id).instrument->id);
  }
  void addEffect(const std::string& track,
                 const std::function<void(const std::string& slot)>& make) {
    session.transact("effect", [&](Project& project) {
      Track& owner = project.requireTrack(track);
      owner.fx.push_back(makeSlot(project));
      make(owner.fx.back().id);
    });
  }

  // As a Worker command runs it, while this thread goes on. `failure`: its error code.
  void renderAside(const std::string& name, std::string& failure) {
    threads.emplace_back([this, name, &failure] {
      try {
        renderer.render({{"file", file(name)}}, {}, {"agent", "composer"});
      } catch (const CommandError& e) {
        failure = e.code;
      }
    });
  }
  // What the listener is told of an export of that much of the project.
  RenderMonitor::Recording recordingOf(json options) {
    options["file"] = file("some.wav");
    options["tailSec"] = 0;
    options["analyze"] = false;
    renderer.render(options);
    return listener.heard.back().recording;
  }
};

juce::AudioBuffer<float> read(const std::string& path) {
  double rate = 0;
  return readAudioFile(files::fromUtf8(path), rate);
}

// Whether the file has these very samples from `from` on, for `count` samples.
bool same(const juce::AudioBuffer<float>& file, const Listener::Heard& heard, int count) {
  if (file.getNumSamples() < count || heard.left.size() < static_cast<std::size_t>(count) ||
      heard.right.size() != heard.left.size())
    return false;
  for (int i = 0; i < count; ++i)
    if (file.getSample(0, i) != heard.left[static_cast<std::size_t>(i)] ||
        file.getSample(1, i) != heard.right[static_cast<std::size_t>(i)])
      return false;
  return true;
}

float loudest(const std::vector<float>& samples, std::size_t from = 0) {
  float peak = 0;
  for (std::size_t i = from; i < samples.size(); ++i)
    peak = std::max(peak, std::abs(samples[i]));
  return peak;
}

}  // namespace

TEST_CASE("what is heard of an export is, sample by sample, the file it writes", "[render][live]") {
  Rig rig;
  const std::string violas = rig.addPart("Violas", 0, 3);
  const std::string cellos = rig.addPart("Cellos", 1, 4);
  rig.session.transact("mix", [&](Project& project) { project.requireTrack(cellos).pan = -0.5; });
  // The mix leaves the graph 700 samples late (more than a block), which nobody should hear.
  rig.addEffect(violas, [&](const std::string& slot) { rig.instances.add<LatencyFx>(slot, 700); });
  rig.addEffect(cellos, [&](const std::string& slot) { rig.instances.add<EchoFx>(slot); });
  json options = {{"file", rig.file("violões.wav")}, {"bitDepth", 32}};

  SECTION("with a tail of a given length") {
    options["tailSec"] = 0.25;
    rig.renderer.render(options);
    const auto file = read(rig.file("violões.wav"));
    REQUIRE(rig.listener.heard.size() == 1);
    const Listener::Heard& heard = rig.listener.heard[0];
    REQUIRE(file.getNumSamples() == 96000 + 12000);  // 4 beats and the tail
    CHECK(heard.left.size() == 96000 + 12000);
    CHECK(same(file, heard, file.getNumSamples()));
    CHECK(heard.left[0] == Approx(64.0 / 127.0).margin(1e-6));  // the first note is at its start
    CHECK(heard.left != heard.right);
  }
  SECTION("with the tail that the echo needs: the file fades out in the silence after it") {
    const json result = rig.renderer.render(options);
    const auto file = read(rig.file("violões.wav"));
    const Listener::Heard& heard = rig.listener.heard[0];
    REQUIRE(result["tailSec"].get<double>() > 0.2);
    CHECK(same(file, heard, file.getNumSamples() - 2400));
    CHECK(heard.left.size() >= static_cast<std::size_t>(file.getNumSamples()));
    CHECK(loudest(heard.left, static_cast<std::size_t>(file.getNumSamples()) - 2400) <
          1.1e-3f);  // -60 dBFS
  }
  SECTION("a part of the song") {
    options.update({{"start", 2}, {"end", 3}, {"tailSec", 0}});
    rig.renderer.render(options);
    const auto file = read(rig.file("violões.wav"));
    REQUIRE(file.getNumSamples() == 24000);
    CHECK(rig.listener.heard[0].left.size() == 24000);
    CHECK(same(file, rig.listener.heard[0], 24000));
  }
  SECTION("before it is normalized") {
    options.update({{"normalize", true}, {"normalizePeakDb", -1.0}, {"tailSec", 0}});
    const json result = rig.renderer.render(options);
    const auto file = read(rig.file("violões.wav"));
    const Listener::Heard& heard = rig.listener.heard[0];
    REQUIRE(heard.left.size() == static_cast<std::size_t>(file.getNumSamples()));
    const float gain = file.getSample(0, 0) / heard.left[0];
    CHECK(20.0 * std::log10(gain) == Approx(result["normalizeGainDb"].get<double>()).margin(0.06));
    CHECK(std::abs(gain - 1.0f) > 0.01f);
    CHECK(file.getSample(0, 90000) == Approx(heard.left[90000] * gain).margin(1e-5));
  }
}

TEST_CASE("an export is introduced to its listener, and its position can be followed",
          "[render][live]") {
  Rig rig;
  const auto synth = rig.addHeldPart();
  rig.session.transact("name", [](Project& project) { project.name = "Canção"; });
  std::string failure;
  rig.threads.emplace_back([&] {
    try {
      rig.renderer.render(
          {{"file", rig.file("a.wav")}, {"start", 2}, {"end", 6}, {"sampleRate", 44100}}, {},
          {"human", "Ana"});
    } catch (const CommandError& e) {
      failure = e.what();
    }
  });
  REQUIRE(synth->waitUntilHeld());
  const ExportStatus status = rig.renderer.exportStatus();
  CHECK(status.startBeat == 2.0);
  CHECK(status.endBeat == 6.0);
  CHECK(status.beat > 2.0);
  CHECK(status.beat < 3.0);
  synth->release();
  rig.join();
  CHECK(failure.empty());
  CHECK(rig.renderer.exportStatus().beat <= 6.0);

  REQUIRE(rig.listener.heard.size() == 1);
  const Listener::Heard& heard = rig.listener.heard[0];
  CHECK(heard.recording.exportId == status.id);
  CHECK(heard.recording.by == CallerInfo{"human", "Ana"});
  CHECK(heard.recording.sampleRate == 44100.0);
  CHECK(heard.recording.startBeat == 2.0);
  CHECK(heard.recording.endBeat == 6.0);
  CHECK(heard.recording.seconds == Approx(2.0));
  CHECK(heard.recording.project == "Canção");
  CHECK(heard.recording.sounding == std::vector<std::string>{"Violas"});
  CHECK(heard.ends == 1);
  CHECK(heard.file == rig.file("a.wav"));
}

TEST_CASE("the listener knows whether it hears the whole song, and who plays", "[render][live]") {
  using Names = std::vector<std::string>;
  Rig rig;
  rig.session.transact("tempo", [](Project& project) { project.tempo = {{0, 480}}; });
  const std::string violas = rig.addPart("Violas", 0, 16);
  const std::string cellos = rig.addPart("Cellos", 0, 8);
  const std::string drums = rig.addPart("Bateria", 8, 20);
  const auto set = [&](const std::string& track, bool mute, bool solo) {
    rig.session.transact("set", [&](Project& project) {
      project.requireTrack(track).mute = mute;
      project.requireTrack(track).solo = solo;
    });
  };

  SECTION("all of it, also with an end a little before the last clip's") {
    const RenderMonitor::Recording all = rig.recordingOf(json::object());
    CHECK(all.wholeSong);
    CHECK(all.everything);
    CHECK(all.tracks == 3);
    CHECK(all.leftOut == 0);
    CHECK(all.sounding == Names{"Violas", "Cellos", "Bateria"});
    CHECK(rig.recordingOf({{"start", 0}, {"end", 19}}).wholeSong);
    // Files of single tracks next to it do not make the mix another one.
    const RenderMonitor::Recording stems = rig.recordingOf({{"tracks", {violas}}});
    CHECK(stems.wholeSong);
    CHECK(stems.sounding.size() == 3);
  }
  SECTION("a stretch of it is not") {
    const RenderMonitor::Recording beginning = rig.recordingOf({{"end", 8}});
    CHECK_FALSE(beginning.wholeSong);
    CHECK(beginning.everything);  // of what plays there
    CHECK(beginning.tracks == 3);
    CHECK(beginning.sounding == Names{"Violas", "Cellos"});  // the drums begin where it ends
    const RenderMonitor::Recording rest = rig.recordingOf({{"start", 8}});
    CHECK_FALSE(rest.wholeSong);
    CHECK(rest.sounding == Names{"Violas", "Bateria"});
    CHECK_FALSE(rig.recordingOf({{"end", 12}}).wholeSong);
  }
  SECTION("a muted track was left out of the song") {
    set(drums, /*mute=*/true, /*solo=*/false);
    const RenderMonitor::Recording rest = rig.recordingOf(json::object());
    CHECK(rest.wholeSong);
    CHECK(rest.sounding == Names{"Violas", "Cellos"});
    CHECK(rest.tracks == 3);
    CHECK(rest.leftOut == 1);
    CHECK(rig.recordingOf({{"end", 16}}).wholeSong);  // where the last of the others ends
    CHECK(rig.recordingOf({{"end", 8}}).leftOut == 0);  // it would not have played there
  }
  SECTION("a soloed one is being tried") {
    set(cellos, /*mute=*/false, /*solo=*/true);
    const RenderMonitor::Recording alone = rig.recordingOf(json::object());
    CHECK_FALSE(alone.wholeSong);
    CHECK_FALSE(alone.everything);
    CHECK(alone.sounding == Names{"Cellos"});
  }
  SECTION("a soloed bus is what goes through it") {
    std::string bus;
    rig.session.transact("bus", [&](Project& project) {
      const std::string all = addTrack(project, "Tudo").id;
      Track& strings = addTrack(project, "Cordas");
      bus = strings.id;
      strings.output = all;
      project.requireTrack(violas).output = bus;
      project.requireTrack(cellos).output = bus;
    });
    set(bus, /*mute=*/false, /*solo=*/true);
    const RenderMonitor::Recording strings = rig.recordingOf(json::object());
    CHECK(strings.sounding == Names{"Violas", "Cellos"});
    CHECK_FALSE(strings.everything);
    // Nothing is left out of that by the solo of one through which all of it goes.
    rig.session.transact("all", [&](Project& project) { project.requireTrack(drums).output = bus; });
    CHECK(rig.recordingOf(json::object()).wholeSong);
  }
  SECTION("a muted bus silences what goes through it") {
    std::string bus;
    rig.session.transact("bus", [&](Project& project) {
      const std::string all = addTrack(project, "Tudo").id;
      Track& strings = addTrack(project, "Cordas");
      bus = strings.id;
      strings.output = all;
      project.requireTrack(violas).output = bus;
      project.requireTrack(cellos).output = bus;
    });
    set(bus, /*mute=*/true, /*solo=*/false);
    const RenderMonitor::Recording rest = rig.recordingOf(json::object());
    CHECK(rest.sounding == Names{"Bateria"});
    CHECK(rest.leftOut == 2);
  }
  SECTION("of a soloed return one hears what is sent to it") {
    std::string reverb;
    rig.session.transact("return", [&](Project& project) {
      reverb = addTrack(project, "Reverb").id;
      for (const std::string& track : {violas, cellos, drums})
        project.requireTrack(track).sends.push_back({project.allocId(idPrefix::send), reverb, 0, false, json::object()});
    });
    CHECK(rig.recordingOf(json::object()).sounding.size() == 3);
    set(reverb, /*mute=*/false, /*solo=*/true);
    const RenderMonitor::Recording wet = rig.recordingOf(json::object());
    CHECK(wet.sounding == Names{"Reverb"});
    CHECK_FALSE(wet.everything);
  }
  SECTION("unless nothing that would play is silenced by it") {
    set(violas, /*mute=*/false, /*solo=*/true);
    set(cellos, /*mute=*/true, /*solo=*/false);
    set(drums, /*mute=*/false, /*solo=*/true);
    CHECK(rig.recordingOf(json::object()).wholeSong);
  }
}

TEST_CASE("an export that is cancelled or fails ends without a file for its listener",
          "[render][live]") {
  Rig rig;
  const auto synth = rig.addHeldPart();
  std::string failure;

  // One that fails before there is audio has nothing to hear.
  CHECK(expectError([&] {
          rig.renderer.render({{"start", 9}, {"end", 3}, {"file", rig.file("a.wav")}});
        }).code == errc::state);
  CHECK(rig.listener.heard.empty());

  SECTION("cancelled") {
    rig.renderAside("a.wav", failure);
    REQUIRE(synth->waitUntilHeld());
    CHECK(rig.renderer.cancelExport(rig.renderer.exportStatus().id));
    synth->release();
    rig.join();
    CHECK(failure == errc::cancelled);
    CHECK(rig.listener.heard[0].left.size() < 192000);  // it did not go on to the end
  }
  SECTION("its file cannot be written") {
    rig.renderAside("takes/a.wav", failure);
    REQUIRE(synth->waitUntilHeld());
    std::filesystem::remove_all(rig.dir.path() / "takes");
    files::writeTextAtomic(rig.dir.path() / "takes", "no folder any more");
    synth->release();
    rig.join();
    CHECK(failure == errc::io);
  }
  REQUIRE(rig.listener.heard.size() == 1);
  CHECK(rig.listener.heard[0].ends == 1);
  CHECK(rig.listener.heard[0].file.empty());
  CHECK_FALSE(rig.listener.heard[0].left.empty());

  // The next one is heard as if nothing had been.
  rig.renderer.render({{"file", rig.file("b.wav")}, {"end", 1}, {"tailSec", 0}});
  REQUIRE(rig.listener.heard.size() == 2);
  CHECK(rig.listener.heard[1].file == rig.file("b.wav"));
  CHECK(rig.listener.heard[1].left.size() == 24000);
}

TEST_CASE("a listener hears the exports that start while it listens, and no analysis",
          "[render][live]") {
  Rig rig;
  const auto synth = rig.addHeldPart();
  const std::string track = rig.session.project().tracks[0].id;
  rig.renderer.setMonitor(nullptr);
  std::string failure;
  rig.renderAside("a.wav", failure);
  REQUIRE(synth->waitUntilHeld());
  rig.renderer.setMonitor(&rig.listener);  // too late for this one
  synth->release();
  rig.join();
  CHECK(failure.empty());
  CHECK(rig.listener.heard.empty());

  rig.renderer.analyze({{"track", track}, {"end", 1}});
  CHECK(rig.listener.heard.empty());
  rig.renderer.render({{"file", rig.file("b.wav")}, {"end", 1}});
  CHECK(rig.listener.heard.size() == 1);
  rig.renderer.setMonitor(nullptr);
  rig.renderer.render({{"file", rig.file("c.wav")}, {"end", 1}});
  CHECK(rig.listener.heard.size() == 1);
}

TEST_CASE("the renderer is busy exactly while it uses the plugins", "[render][live]") {
  Rig rig;
  const auto synth = rig.addHeldPart();
  const std::string track = rig.session.project().tracks[0].id;
  CHECK_FALSE(rig.renderer.isBusy());

  SECTION("an export") {
    std::string failure;
    rig.renderAside("a.wav", failure);
    REQUIRE(synth->waitUntilHeld());
    CHECK(rig.renderer.isBusy());
    CHECK(rig.renderer.isBusy());  // asking does not end it
    synth->release();
    rig.join();
    CHECK(failure.empty());
  }
  SECTION("one that is cancelled, until it has stopped") {
    std::string failure;
    rig.renderAside("a.wav", failure);
    REQUIRE(synth->waitUntilHeld());
    CHECK(rig.renderer.cancelExport());
    CHECK(rig.renderer.isBusy());
    synth->release();
    rig.join();
    CHECK(failure == errc::cancelled);
  }
  SECTION("an analysis, which is no export") {
    rig.threads.emplace_back([&] { rig.renderer.analyze({{"track", track}}); });
    REQUIRE(synth->waitUntilHeld());
    CHECK(rig.renderer.isBusy());
    CHECK_FALSE(rig.renderer.exportStatus().active);
    synth->release();
    rig.join();
  }
  CHECK_FALSE(rig.renderer.isBusy());
}

TEST_CASE("the copy in the live folder is what the agent recorded", "[render][live]") {
  test::LiveScope live;
  live.actAs("ni-samuel-violas");
  live::writeViewer(false);
  live::RecordingWriter writer;
  Rig rig;
  rig.addPart("Violas", 1, 3);
  rig.renderer.setMonitor(&writer);
  rig.renderer.render(
      {{"file", rig.file("take.wav")}, {"bitDepth", 32}, {"end", 4}, {"tailSec", 0}});
  writer.flush();

  const auto described = live::jsonFiles(live::recordingsDirectory());
  REQUIRE(described.size() == 1);
  const json what = live::readObject(described[0]);
  CHECK(what["what"] == "Violas");
  CHECK(what["source"] == rig.file("take.wav"));
  CHECK(what["seconds"] == 2.0);
  CHECK(what["soundFrom"] == 0.5);
  CHECK(what["soundTo"] == 1.5);

  const auto file = read(rig.file("take.wav"));
  const auto copy = read(files::toUtf8(live::recordingsDirectory() /
                                       files::fromUtf8(what["audio"].get<std::string>())));
  REQUIRE(copy.getNumSamples() == file.getNumSamples());
  REQUIRE(copy.getNumChannels() == 2);
  bool equal = true;
  for (int ch = 0; ch < 2; ++ch)
    for (int i = 0; i < file.getNumSamples(); ++i)
      equal = equal && copy.getSample(ch, i) == file.getSample(ch, i);
  CHECK(equal);
  rig.renderer.setMonitor(nullptr);
}
