#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <mutex>
#include <set>
#include <thread>
#include <utility>
#include <vector>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "GraphTestSupport.h"
#include "PluginTestSupport.h"
#include "core/commands/CoreCommands.h"
#include "engine/Engine.h"
#include "engine/io/Transport.h"
#include "engine/plugins/PluginHost.h"
#include "engine/render/ExportFiles.h"
#include "engine/render/Renderer.h"

#if JUCE_WINDOWS
#include <windows.h>
#endif

// The export as everybody else sees it: its status, the lock it puts on the project, how
// it is cancelled, and what it leaves on disk.

using namespace maxdaw;
using namespace maxdaw::graphtest;
using Catch::Matchers::ContainsSubstring;
using test::expectError;

namespace {

// Instrument that stops at its `stopAt`th block until released: an export that is
// certainly in the middle of rendering.
class HeldSynth final : public TestProcessor {
 public:
  explicit HeldSynth(int stopAt = 20) : TestProcessor(true), stopAt_(stopAt) {}

  void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override {
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
      juce::FloatVectorOperations::fill(buffer.getWritePointer(ch), 0.25f, buffer.getNumSamples());
    std::unique_lock<std::mutex> lock(mutex_);
    if (++blocks_ != stopAt_ || released_) return;
    held_ = true;
    changed_.notify_all();
    changed_.wait(lock, [&] { return released_; });
    held_ = false;
  }
  void waitUntilHeld() {
    std::unique_lock<std::mutex> lock(mutex_);
    REQUIRE(changed_.wait_for(lock, std::chrono::seconds(20), [&] { return held_; }));
  }
  void release() {
    const std::lock_guard<std::mutex> lock(mutex_);
    released_ = true;
    changed_.notify_all();
  }
  int blocks() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return blocks_;
  }

 private:
  mutable std::mutex mutex_;
  std::condition_variable changed_;
  int stopAt_;
  int blocks_ = 0;
  bool held_ = false;
  bool released_ = false;
};

// Instrument that takes a millisecond per block, so a long range takes seconds.
class SlowSynth final : public TestProcessor {
 public:
  SlowSynth() : TestProcessor(true) {}
  void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override {
    buffer.clear();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
};

struct EditorSwitch : PluginInstances {
  explicit EditorSwitch(TestInstances& target) : instances(target) {}
  std::vector<std::string> sync(const Project& project) override { return instances.sync(project); }
  std::shared_ptr<juce::AudioProcessor> processorFor(std::string_view slotId) const override {
    return instances.processorFor(slotId);
  }
  void setEditorsEnabled(bool enabled) override { states.push_back(enabled); }

  TestInstances& instances;
  std::vector<bool> states;
};

struct Services final : EngineServices {
  PluginService* plugins() override { return nullptr; }
  TransportService* transport() override { return nullptr; }
  RenderService* renderer() override { return service; }
  DeviceService* devices() override { return nullptr; }
  RenderService* service = nullptr;
};

// A session with core commands and a renderer; what the engine's own commands add is
// tested on a real Engine below.
struct ExportRig {
  test::TempDir dir;
  Session session;
  CommandRegistry registry;
  TestInstances instances;
  EditorSwitch editors{instances};
  Services services;
  Transport transport{session, &editors, nullptr};
  Renderer renderer{session, &editors, &transport};
  CommandContext context{session, registry, &services};
  std::vector<std::thread> threads;

  ExportRig() {
    registerCoreCommands(registry);
    services.service = &renderer;
  }
  ~ExportRig() {
    for (auto& thread : threads)
      if (thread.joinable()) thread.join();
  }

  template <typename Synth, typename... Args>
  std::shared_ptr<Synth> addSynth(double beats, Args&&... args) {
    std::shared_ptr<Synth> synth;
    session.transact("setup", [&](Project& project) {
      Track& track = addTrack(project);
      track.instrument = makeSlot(project, "builtin:test");
      synth = instances.add<Synth>(track.instrument->id, std::forward<Args>(args)...);
      addMidiClip(project, project.tracks.back(), 0, beats, {{0, beats, 60, 100}});
    });
    return synth;
  }

  json run(const std::string& name, const json& params = json::object()) {
    return registry.run(context, name, params);
  }
  std::string file(const std::string& name) const {
    return files::toUtf8(dir.path() / files::fromUtf8(name));
  }
  std::filesystem::path path(const std::string& name) const {
    return dir.path() / files::fromUtf8(name);
  }

  // The render on a thread of its own, as a Worker command runs it.
  struct Outcome {
    json result;
    std::string code;
    std::string message;
    std::atomic<bool> begun{false};
    std::atomic<bool> ended{false};  // the other three may be read from here on
  };
  std::shared_ptr<Outcome> renderAside(const json& params, const CallerInfo& caller = {}) {
    auto outcome = std::make_shared<Outcome>();
    threads.emplace_back([this, params, caller, outcome] {
      try {
        outcome->result = renderer.render(params, {}, caller);
      } catch (const CommandError& e) {
        outcome->code = e.code;
        outcome->message = e.what();
      }
      outcome->ended = true;
    });
    return outcome;
  }
  void join() {
    for (auto& thread : threads)
      thread.join();
    threads.clear();
  }
  bool waitFor(const std::function<bool()>& condition) const {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (!condition()) {
      if (std::chrono::steady_clock::now() > until) return false;
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return true;
  }
};

void writeText(const std::filesystem::path& file, const std::string& content) {
  files::writeTextAtomic(file, content);
}

std::set<std::string> filesIn(const std::filesystem::path& directory) {
  std::set<std::string> names;
  std::error_code ec;
  for (const auto& entry : std::filesystem::directory_iterator(directory, ec))
    names.insert(files::toUtf8(entry.path().filename()));
  return names;
}

}  // namespace

TEST_CASE("an export is announced before it copies the project and until its files are in place",
          "[render][export]") {
  ExportRig rig;
  rig.addSynth<GateSynth>(4);
  CHECK(rig.renderer.exportStatus().id == 0);
  CHECK_FALSE(rig.renderer.exportStatus().active);

  std::vector<ExportStatus> seen;
  const json result = rig.renderer.render(
      {{"file", rig.file("song.wav")}},
      [&](double, const std::string&) { seen.push_back(rig.renderer.exportStatus()); },
      CallerInfo{"human", "Ana"});
  REQUIRE(seen.size() >= 4);
  double fraction = 0;
  for (const auto& status : seen) {
    CHECK(status.active);
    CHECK(status.id == 1);
    CHECK(status.byKind == "human");
    CHECK(status.byName == "Ana");
    CHECK(status.file == rig.file("song.wav"));
    CHECK(status.outcome.empty());
    CHECK(status.fraction >= fraction);
    fraction = status.fraction;
  }
  CHECK(seen.front().message == "preparing plugins");
  const bool wrote = std::any_of(seen.begin(), seen.end(),
                                 [](const auto& s) { return s.message == "writing song.wav"; });
  CHECK(wrote);

  const ExportStatus done = rig.renderer.exportStatus();
  CHECK_FALSE(done.active);
  CHECK(done.outcome == "done");
  CHECK(done.fraction == 1.0);
  CHECK(done.elapsedSec > 0);
  REQUIRE(done.result != nullptr);
  CHECK(*done.result == result);
  CHECK(filesIn(rig.dir.path()) == std::set<std::string>{"song.wav"});
  // Plugin windows took no input meanwhile, and do again.
  CHECK(rig.editors.states == std::vector<bool>{false, true});

  // A failure is told the same way, and unlocks as well.
  CHECK(expectError([&] {
          rig.renderer.render({{"start", 9}, {"end", 3}, {"file", rig.file("x.wav")}});
        }).code == errc::state);
  const ExportStatus failed = rig.renderer.exportStatus();
  CHECK(failed.id == 2);
  CHECK_FALSE(failed.active);
  CHECK(failed.outcome == "failed");
  CHECK(failed.error == "The render range is empty");
  CHECK(failed.result == nullptr);
  CHECK(rig.editors.states.back() == true);

  // Measuring is not exporting.
  rig.renderer.analyze({{"track", rig.session.project().tracks[0].id}});
  CHECK(rig.renderer.exportStatus().id == 2);
}

TEST_CASE("the project is locked while an export runs", "[render][export]") {
  ExportRig rig;
  const auto synth = rig.addSynth<HeldSynth>(8);
  rig.run("track.add", {{"name", "Before"}});
  const auto outcome =
      rig.renderAside({{"file", rig.file("song.wav")}}, CallerInfo{"agent", "composer"});
  synth->waitUntilHeld();
  REQUIRE(rig.renderer.exportStatus().active);

  const std::size_t tracks = rig.session.project().tracks.size();
  const CommandError refused = expectError([&] { rig.run("track.add", {{"name", "Late"}}); });
  CHECK(refused.code == errc::state);
  CHECK_THAT(refused.what(), ContainsSubstring("composer"));
  CHECK_THAT(refused.hint, ContainsSubstring("render.cancel"));
  const json batch = {
      {"commands", json::array({{{"cmd", "track.add"}, {"params", {{"name", "Late"}}}}})}};
  CHECK(expectError([&] { rig.run("batch", batch); }).code == errc::state);
  CHECK(rig.session.project().tracks.size() == tracks);

  // Looking and talking stay possible.
  CHECK_NOTHROW(rig.run("project.overview"));
  CHECK_NOTHROW(rig.run("track.list"));
  CHECK_NOTHROW(rig.run("comment.add", {{"message", "o refrão pode crescer mais"}}));

  synth->release();
  rig.join();
  CHECK(outcome->code.empty());
  CHECK_NOTHROW(rig.run("track.add", {{"name", "After"}}));
}

TEST_CASE("a cancelled export stops soon and leaves everything as it was", "[render][export]") {
  ExportRig rig;
  const auto synth =
      rig.addSynth<SlowSynth>(240);  // two minutes of audio: ten seconds of rendering
  writeText(rig.path("song.wav"), "the old one");
  writeText(rig.path("song.png"), "the old picture");
  CHECK_FALSE(rig.renderer.cancelExport());  // nothing to cancel yet

  const auto outcome = rig.renderAside({{"file", rig.file("song.wav")},
                                        {"tracks", {"*"}},
                                        {"spectrogram", rig.file("song.png")},
                                        {"keepPrevious", true}});
  REQUIRE(rig.waitFor([&] { return rig.renderer.exportStatus().fraction > 0.03; }));
  const auto asked = std::chrono::steady_clock::now();
  CHECK(rig.renderer.cancelExport());
  rig.join();
  const double took =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - asked).count();
  CHECK(took < 1.0);

  CHECK(outcome->code == errc::cancelled);
  const ExportStatus status = rig.renderer.exportStatus();
  CHECK_FALSE(status.active);
  CHECK_FALSE(status.cancelling);
  CHECK(status.outcome == "cancelled");
  CHECK(filesIn(rig.dir.path()) == std::set<std::string>{"song.png", "song.wav"});
  CHECK(files::readText(rig.path("song.wav")) == "the old one");
  CHECK(files::readText(rig.path("song.png")) == "the old picture");
  // Realtime has its processors back, the windows their input, and the next export runs.
  CHECK_FALSE(synth->isNonRealtime());
  CHECK_NOTHROW(rig.transport.playFrom(0.0));
  rig.transport.stop();
  CHECK(rig.editors.states == std::vector<bool>{false, true});
  CHECK_FALSE(rig.renderer.cancelExport());
  const json next =
      rig.renderer.render({{"file", rig.file("song.wav")}, {"end", 1}, {"tailSec", 0}});
  CHECK(next["durationSec"] == 0.5);
}

TEST_CASE("exports wait for each other, and a waiting one can be cancelled", "[render][export]") {
  ExportRig rig;
  const auto synth = rig.addSynth<HeldSynth>(8);

  SECTION("the second becomes the running one when the first has ended") {
    const auto first = rig.renderAside({{"file", rig.file("a.wav")}}, CallerInfo{"human", "Ana"});
    synth->waitUntilHeld();
    const auto second =
        rig.renderAside({{"file", rig.file("b.wav")}}, CallerInfo{"agent", "mixer"});
    REQUIRE(rig.waitFor([&] { return !rig.renderer.waitingExports().empty(); }));
    CHECK(rig.renderer.exportStatus().id == 1);
    CHECK(rig.renderer.exportStatus().byName == "Ana");
    CHECK(rig.renderer.cancelExport());  // the one that runs
    synth->release();
    rig.join();
    CHECK(first->code == errc::cancelled);
    CHECK(second->code.empty());
    CHECK(rig.renderer.exportStatus().id == 2);
    CHECK(rig.renderer.exportStatus().byName == "mixer");
    CHECK(filesIn(rig.dir.path()) == std::set<std::string>{"b.wav"});
  }
  SECTION("the end of each is told, however soon the next one starts") {
    const auto first = rig.renderAside({{"file", rig.file("a.wav")}}, CallerInfo{"human", "Ana"});
    synth->waitUntilHeld();
    rig.renderAside({{"file", rig.file("b.wav")}}, CallerInfo{"agent", "mixer"});
    REQUIRE(rig.waitFor([&] { return !rig.renderer.waitingExports().empty(); }));
    const auto waiting = rig.renderer.waitingExports();
    REQUIRE(waiting.size() == 1);
    CHECK(waiting[0].id == 2);
    CHECK(waiting[0].byName == "mixer");
    CHECK(waiting[0].file == rig.file("b.wav"));
    CHECK(waiting[0].message == "waiting for Ana's export to end");
    CHECK_FALSE(waiting[0].active);
    CHECK(rig.renderer.endedExports(0).empty());
    synth->release();
    rig.join();

    const auto ended = rig.renderer.endedExports(0);
    REQUIRE(ended.size() == 2);
    CHECK(ended[0].id == 1);
    CHECK(ended[0].byKind == "human");
    CHECK(ended[0].outcome == "done");
    REQUIRE(ended[0].result != nullptr);
    CHECK(*ended[0].result == first->result);
    CHECK(ended[1].id == 2);
    REQUIRE(rig.renderer.endedExports(1).size() == 1);
    CHECK(rig.renderer.endedExports(1)[0].id == 2);
    CHECK(rig.renderer.endedExports(2).empty());
    CHECK(rig.renderer.waitingExports().empty());

    // Only the last few are remembered; whoever asks for more gets those.
    for (int i = 0; i < 9; ++i)
      expectError([&] { rig.renderer.render({{"start", 9}, {"end", 3}}); });
    CHECK(rig.renderer.endedExports(1).size() == 8);
    CHECK(rig.renderer.endedExports(1).back().id == 11);
  }
  SECTION("a cancel by id stops that one and no other") {
    const auto first = rig.renderAside({{"file", rig.file("a.wav")}}, CallerInfo{"agent", "mixer"});
    synth->waitUntilHeld();
    const auto second = rig.renderAside({{"file", rig.file("b.wav")}}, CallerInfo{"human", "Ana"});
    REQUIRE(rig.waitFor([&] { return rig.renderer.waitingExports().size() == 1; }));
    const auto third = rig.renderAside({{"file", rig.file("c.wav")}}, CallerInfo{"agent", "mixer"});
    REQUIRE(rig.waitFor([&] { return rig.renderer.waitingExports().size() == 2; }));
    CHECK_FALSE(rig.renderer.cancelExport(9));
    CHECK(rig.renderer.cancelExport(2));
    REQUIRE(rig.waitFor([&] { return second->ended.load(); }));
    CHECK(second->code == errc::cancelled);
    CHECK(rig.renderer.exportStatus().active);
    CHECK_FALSE(rig.renderer.exportStatus().cancelling);
    // It ended before the one asked for earlier: both are still told, in that order.
    REQUIRE(rig.renderer.endedExports(0).size() == 1);
    CHECK(rig.renderer.endedExports(0)[0].outcome == "cancelled");
    synth->release();
    rig.join();
    CHECK(first->code.empty());
    CHECK(third->code.empty());
    REQUIRE(rig.renderer.endedExports(2).size() == 2);
    CHECK(rig.renderer.endedExports(2)[0].id == 1);
    CHECK_FALSE(rig.renderer.cancelExport(1));
  }
  SECTION("an export behind a measurement gives up without having started") {
    const std::string track = rig.session.project().tracks[0].id;
    rig.threads.emplace_back(
        [&] { rig.renderer.analyze({{"track", track}}, {}, CallerInfo{"agent", "composer"}); });
    synth->waitUntilHeld();
    CHECK_FALSE(rig.renderer.exportStatus().active);
    const auto waiting = rig.renderAside({{"file", rig.file("a.wav")}});
    REQUIRE(rig.waitFor([&] { return !rig.renderer.waitingExports().empty(); }));
    CHECK(rig.renderer.waitingExports()[0].message ==
          "waiting for composer's analysis of " + track + " to end");
    CHECK(rig.renderer.cancelExport());
    REQUIRE(rig.waitFor([&] { return waiting->ended.load(); }));
    CHECK(waiting->code == errc::cancelled);
    CHECK(rig.renderer.exportStatus().id == 0);
    REQUIRE(rig.renderer.endedExports(0).size() == 1);
    CHECK(rig.renderer.endedExports(0)[0].outcome == "cancelled");
    synth->release();
  }
}

TEST_CASE("nothing renders on when the host ends", "[render][export]") {
  ExportRig rig;
  const auto synth = rig.addSynth<SlowSynth>(240);  // ten seconds of rendering
  const std::string track = rig.session.project().tracks.front().id;
  const auto analyzeAside = [&](const json& params) {
    auto outcome = std::make_shared<ExportRig::Outcome>();
    rig.threads.emplace_back([&rig, params, outcome] {
      try {
        outcome->result = rig.renderer.analyze(params, [outcome](double fraction, const std::string&) { outcome->begun = fraction > 0; });
      } catch (const CommandError& e) {
        outcome->code = e.code;
      }
      outcome->ended = true;
    });
    return outcome;
  };
  std::vector<std::shared_ptr<ExportRig::Outcome>> work;
  SECTION("an analysis, one that waits for it, and an export") {
    work.push_back(analyzeAside({{"track", track}}));
    REQUIRE(rig.waitFor([&] { return work.front()->begun.load(); }));
    work.push_back(analyzeAside({{"track", track}}));
    work.push_back(rig.renderAside({{"file", rig.file("song.wav")}}));
    REQUIRE(rig.waitFor([&] { return !rig.renderer.waitingExports().empty(); }));
  }
  SECTION("an export, and an analysis that waits for it") {
    work.push_back(rig.renderAside({{"file", rig.file("song.wav")}}));
    REQUIRE(rig.waitFor([&] { return rig.renderer.exportStatus().fraction > 0.01; }));
    work.push_back(analyzeAside({{"track", track}}));
  }
  const auto asked = std::chrono::steady_clock::now();
  rig.renderer.shutDown();
  rig.join();
  CHECK(std::chrono::duration<double>(std::chrono::steady_clock::now() - asked).count() < 1.0);
  for (const auto& outcome : work) CHECK(outcome->code == errc::cancelled);
  CHECK(filesIn(rig.dir.path()).empty());

  // Nor does anything begin after it.
  CHECK(expectError([&] { rig.renderer.analyze({{"track", track}}, {}, {}); }).code == errc::cancelled);
  CHECK(expectError([&] { rig.renderer.render({{"file", rig.file("song.wav")}}); }).code == errc::cancelled);
}

TEST_CASE("an export has the take that is being recorded when it starts",
          "[render][export][record]") {
  ExportRig rig;
  std::string track;
  rig.session.transact("setup", [&](Project& project) {
    Track& added = addTrack(project);
    added.arm = true;
    added.instrument = makeSlot(project, "builtin:test");
    rig.instances.add<GateSynth>(added.instrument->id);
    track = added.id;
  });
  PlayerDriver driver(rig.transport.player(), 480);
  rig.transport.recordFrom(0.0, 0);
  driver.run(10);
  rig.transport.player().pushLiveMidi(juce::MidiMessage::noteOn(1, 60, juce::uint8{100}),
                                      driver.seconds);
  driver.run(50);
  rig.transport.player().pushLiveMidi(juce::MidiMessage::noteOff(1, 60), driver.seconds);
  driver.run(10);
  REQUIRE(rig.transport.isRecording());
  // The take is the only material there is.
  REQUIRE(rig.session.project().tracks[0].clips.empty());

  SECTION("render") {
    std::size_t clips = 0;
    std::size_t undoSteps = 0;
    const json result =
        rig.renderer.render({{"file", rig.file("song.wav")}}, [&](double, const std::string&) {
          if (clips != 0) return;
          clips = rig.session.project().tracks[0].clips.size();
          undoSteps = rig.session.undoLabels().size();
        });
    CHECK(result["perTrack"][track]["notes"] == 1);
    CHECK(result["perTrack"][track]["silent"] == false);
    // The project the export locked is the one it leaves.
    CHECK(clips == 1);
    CHECK(rig.session.undoLabels().size() == undoSteps);
  }
  SECTION("analyze") {
    CHECK(rig.renderer.analyze({{"track", track}})["notes"] == 1);
  }
  CHECK_FALSE(rig.transport.isRecording());
  CHECK(rig.session.project().tracks[0].clips.size() == 1);
}

TEST_CASE("keepPrevious moves what an export replaces to the history", "[render][export]") {
  ExportRig rig;
  rig.addSynth<GateSynth>(2);
  const std::filesystem::path project = rig.dir.path() / "Song";
  rig.run("project.save", {{"dir", files::toUtf8(project)}});
  const auto renders = project / "renders";
  const auto history = project / "history";
  const json params = {
      {"keepPrevious", true}, {"tracks", {"*"}}, {"file", files::toUtf8(renders / "mix.wav")}};

  CHECK_FALSE(rig.renderer.render(params).contains("previous"));  // nothing there yet
  CHECK_FALSE(std::filesystem::exists(history));
  const auto first = files::readBytes(renders / "mix.wav");

  rig.session.transact("louder", [](Project& p) { p.tracks[0].volumeDb = -6; });
  const json second = rig.renderer.render(params);
  REQUIRE(second.contains("previous"));
  const auto kept = files::fromUtf8(second["previous"].get<std::string>());
  CHECK((files::readBytes(kept) == first));
  CHECK_FALSE((files::readBytes(renders / "mix.wav") == first));
  CHECK(kept.parent_path() == history);
  // "mix 2026-07-24 18-05-33.wav", and the stem beside it
  const std::string name = files::toUtf8(kept.filename());
  CHECK(name.size() == std::string("mix 2026-07-24 18-05-33.wav").size());
  CHECK(name.rfind("mix 20", 0) == 0);
  CHECK(filesIn(history).size() == 2);

  // A second one of the same moment does not replace it.
  std::filesystem::last_write_time(renders / "mix.wav", std::filesystem::last_write_time(kept));
  const json third = rig.renderer.render(params);
  CHECK_THAT(third["previous"].get<std::string>(), ContainsSubstring("(2).wav"));
  CHECK(filesIn(history).size() == 4);

  // Without it the file is simply replaced.
  CHECK_FALSE(
      rig.renderer.render({{"file", files::toUtf8(renders / "mix.wav")}}).contains("previous"));
  CHECK(filesIn(history).size() == 4);
  CHECK(filesIn(renders).size() == 2);

  SECTION("a file elsewhere goes to this project's history too") {
    writeText(rig.path("master.wav"), "old master");
    const json result =
        rig.renderer.render({{"file", rig.file("master.wav")}, {"keepPrevious", true}});
    CHECK(files::fromUtf8(result["previous"].get<std::string>()).parent_path() == history);
  }
}

TEST_CASE("exports go to the project's media folder, under the project's own name",
          "[render][export]") {
  ExportRig rig;
  const auto synth = rig.addSynth<GateSynth>(2);
  rig.session.transact("name", [](Project& project) { project.name = "Refrão v1.2 (coração?)"; });
  const std::filesystem::path root = rig.dir.path() / "ssd";
  std::filesystem::create_directories(root);
  std::atomic<bool> connected{true};
  rig.session.setMediaRootSource(
      [&] { return connected ? root : rig.dir.path() / "gone" / "ssd"; });
  rig.run("project.save", {{"dir", rig.file("Song")}});

  const json result = rig.renderer.render({{"tailSec", 0}});
  const auto written = files::fromUtf8(result["file"].get<std::string>());
  CHECK(written.parent_path() == rig.session.mediaDirectory() / "renders");
  CHECK(written.parent_path().parent_path().parent_path() == root);
  CHECK(files::toUtf8(written.filename()) == "Refrão v1.2 (coração_).wav");
  CHECK(std::filesystem::is_regular_file(written));
  CHECK_FALSE(std::filesystem::exists(rig.path("Song") / "renders" / written.filename()));

  // Its drive is gone: said before a single block is rendered, and playback goes on.
  connected = false;
  rig.session.setMediaRootSource([&] { return rig.dir.path() / "gone" / "ssd"; });
  rig.transport.playFrom(0.0);
  const auto events = synth->events.size();
  const int prepared = synth->prepareCalls;
  const CommandError error = expectError([&] { rig.renderer.render({{"tailSec", 0}}); });
  CHECK(error.code == errc::io);
  CHECK_THAT(error.hint, ContainsSubstring("media.set"));
  CHECK(synth->events.size() == events);
  CHECK(synth->prepareCalls == prepared);
  CHECK(rig.transport.isPlaying());
  CHECK_FALSE(rig.renderer.exportStatus().active);
  rig.transport.stop();
  CHECK_FALSE(std::filesystem::exists(rig.path("gone")));
}

TEST_CASE("an export that cannot write its file says so before rendering", "[render][export]") {
  ExportRig rig;
  const auto synth = rig.addSynth<HeldSynth>(2, -1);
  writeText(rig.path("song.wav"), "the old one");

  SECTION("another program has the file open") {
    const std::ifstream open(rig.path("song.wav"), std::ios::binary);
    const CommandError error =
        expectError([&] { rig.renderer.render({{"file", rig.file("song.wav")}}); });
    CHECK(error.code == errc::io);
    CHECK_THAT(error.what(), ContainsSubstring("song.wav"));
  }
  SECTION("a folder has its name") {
    std::filesystem::create_directories(rig.path("taken.wav"));
    CHECK(expectError([&] { rig.renderer.render({{"file", rig.file("taken.wav")}}); }).code ==
          errc::io);
  }
  SECTION("its folder cannot be created") {
    CHECK(expectError([&] {
            rig.renderer.render({{"file", rig.file("song.wav/mix.wav")}});
          }).code == errc::io);
  }
  SECTION("two of its files would be the same") {
    CHECK(expectError([&] {
            rig.renderer.render({{"file", rig.file("a.wav")},
                                 {"spectrogram", rig.file("p.png")},
                                 {"waveform", rig.file("p.png")}});
          }).code == errc::invalid);
#if JUCE_WINDOWS
    CHECK(expectError([&] {
            rig.renderer.render({{"file", rig.file("a.wav")},
                                 {"spectrogram", rig.file("Refrão É.PNG")},
                                 {"waveform", rig.file("refrÃo é.png")}});
          }).code == errc::invalid);
#endif
  }
#if JUCE_WINDOWS
  // "<target>" fits into the longest path Windows takes, what it takes to replace it does not.
  const auto withPathOf = [&](std::size_t length) {
    const std::size_t folder = rig.dir.path().native().size() + 1;
    return rig.dir.path() / (std::string(length - folder - 4, 'x') + ".wav");
  };
  SECTION("its path is too long to replace the file") {
    const auto target = withPathOf(252);
    writeText(target.parent_path() / "short", "old");
    std::filesystem::rename(target.parent_path() / "short", target);
    const CommandError error =
        expectError([&] { rig.renderer.render({{"file", files::toUtf8(target)}}); });
    CHECK(error.code == errc::io);
    CHECK_THAT(error.what(), ContainsSubstring("too long"));
    CHECK(files::readText(target) == "old");
    std::filesystem::remove(target);
  }
  SECTION("its path is too long to keep the file it replaces") {
    const auto target = withPathOf(238);
    writeText(target, "old");
    const CommandError error = expectError(
        [&] { rig.renderer.render({{"file", files::toUtf8(target)}, {"keepPrevious", true}}); });
    CHECK(error.code == errc::io);
    CHECK_THAT(error.what(), ContainsSubstring("history"));
    CHECK(files::readText(target) == "old");
    CHECK_FALSE(std::filesystem::exists(rig.path("history")));
  }
#endif
  CHECK(synth->blocks() == 0);
  CHECK(files::readText(rig.path("song.wav")) == "the old one");
  CHECK(filesIn(rig.dir.path()).count("song.wav.part") == 0);
}

TEST_CASE("the files of an export are put in place together or not at all", "[export]") {
  test::TempDir dir;
  const auto mix = dir.path() / "mix.wav";
  const auto stem = dir.path() / "mix.t1.wav";
  writeText(mix, "old mix");
  writeText(stem, "old stem");
  {
    ExportFiles output(dir.path() / "history");
    writeText(output.add(mix), "new mix");
    writeText(output.add(stem), "new stem");
    CHECK(files::readText(mix) == "old mix");  // untouched until commit
    {
      const std::ifstream open(stem, std::ios::binary);  // opened after the check
      CHECK(expectError([&] { output.commit(); }).code == errc::io);
    }
    CHECK(files::readText(mix) == "old mix");
    CHECK(files::readText(stem) == "old stem");
    CHECK(filesIn(dir.path() / "history").empty());

    output.commit();
    CHECK(filesIn(dir.path() / "history").size() == 2);
    CHECK(files::readText(mix) == "new mix");
    CHECK(files::readText(stem) == "new stem");
  }
  CHECK(filesIn(dir.path()) == std::set<std::string>{"history", "mix.t1.wav", "mix.wav"});

  {
    ExportFiles abandoned;
    writeText(abandoned.add(mix), "half");
  }
  CHECK(files::readText(mix) == "new mix");
  CHECK(filesIn(dir.path()).count("mix.wav.part") == 0);
}

TEST_CASE("a project's name makes a file name every drive accepts", "[export]") {
  CHECK(exportFileName("Refrão v1.2") == "Refrão v1.2");
  CHECK(exportFileName("Заря 夜明け") == "Заря 夜明け");
  CHECK(exportFileName("AC/DC: \"live\"?") == "AC_DC_ _live__");
  CHECK(exportFileName(" demo... ") == "demo");
  CHECK(exportFileName("nul") == "_nul");
  CHECK(exportFileName("COM1.take") == "_COM1.take");
  CHECK(exportFileName("company") == "company");
  CHECK(exportFileName("") == "render");
  CHECK(exportFileName("...") == "render");
  std::string longName = "a";
  while (longName.size() < 300)
    longName += "ç";  // two bytes each: the limit falls inside one
  const std::string cut = exportFileName(longName);
  CHECK(cut.size() == 119);
  CHECK(cut.substr(cut.size() - 2) == "ç");
}

TEST_CASE("commands that change what is heard are locked by an export, the others are not",
          "[render][export][commands]") {
  test::EngineFixture rig;
  for (const char* name :
       {"plugin.scan", "plugin.setParam", "plugin.setProgram", "plugin.loadState",
        "plugin.showEditor", "device.audio.set", "device.midi.set", "transport.play",
        "transport.record", "transport.seek", "midi.send", "track.setInstrument", "fx.add",
        "audio.import"}) {
    INFO(name);
    REQUIRE(rig.registry.find(name) != nullptr);
    CHECK(rig.registry.find(name)->lockedByExport);
  }
  for (const char* name :
       {"render", "render.status", "render.cancel", "analyze", "transport.stop", "transport.status",
        "plugin.closeEditor", "plugin.screenshot", "plugin.slots", "plugin.saveState", "midi.panic",
        "comment.add", "comment.wait", "project.save", "project.overview", "help"}) {
    INFO(name);
    REQUIRE(rig.registry.find(name) != nullptr);
    CHECK_FALSE(rig.registry.find(name)->lockedByExport);
  }
}

TEST_CASE("help names the commands below a command", "[export][help]") {
  test::EngineFixture rig;
  const json spec = rig.run("help", {{"topic", "render"}});
  CHECK(spec["name"] == "render");
  CHECK(spec["params"]["properties"].contains("keepPrevious"));
  CHECK(spec["seeAlso"].contains("render.status"));
  CHECK(spec["seeAlso"].contains("render.cancel"));
  CHECK_THAT(rig.run("help", {{"topic", "render"}, {"format", "text"}})["text"].get<std::string>(),
             ContainsSubstring("see also:\n  render.cancel: "));
  CHECK_FALSE(rig.run("help", {{"topic", "analyze"}}).contains("seeAlso"));
}

TEST_CASE("render.status and render.cancel tell and stop an export", "[render][export][commands]") {
  test::EngineFixture rig;
  const json none = rig.run("render.status");
  CHECK(none["active"] == false);
  CHECK_FALSE(none.contains("percent"));
  CHECK(expectError([&] { rig.run("render.cancel"); }).code == errc::state);

  const std::string track = rig.run("track.add")["id"];
  rig.run("track.setInstrument", {{"track", track}, {"plugin", "builtin:synth"}});
  rig.run("clip.write", {{"track", track}, {"notes", "[C4 E4 G4]:w"}});
  const std::string file = files::toUtf8(rig.data.path() / "out.wav");

  // Seen from inside the export itself, where a client's call would arrive.
  json during;
  CommandContext listening(rig.session, rig.registry, &rig.engine);
  listening.setCaller({"agent", "mixer"});
  listening.setProgressSink([&](double, const std::string&) {
    if (during.is_null()) during = rig.run("render.status");
  });
  rig.registry.run(listening, "render", {{"file", file}, {"end", 4}, {"tailSec", 0}});
  CHECK(during["active"] == true);
  CHECK(during["percent"] == 0);
  CHECK(during["file"] == file);
  CHECK(during["by"] == "mixer");
  CHECK(during["byKind"] == "agent");
  CHECK_THAT(during["text"].get<std::string>(), ContainsSubstring("mixer"));

  const json done = rig.run("render.status");
  CHECK(done["active"] == false);
  CHECK(done["outcome"] == "done");
  CHECK(done["percent"] == 100);
  CHECK(done["durationSec"] == 2.0);

  // Cancelled from the outside, the command fails and says so.
  std::filesystem::remove(files::fromUtf8(file));
  listening.setProgressSink(
      [&](double, const std::string&) { CHECK(rig.run("render.cancel")["cancelling"] == true); });
  const CommandError error =
      expectError([&] { rig.registry.run(listening, "render", {{"file", file}, {"end", 4}}); });
  CHECK(error.code == errc::cancelled);
  CHECK(rig.run("render.status")["outcome"] == "cancelled");
  CHECK_FALSE(std::filesystem::exists(files::fromUtf8(file)));
}

TEST_CASE("render.status names an export that failed before it had a file",
          "[render][export][commands]") {
  test::EngineFixture rig;
  CommandContext composer(rig.session, rig.registry, &rig.engine);
  composer.setCaller({"agent", "composer"});
  CHECK(expectError([&] { rig.registry.run(composer, "render", json::object()); }).code ==
        errc::state);
  const json status = rig.run("render.status");
  CHECK(status["outcome"] == "failed");
  CHECK(status["file"] == "");
  CHECK(status["text"] == "An export by composer failed: The project has no clips to render");
}

TEST_CASE("render.cancel stops the caller's own export, or the one it names",
          "[render][export][commands]") {
  test::EngineFixture rig;
  const std::string track = rig.run("track.add")["id"];
  rig.run("track.setInstrument", {{"track", track}, {"plugin", "builtin:synth"}});
  rig.run("clip.write", {{"track", track}, {"notes", "[C4 E4 G4]:w"}});
  const auto fileNamed = [&](const char* name) { return files::toUtf8(rig.data.path() / name); };
  const auto runAs = [&](const CallerInfo& caller, const std::string& command, const json& params) {
    CommandContext context(rig.session, rig.registry, &rig.engine);
    context.setCaller(caller);
    return rig.registry.run(context, command, params);
  };
  const auto waiting = [&] {
    const json status = rig.run("render.status");
    return status.contains("waiting") ? status["waiting"] : json::array();
  };

  // Everything below happens while the mixer's export runs; two others wait for it.
  std::vector<std::thread> threads;
  std::vector<std::string> codes(2);
  bool looked = false;
  CommandContext running(rig.session, rig.registry, &rig.engine);
  running.setCaller({"agent", "mixer"});
  running.setProgressSink([&](double, const std::string&) {
    if (std::exchange(looked, true)) return;
    const auto queue = [&](std::size_t index, const CallerInfo& caller, const json& params) {
      threads.emplace_back([&, index, caller, params] {
        try {
          runAs(caller, "render", params);
        } catch (const CommandError& e) {
          codes[index] = e.code;
        }
      });
      for (int i = 0; i < 2000 && waiting().size() <= index; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    };
    queue(0, {"human", "Ana"}, {{"file", fileNamed("ana.wav")}});
    queue(1, {"agent", "composer"}, {{"file", fileNamed("composer.wav")}, {"ref", "take 2"}});
    const json status = rig.run("render.status");
    CHECK(status["id"] == 1);
    REQUIRE(status["waiting"].size() == 2);
    CHECK(status["waiting"][0]["id"] == 2);
    CHECK(status["waiting"][0]["by"] == "Ana");
    CHECK(status["waiting"][0]["message"] == "waiting for mixer's export to end");
    CHECK(status["waiting"][1]["ref"] == "take 2");
    CHECK_THAT(status["text"].get<std::string>(), ContainsSubstring("Export 2 by Ana is waiting"));

    CHECK(expectError([&] { rig.run("render.cancel", {{"id", 7}}); }).code == errc::state);
    CHECK(expectError([&] { rig.run("render.cancel", {{"ref", "take 1"}}); }).code == errc::state);
    const json own = runAs({"human", "Ana"}, "render.cancel", json::object());
    CHECK(own["id"] == 2);
    CHECK(own["by"] == "Ana");
    CHECK(rig.run("render.cancel", {{"ref", "take 2"}})["id"] == 3);
  });
  const json result = rig.registry.run(running, "render", {{"file", fileNamed("mix.wav")}, {"end", 1}});
  for (auto& thread : threads) thread.join();
  CHECK(result.contains("durationSec"));
  CHECK(codes == std::vector<std::string>{errc::cancelled, errc::cancelled});
  CHECK(filesIn(rig.data.path()).count("ana.wav") == 0);
  CHECK(expectError([&] { rig.run("render.cancel"); }).code == errc::state);
}

#if JUCE_WINDOWS
TEST_CASE("a knob held when an export starts lets go", "[plugins][export]") {
  test::EngineFixture rig;
  const std::string track = rig.run("track.add")["id"];
  const std::string slot =
      rig.run("track.setInstrument", {{"track", track}, {"plugin", "builtin:synth"}})["slot"];
  PluginHost& host = rig.host();
  host.showEditor(slot);
  REQUIRE(juce::TopLevelWindow::getNumTopLevelWindows() == 1);
  const auto window =
      static_cast<HWND>(juce::TopLevelWindow::getTopLevelWindow(0)->getWindowHandle());
  // What a plugin draws itself: a native window in ours, and one more in that.
  const HWND view = CreateWindowExW(0, L"STATIC", L"", WS_CHILD, 0, 0, 10, 10, window, nullptr, nullptr, nullptr);
  const HWND knob = CreateWindowExW(0, L"STATIC", L"", WS_CHILD, 0, 0, 5, 5, view, nullptr, nullptr, nullptr);
  REQUIRE(knob != nullptr);
  SetCapture(knob);
  REQUIRE(GetCapture() == knob);
  host.setEditorsEnabled(false);
  CHECK(GetCapture() == nullptr);

  // A drag elsewhere is not the editors' business.
  const HWND other = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 5, 5, nullptr, nullptr, nullptr, nullptr);
  SetCapture(other);
  host.setEditorsEnabled(false);
  CHECK(GetCapture() == other);
  ReleaseCapture();
  DestroyWindow(other);
  host.setEditorsEnabled(true);
}

TEST_CASE("plugin windows take no input during an export, however they came to be",
          "[plugins][export]") {
  test::EngineFixture rig;
  const std::string track = rig.run("track.add")["id"];
  const std::string a =
      rig.run("track.setInstrument", {{"track", track}, {"plugin", "builtin:synth"}})["slot"];
  const std::string b = rig.run("fx.add", {{"track", track}, {"plugin", "builtin:reverb"}})["slot"];
  PluginHost& host = rig.host();
  const auto disabledWindows = [] {
    std::vector<bool> disabled;
    for (int i = 0; i < juce::TopLevelWindow::getNumTopLevelWindows(); ++i)
      if (auto* window = juce::TopLevelWindow::getTopLevelWindow(i);
          window->getWindowHandle() != nullptr)
        disabled.push_back(IsWindowEnabled(static_cast<HWND>(window->getWindowHandle())) == FALSE);
    return disabled;
  };
  host.showEditor(a);
  CHECK(disabledWindows() == std::vector<bool>{false});
  host.setEditorsEnabled(false);
  CHECK(disabledWindows() == std::vector<bool>{true});
  host.showEditor(b);  // e.g. by plugin.screenshot
  CHECK(disabledWindows() == std::vector<bool>{true, true});
  host.closeEditor(a);
  host.setEditorsEnabled(true);
  CHECK(disabledWindows() == std::vector<bool>{false});
}
#endif
