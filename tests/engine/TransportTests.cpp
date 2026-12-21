#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "GraphTestSupport.h"
#include "core/commands/CoreCommands.h"
#include "engine/Engine.h"
#include "engine/io/DeviceHub.h"
#include "engine/io/Recorder.h"
#include "engine/io/Transport.h"

using namespace maxdaw;
using namespace maxdaw::graphtest;
using Catch::Approx;

namespace {

RecordedMidi recorded(const Timebase& timebase, std::int64_t sample, int status, int data1, int data2) {
  RecordedMidi event;
  event.beat = timebase.sampleToBeat(sample);
  event.data = {static_cast<std::uint8_t>(status), static_cast<std::uint8_t>(data1), static_cast<std::uint8_t>(data2)};
  return event;
}

// A transport without devices, driven block by block with a fake clock: what a human
// plays is pushed with the wall-clock time at which the timeline sample is heard.
struct RecordingRig {
  Session session;
  TestInstances instances;
  std::unique_ptr<Transport> transport;
  std::unique_ptr<PlayerDriver> driver;
  std::int64_t blocksRun = 0;
  std::int64_t origin = 0;  // timeline sample of the first processed block

  void start() {
    transport = std::make_unique<Transport>(session, &instances, nullptr);
    driver = std::make_unique<PlayerDriver>(transport->player(), 480);
  }

  void runTo(std::int64_t timelineSample) {
    const std::int64_t wanted = (timelineSample - origin) / 480 + 1;
    if (wanted > blocksRun) {
      driver->run(static_cast<int>(wanted - blocksRun));
      blocksRun = wanted;
    }
  }

  // The message is played at exactly `timelineSample`.
  void playAt(std::int64_t timelineSample, const juce::MidiMessage& message) {
    runTo(timelineSample);
    const std::int64_t inBlock = (timelineSample - origin) % 480;
    transport->player().pushLiveMidi(message, driver->seconds + static_cast<double>(inBlock) / kRate);
  }

  std::string addArmedTrack() {
    std::string id;
    session.transact("setup", [&](Project& project) {
      Track& track = addTrack(project);
      track.arm = true;
      track.instrument = makeSlot(project);
      instances.add<GateSynth>(track.instrument->id);
      id = track.id;
    });
    return id;
  }
};

juce::MidiMessage on(int pitch, int velocity = 100) {
  return juce::MidiMessage::noteOn(1, pitch, static_cast<juce::uint8>(velocity));
}
juce::MidiMessage off(int pitch) { return juce::MidiMessage::noteOff(1, pitch); }

}  // namespace

TEST_CASE("a recorded take becomes a clip snapped to bar lines", "[transport][record]") {
  Project project;  // 120 bpm, 4/4: 24000 samples per beat, bars of 96000
  const Timebase timebase(project, kRate);

  SECTION("notes, controllers and bend keep their place") {
    const std::vector<RecordedMidi> events = {
        recorded(timebase, 96000 + 24000, 0x90, 60, 100),   // bar 2, beat 2
        recorded(timebase, 96000 + 36000, 0xB0, 1, 64),
        recorded(timebase, 96000 + 48000, 0x80, 60, 0),
        recorded(timebase, 96000 + 48000, 0xE0, 0x00, 0x50),  // bend +2048
        recorded(timebase, 96000 + 60000, 0x90, 64, 0x7F),
        recorded(timebase, 96000 + 61200, 0x90, 64, 0),  // note-on with velocity 0 is a note-off
    };
    const auto clip = buildRecordedClip(events, timebase, timebase.sampleToBeat(300000));
    REQUIRE(clip.has_value());
    CHECK(clip->type == ClipType::Midi);
    CHECK(clip->start == 4.0);
    CHECK(clip->length == 4.0);
    REQUIRE(clip->notes.size() == 2);
    CHECK(clip->notes[0] == Note{1.0, 1.0, 60, 100});
    CHECK(clip->notes[1] == Note{2.5, 0.05, 64, 127});
    REQUIRE(clip->cc.size() == 1);
    CHECK(clip->cc[0] == CcEvent{1.5, 1, 64});
    REQUIRE(clip->bend.size() == 1);
    CHECK(clip->bend[0] == BendEvent{2.0, 2048});
  }
  SECTION("a note still held at stop ends there; a take across a bar line covers both bars") {
    const std::vector<RecordedMidi> events = {recorded(timebase, 72000, 0x90, 48, 90)};
    const auto clip = buildRecordedClip(events, timebase, timebase.sampleToBeat(96000 + 12000));
    REQUIRE(clip.has_value());
    CHECK(clip->start == 0.0);
    CHECK(clip->length == 8.0);
    REQUIRE(clip->notes.size() == 1);
    CHECK(clip->notes[0] == Note{3.0, 1.5, 48, 90});
  }
  SECTION("a pedal already down before the clip starts is carried to its start") {
    const std::vector<RecordedMidi> events = {
        recorded(timebase, 1000, 0xB0, 64, 127), recorded(timebase, 2000, 0xE0, 0x00, 0x60),  // during bar 1
        recorded(timebase, 96000, 0x90, 60, 100), recorded(timebase, 120000, 0x80, 60, 0),    // the first note is in bar 2
        recorded(timebase, 130000, 0xB0, 64, 0),
    };
    const auto clip = buildRecordedClip(events, timebase, timebase.sampleToBeat(200000));
    REQUIRE(clip.has_value());
    CHECK(clip->start == 4.0);
    REQUIRE(clip->cc.size() == 2);
    CHECK(clip->cc[0] == CcEvent{0.0, 64, 127});
    CHECK(clip->cc[1].value == 0);
    REQUIRE(clip->bend.size() == 1);
    CHECK(clip->bend[0] == BendEvent{0.0, 4096});
  }
  SECTION("nothing played, nothing recorded") {
    CHECK_FALSE(buildRecordedClip({}, timebase, 4.0).has_value());
    CHECK_FALSE(buildRecordedClip({recorded(timebase, 100, 0xB0, 1, 5), recorded(timebase, 200, 0x80, 60, 0)}, timebase, 4.0).has_value());
  }
  SECTION("bar lines follow the time signature and the tempo map") {
    project.timeSig = {{0, 4, 4}, {4, 3, 4}};
    project.tempo = {{0, 120}, {4, 60}};
    const Timebase mapped(project, kRate);
    // Beat 8 = 96000 + 4 * 48000; it lies in the second 3/4 bar (beats 7..10).
    const auto clip = buildRecordedClip({recorded(mapped, 96000 + 4 * 48000, 0x90, 60, 100), recorded(mapped, 96000 + 5 * 48000, 0x80, 60, 0)},
                                        mapped, mapped.sampleToBeat(96000 + 6 * 48000));
    REQUIRE(clip.has_value());
    CHECK(clip->start == 7.0);
    CHECK(clip->length == 3.0);
    CHECK(clip->notes[0] == Note{1.0, 1.0, 60, 100});
  }
}

TEST_CASE("transport.record commits one undo step with a clip per armed track", "[transport][record]") {
  RecordingRig rig;
  const std::string first = rig.addArmedTrack();
  const std::string second = rig.addArmedTrack();
  rig.session.transact("setup", [&](Project& project) { addTrack(project, "Not armed"); });
  rig.start();
  Transport& transport = *rig.transport;

  transport.recordFrom(0.0, 0);
  CHECK(transport.isRecording());
  CHECK(transport.isPlaying());

  rig.playAt(24000, on(60, 100));                                  // beat 1
  rig.playAt(30000, juce::MidiMessage::controllerEvent(1, 1, 90));  // beat 1.25
  rig.playAt(48000, off(60));                                      // beat 2
  rig.playAt(48123, on(67, 80));                                   // off the block grid: sample-accurate
  rig.playAt(60123, off(67));
  rig.playAt(108000, on(72, 127));  // beat 4.5, held until stop
  rig.runTo(120000 - 480);          // stop with the playhead at beat 5

  const std::size_t undoDepth = rig.session.undoLabels().size();
  const json result = transport.stopAndCommit();
  CHECK_FALSE(transport.isPlaying());
  CHECK_FALSE(transport.isRecording());
  CHECK(rig.session.undoLabels().size() == undoDepth + 1);
  REQUIRE(result["recorded"].size() == 2);
  CHECK(result["recorded"][0]["track"] == first);
  CHECK(result["recorded"][1]["track"] == second);
  CHECK(result["recorded"][0]["notes"] == 3);

  for (const auto& id : {first, second}) {
    INFO("track " << id);
    const Track& track = *rig.session.project().findTrack(id);
    REQUIRE(track.clips.size() == 1);
    const Clip& clip = track.clips[0];
    CHECK(clip.start == 0.0);
    CHECK(clip.length == 8.0);  // bars 1 and 2
    REQUIRE(clip.notes.size() == 3);
    CHECK(clip.notes[0] == Note{1.0, 1.0, 60, 100});
    CHECK(clip.notes[1].start == Approx(48123.0 / 24000.0).margin(1e-6));
    CHECK(clip.notes[1].length == Approx(0.5).margin(1e-6));
    CHECK(clip.notes[1].velocity == 80);
    CHECK(clip.notes[2].start == 4.5);
    CHECK(clip.notes[2].length == Approx(0.5).margin(1e-6));  // closed where recording stopped
    REQUIRE(clip.cc.size() == 1);
    CHECK(clip.cc[0] == CcEvent{1.25, 1, 90});
  }
  CHECK(rig.session.project().tracks[2].clips.empty());
  CHECK(rig.session.project().tracks[0].clips[0].id != rig.session.project().tracks[1].clips[0].id);

  // One undo removes the whole take.
  REQUIRE(rig.session.undo());
  CHECK(rig.session.project().tracks[0].clips.empty());
  CHECK(rig.session.project().tracks[1].clips.empty());

  // The take is playable: redo, play from the top, the instrument sounds at beat 1.
  // (The key held through the stop is still down, and still sounding live, until released.)
  REQUIRE(rig.session.redo());
  CHECK(rig.driver->out.left.back() == Approx(2.0f));
  transport.player().pushLiveMidi(off(72), rig.driver->seconds);
  rig.driver->run(1);
  CHECK(rig.driver->out.left.back() == 0.0f);
  transport.playFrom(0.0);
  rig.driver->out = {};
  rig.driver->run(60);
  CHECK(rig.driver->out.left[23999] == 0.0f);
  CHECK(rig.driver->out.left[24000] == Approx(2.0f * 100.0f / 127.0f));  // both tracks
  transport.stop();
}

TEST_CASE("recording details: count-in, latency, loop, nothing played", "[transport][record]") {
  RecordingRig rig;
  const std::string track = rig.addArmedTrack();

  SECTION("without an armed track there is nothing to record into") {
    rig.session.transact("disarm", [&](Project& project) { project.tracks[0].arm = false; });
    rig.start();
    const CommandError error = test::expectError([&] { rig.transport->recordFrom(0.0, 0); });
    CHECK(error.code == errc::state);
    CHECK_FALSE(rig.transport->isPlaying());
  }
  SECTION("stopping without having played a note changes nothing") {
    rig.start();
    const std::size_t undoDepth = rig.session.undoLabels().size();
    rig.transport->recordFrom(0.0, 0);
    rig.driver->run(50);
    CHECK(rig.transport->stopAndCommit()["recorded"].empty());
    CHECK(rig.session.undoLabels().size() == undoDepth);
    CHECK(rig.session.project().tracks[0].clips.empty());
  }
  SECTION("the count-in plays the bars before the start; what is played in it is not recorded") {
    rig.start();
    rig.transport->recordFrom(4.0, 1);
    CHECK(rig.transport->positionBeats() == Approx(0.0));
    rig.playAt(48000, on(50));  // during the count-in: heard, not kept
    rig.playAt(60000, off(50));
    rig.playAt(96000 - 1200, on(60));  // 25 ms early: a human anticipating the downbeat
    rig.playAt(96000 + 24000, off(60));
    rig.runTo(96000 + 48000);
    rig.transport->stop();
    const Track& recordedTrack = *rig.session.project().findTrack(track);
    REQUIRE(recordedTrack.clips.size() == 1);
    CHECK(recordedTrack.clips[0].start == 4.0);
    REQUIRE(recordedTrack.clips[0].notes.size() == 1);
    CHECK(recordedTrack.clips[0].notes[0] == Note{0.0, 1.0, 60, 100});
  }
  SECTION("a count-in before the start of the project runs through negative time") {
    rig.start();
    rig.transport->recordFrom(0.0, 1);
    CHECK(rig.transport->positionBeats() == Approx(-4.0));
    CHECK(rig.transport->status()["countIn"] == true);
    rig.origin = -96000;
    // The count-in click is audible although the metronome is off.
    rig.driver->run(10);
    rig.blocksRun = 10;
    float peak = 0;
    for (const float value : rig.driver->out.left) peak = std::max(peak, std::abs(value));
    CHECK(peak > 0.05f);
    rig.playAt(0, on(60));
    rig.playAt(24000, off(60));
    rig.runTo(30000);
    CHECK_FALSE(rig.transport->status().contains("countIn"));
    rig.transport->stop();
    const Track& recordedTrack = *rig.session.project().findTrack(track);
    REQUIRE(recordedTrack.clips.size() == 1);
    CHECK(recordedTrack.clips[0].start == 0.0);
    CHECK(recordedTrack.clips[0].notes[0] == Note{0.0, 1.0, 60, 100});
  }
  SECTION("recorded times are corrected for the output latency") {
    rig.start();
    rig.transport->player().setOutputLatency(960);
    rig.transport->recordFrom(0.0, 0);
    // The player hears beat 1 960 samples after the engine produced it, and plays then.
    rig.playAt(24000 + 960, on(60));
    rig.playAt(48000 + 960, off(60));
    rig.runTo(60000);
    rig.transport->stop();
    CHECK(rig.session.project().tracks[0].clips[0].notes[0] == Note{1.0, 1.0, 60, 100});
  }
  SECTION("the loop is ignored while recording") {
    rig.session.transact("loop", [&](Project& project) { project.loop = {0, 1, true}; });
    rig.start();
    rig.transport->recordFrom(0.0, 0);
    rig.playAt(36000, on(60));  // beat 1.5: past the loop end
    rig.playAt(48000, off(60));
    rig.runTo(60000);
    CHECK(rig.transport->positionBeats() > 2.0);
    rig.transport->stop();
    CHECK(rig.session.project().tracks[0].clips[0].notes[0] == Note{1.5, 0.5, 60, 100});
  }
}

TEST_CASE("the transport follows the project and reports its state", "[transport]") {
  RecordingRig rig;
  rig.session.transact("setup", [&](Project& project) {
    addSynthTrack(project, rig.instances, {{0, 1, 60, 127}});
  });
  rig.start();
  Transport& transport = *rig.transport;

  struct Counter : TransportService::Listener {
    int calls = 0;
    void transportChanged() override { ++calls; }
  } counter;
  transport.addListener(&counter);

  json status = transport.status();
  CHECK(status["playing"] == false);
  CHECK(status["beat"] == 0.0);
  CHECK(status["bar"] == 1);
  CHECK(status["tempo"] == 120.0);
  CHECK(status["loop"]["enabled"] == false);

  transport.playFrom(4.0);
  CHECK(counter.calls == 1);
  rig.driver->run(100);  // one second = 2 beats
  status = transport.status();
  CHECK(status["playing"] == true);
  CHECK(status["beat"] == Approx(6.0));
  CHECK(status["bar"] == 2);
  CHECK(status["seconds"] == Approx(3.0));

  // An edit while playing is heard without restarting: the note now sits at beat 7.
  rig.session.transact("move", [&](Project& project) { project.tracks[0].clips[0].notes[0].start = 7; });
  rig.driver->out = {};
  rig.driver->run(100);  // beats 6..8
  CHECK(rig.driver->out.left[23999] == 0.0f);
  CHECK(rig.driver->out.left[24000] == 1.0f);

  transport.setPositionBeats(1.0);
  CHECK(transport.positionBeats() == Approx(1.0));
  CHECK(counter.calls == 2);
  transport.stop();
  CHECK(counter.calls == 3);
  CHECK_FALSE(transport.isPlaying());
  CHECK(transport.positionBeats() == Approx(1.0));  // stop keeps the position

  // A marker-only change compiles nothing: the graph is the same object.
  const auto graph = transport.player().graph();
  rig.session.transact("marker", [&](Project& project) {
    project.markers.push_back({project.allocId(idPrefix::marker), 4, "Verse", 0, json::object()});
  });
  CHECK(transport.player().graph() == graph);
  rig.session.transact("fader", [&](Project& project) { project.tracks[0].volumeDb = -3; });
  CHECK(transport.player().graph() != graph);

  transport.removeListener(&counter);
  transport.playFrom(std::nullopt);
  CHECK(counter.calls == 3);
  transport.stop();
}

TEST_CASE("comment edits recompile nothing and reload no plugin", "[transport][comments]") {
  RecordingRig rig;
  rig.session.transact("setup", [&](Project& project) {
    addSynthTrack(project, rig.instances, {{0, 1, 60, 127}});
  });
  rig.start();
  Transport& transport = *rig.transport;
  const auto graph = transport.player().graph();
  REQUIRE(graph != nullptr);
  const int syncs = rig.instances.syncCalls;

  const std::string trackId = rig.session.project().tracks[0].id;
  const std::string clipId = rig.session.project().tracks[0].clips[0].id;
  rig.session.editComments([&](Project& project) {
    Comment comment;
    comment.id = project.allocId(idPrefix::comment);
    comment.anchor.track = trackId;
    comment.anchor.clip = clipId;
    comment.text = "mais legato aqui";
    project.comments.push_back(std::move(comment));
  });
  CHECK(transport.player().graph() == graph);
  rig.session.editComments([&](Project& project) { project.comments[0].status = commentStatus::done; });
  CHECK(transport.player().graph() == graph);
  // A comment edit inside a transaction that changes nothing audible either.
  rig.session.transact("note", [&](Project& project) { project.comments[0].text = "ok"; });
  CHECK(transport.player().graph() == graph);
  CHECK(rig.instances.syncCalls == syncs);

  // The control: a clip edit does recompile.
  rig.session.transact("move", [&](Project& project) { project.tracks[0].clips[0].notes[0].start = 2; });
  CHECK(transport.player().graph() != graph);
}

TEST_CASE("a loop edit recompiles even though it is transport-only", "[transport]") {
  RecordingRig rig;
  rig.session.transact("setup", [&](Project& project) {
    addSynthTrack(project, rig.instances, {{0, 1, 60, 127}});
  });
  rig.start();
  Transport& transport = *rig.transport;
  const auto graph = transport.player().graph();
  rig.session.transact("loop", [&](Project& project) {
    project.loop = {0, 4, true};
  });
  CHECK(transport.player().graph() != graph);
}

TEST_CASE("midi.send auditions a note on one track", "[transport]") {
  RecordingRig rig;
  std::shared_ptr<GateSynth> synth;
  std::string empty;
  rig.session.transact("setup", [&](Project& project) {
    synth = addSynthTrack(project, rig.instances, {});
    empty = addTrack(project, "Empty").id;
  });
  rig.start();
  rig.transport->sendNote("t1", 64, 127, 20.0);
  rig.driver->run(1);
  CHECK(rig.driver->out.left.back() == 1.0f);
  rig.driver->run(3);
  CHECK(rig.driver->out.left.back() == 0.0f);
  CHECK(synth->heldNotes() == 0);

  CHECK(test::expectError([&] { rig.transport->sendNote("t9", 60, 100, 100); }).code == errc::notFound);
  CHECK(test::expectError([&] { rig.transport->sendNote(empty, 60, 100, 100); }).code == errc::state);
}

TEST_CASE("transport and device commands work in an engine without an audio device", "[transport][device]") {
  // No JUCE message loop in this process: the device hub must not touch audio
  // hardware and the transport runs on its internal clock.
  test::TempDir data;
  _putenv_s("MAXDAW_DATA_DIR", data.utf8().c_str());
  Session session;
  Engine engine(session);
  CommandRegistry registry;
  registerCoreCommands(registry);
  engine.registerCommands(registry);
  CommandContext context(session, registry, &engine);
  const auto run = [&](const std::string& name, const json& params = json::object()) {
    return registry.run(context, name, params);
  };
  REQUIRE(engine.transport() != nullptr);

  run("track.add", {{"name", "Lead"}});
  CHECK(run("transport.status")["playing"] == false);
  CHECK(run("transport.seek", {{"bar", 3}})["beat"] == 8.0);
  CHECK(test::expectError([&] { run("transport.seek", {{"bar", 3}, {"beat", 1}}); }).code == errc::invalid);
  // At 110 bpm beat 4 is not a whole sample; the status still reads bar 2, beat 1.
  run("tempo.set", {{"bpm", 110}});
  const json barLine = run("transport.seek", {{"beat", 4}});
  CHECK(barLine["beat"] == 4.0);
  CHECK(barLine["bar"] == 2);
  CHECK(barLine["beatInBar"] == 1.0);
  run("tempo.set", {{"bpm", 120}});
  CHECK(test::expectError([&] { run("transport.record"); }).code == errc::state);

  const json metronome = run("metronome.set", {{"enabled", true}, {"countInBars", 2}});
  CHECK(metronome["enabled"] == true);
  CHECK(metronome["countInBars"] == 2);
  CHECK(metronome["volumeDb"] == -6.0);

  const json started = run("transport.play", {{"from", 0}});
  CHECK(started["playing"] == true);
  CHECK(started["audio"] == "internal");
  juce::Thread::sleep(300);
  const json playing = run("transport.status");
  CHECK(playing["beat"].get<double>() > 0.2);  // the internal clock advances in real time
  CHECK(playing["beat"].get<double>() < 2.0);
  const json stopped = run("transport.stop");
  CHECK(stopped["playing"] == false);
  CHECK_FALSE(stopped.contains("recorded"));
  const double beat = run("transport.status")["beat"].get<double>();
  juce::Thread::sleep(50);
  CHECK(run("transport.status")["beat"] == beat);

  // A take nobody played into: stop says so rather than staying silent about it.
  run("track.set", {{"id", run("track.list")["tracks"][0]["id"]}, {"arm", true}});
  CHECK(run("transport.record", {{"from", 0}, {"countInBars", 0}})["recording"] == true);
  const json take = run("transport.stop");
  CHECK(take["recorded"].empty());
  CHECK(take.contains("note"));

  CHECK(run("device.audio.status")["clock"] == "internal");
  CHECK(run("device.audio.list").contains("types"));
  CHECK(run("device.midi.list")["inputs"].is_array());
  // A keyboard that is not plugged in can be disabled ahead of time; it is listed with
  // the activity fields the device dialog's LED reads.
  CHECK(run("device.midi.set", {{"input", "MPK mini Plus"}, {"enabled", false}})["connected"] == false);
  json remembered;
  const json listed = run("device.midi.list");
  for (const auto& input : listed["inputs"])
    if (input["name"] == "MPK mini Plus") remembered = input;
  REQUIRE(remembered.is_object());
  CHECK(remembered["enabled"] == false);
  CHECK(remembered["connected"] == false);
  CHECK(remembered["active"] == false);
  CHECK(remembered["lastMessageMsAgo"].is_null());
  run("device.midi.set", {{"input", "MPK mini Plus"}, {"enabled", true}});
  const json relisted = run("device.midi.list");
  for (const auto& input : relisted["inputs"]) CHECK(input["name"] != "MPK mini Plus");
  CHECK(run("midi.panic")["panic"] == true);
  CHECK(test::expectError([&] { run("midi.send", {{"track", "t1"}, {"pitch", 60}}); }).code == errc::state);
  CHECK(test::expectError([&] { run("device.audio.set"); }).code == errc::invalid);
}

TEST_CASE("a tempo change while recording leaves what was played where it was played", "[transport][record]") {
  RecordingRig rig;
  const std::string track = rig.addArmedTrack();
  rig.start();
  rig.transport->recordFrom(0.0, 0);
  rig.playAt(48000, on(60));   // beat 2 at 120 bpm
  rig.playAt(72000, off(60));  // beat 3
  rig.runTo(80000);
  // An agent halves the tempo mid-take: the samples already played now map to other beats.
  rig.session.transact("tempo", [&](Project& project) { project.tempo = {{0, 60}}; });
  rig.driver->run(10);
  rig.transport->stop();
  const Track& recordedTrack = *rig.session.project().findTrack(track);
  REQUIRE(recordedTrack.clips.size() == 1);
  REQUIRE(recordedTrack.clips[0].notes.size() == 1);
  CHECK(recordedTrack.clips[0].start == 0.0);
  CHECK(recordedTrack.clips[0].notes[0] == Note{2.0, 1.0, 60, 100});
}

TEST_CASE("an instrument bypassed while it holds a note does not hang it", "[transport]") {
  RecordingRig rig;
  std::shared_ptr<GateSynth> synth;
  rig.session.transact("setup", [&](Project& project) { synth = addSynthTrack(project, rig.instances, {{0, 4, 60, 127}}); });
  rig.start();
  rig.transport->playFrom(0.0);
  rig.driver->run(50);  // half a second: beat 1, the note sounds
  CHECK(synth->heldNotes() == 1);
  rig.session.transact("bypass", [&](Project& project) { project.tracks[0].instrument->bypass = true; });
  rig.driver->run(200);  // past the note's end at beat 4: its note-off went nowhere
  CHECK(rig.driver->out.left.back() == 0.0f);
  rig.session.transact("enable", [&](Project& project) { project.tracks[0].instrument->bypass = false; });
  rig.transport->stop();
  rig.driver->run(100);
  CHECK(synth->heldNotes() == 0);
  CHECK(rig.driver->out.left.back() == 0.0f);

  // Enabled again while the sequence still holds a note: it is cut, never stuck.
  rig.transport->playFrom(0.0);
  rig.driver->run(10);
  CHECK(synth->heldNotes() == 1);
  rig.session.transact("bypass", [&](Project& project) { project.tracks[0].instrument->bypass = true; });
  rig.driver->run(10);
  rig.session.transact("enable", [&](Project& project) { project.tracks[0].instrument->bypass = false; });
  rig.driver->run(10);
  CHECK(synth->heldNotes() == 0);
  rig.driver->run(200);
  CHECK(synth->heldNotes() == 0);
  rig.transport->stop();
}

TEST_CASE("live input during a render is dropped, and nothing it released hangs", "[transport]") {
  RecordingRig rig;
  rig.addArmedTrack();
  rig.start();
  const auto synth = std::static_pointer_cast<GateSynth>(rig.instances.processors.begin()->second);
  const auto ccOnesAfter = [&](std::size_t from) {
    int count = 0;
    for (std::size_t i = from; i < synth->events.size(); ++i)
      if (synth->events[i].status == 0xB0 && synth->events[i].data1 == 1) ++count;
    return count;
  };

  SECTION("a key held into a render and released during it") {
    rig.transport->player().pushLiveMidi(on(60), rig.driver->seconds);
    rig.driver->run(2);
    REQUIRE(synth->heldNotes() == 1);
    rig.transport->beginOffline();
    double at = rig.driver->seconds;
    for (int i = 0; i < 600; ++i) {
      at += 0.005;
      rig.transport->player().pushLiveMidi(juce::MidiMessage::controllerEvent(1, 1, i % 128), at);
    }
    rig.transport->player().pushLiveMidi(off(60), at + 0.005);
    rig.driver->seconds += 5.0;
    rig.driver->run(10);
    rig.transport->endOffline();
    const std::size_t before = synth->events.size();
    rig.driver->run(5);
    CHECK(synth->heldNotes() == 0);
    CHECK(ccOnesAfter(before) == 0);  // no burst of what was played during the render
    CHECK(rig.driver->out.left.back() == 0.0f);
  }
  SECTION("more input than one block holds waits for the next block; releases are never dropped") {
    const double now = rig.driver->seconds;
    rig.transport->player().pushLiveMidi(on(64), now);
    for (int i = 0; i < 600; ++i)
      rig.transport->player().pushLiveMidi(juce::MidiMessage::controllerEvent(1, 1, i % 128), now);
    rig.transport->player().pushLiveMidi(off(64), now);
    const std::size_t before = synth->events.size();
    rig.driver->run(1);
    CHECK(ccOnesAfter(before) < 600);
    rig.driver->run(2);
    CHECK(ccOnesAfter(before) == 600);
    CHECK(synth->heldNotes() == 0);
  }
  SECTION("a note-on that waited too long is not played late; its release still arrives") {
    rig.transport->player().pushLiveMidi(on(60), rig.driver->seconds);
    rig.driver->run(1);
    REQUIRE(synth->heldNotes() == 1);
    // The processing thread stalled for a second while a key was released and pressed.
    rig.transport->player().pushLiveMidi(off(60), rig.driver->seconds - 1.0);
    rig.transport->player().pushLiveMidi(on(62), rig.driver->seconds - 0.9);
    rig.driver->run(1);
    CHECK(synth->heldNotes() == 0);
  }
}
