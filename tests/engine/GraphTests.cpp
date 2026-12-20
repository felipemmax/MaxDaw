#include <atomic>
#include <thread>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "GraphTestSupport.h"

using namespace maxdaw;
using namespace maxdaw::graphtest;
using Catch::Approx;

namespace {

constexpr double kSqrt2 = 1.4142135623730951;
// -6.0206 dB is a gain of exactly one half.
constexpr double kHalfDb = -6.020599913279624;

std::size_t at(std::int64_t sample) { return static_cast<std::size_t>(sample); }

}  // namespace

TEST_CASE("notes start and end on the exact sample across a tempo change", "[graph]") {
  Project project;
  project.tempo = {{0, 120}, {4, 60}};
  TestInstances instances;
  addSynthTrack(project, instances, {{0, 0.5, 60, 127}, {2, 0.5, 62, 127}, {4, 0.5, 64, 127}, {5, 1, 65, 127}});
  const auto graph = compile(project, &instances);

  // 120 bpm: 24000 samples per beat. From beat 4 (sample 96000) on, 60 bpm: 48000 per beat.
  CHECK(graph->timebase().beatToSample(4) == 96000);
  CHECK(graph->timebase().beatToSample(5) == 144000);
  CHECK(graph->timebase().sampleToBeat(144000) == Approx(5.0));

  // An odd block size: timing must not depend on where the block boundaries fall.
  const Stereo out = play(*graph, 0, 200000, 500);
  const std::int64_t expected[4][2] = {{0, 12000}, {48000, 60000}, {96000, 120000}, {144000, 192000}};
  for (const auto& note : expected) {
    INFO("note at sample " << note[0]);
    if (note[0] > 0) CHECK(out.left[at(note[0] - 1)] == 0.0f);
    CHECK(out.left[at(note[0])] == 1.0f);
    CHECK(out.right[at(note[1] - 1)] == 1.0f);
    CHECK(out.left[at(note[1])] == 0.0f);
  }
}

TEST_CASE("clips window their events: outside notes are dropped, long ones cut, overlaps merge", "[graph]") {
  Project project;
  TestInstances instances;
  auto synth = addSynthTrack(project, instances, {});
  Track& track = project.tracks.back();
  Clip& first = addMidiClip(project, track, 4, 2, {{0, 4, 60, 127}, {3, 1, 62, 127}});
  first.cc = {{0, 7, 100}, {1.5, 64, 127}, {5, 1, 1}};
  first.bend = {{1, 8191}};
  addMidiClip(project, track, 5, 4, {{0, 1, 72, 64}});
  const auto graph = compile(project, &instances);

  const Stereo out = play(*graph, 0, 250000);
  const float both = 1.0f + 64.0f / 127.0f;
  CHECK(out.left[at(95999)] == 0.0f);
  CHECK(out.left[at(96000)] == 1.0f);           // clip 1 starts at beat 4
  CHECK(out.left[at(119999)] == 1.0f);
  CHECK(out.left[at(120000)] == Approx(both));  // clip 2 overlaps from beat 5
  CHECK(out.left[at(143999)] == Approx(both));
  CHECK(out.left[at(144000)] == 0.0f);          // the 4-beat note is cut at the clip end, beat 6
  CHECK(out.left[at(200000)] == 0.0f);          // the note at clip beat 3 never plays
  CHECK(graph->contentEndSample() == 216000);

  // Events arrive in time order; at one sample, controllers come before note-ons.
  struct Expected {
    std::int64_t sample;
    int status, data1, data2;
  };
  const std::vector<Expected> expected = {{96000, 0xB0, 7, 100},  {96000, 0x90, 60, 127}, {120000, 0xE0, 0x7F, 0x7F},
                                          {120000, 0x90, 72, 64}, {132000, 0xB0, 64, 127}, {144000, 0x80, 60, 0},
                                          {144000, 0x80, 72, 0}};
  REQUIRE(synth->events.size() == expected.size());
  for (std::size_t i = 0; i < expected.size(); ++i) {
    INFO("event " << i);
    CHECK(synth->events[i].sample == expected[i].sample);
    CHECK(synth->events[i].status == expected[i].status);
    CHECK(synth->events[i].data1 == expected[i].data1);
    CHECK(synth->events[i].data2 == expected[i].data2);
  }
}

TEST_CASE("routing: buses, sends, mute and solo-in-place", "[graph]") {
  // a (level 1, fader 0.5) -> bus (FX halves) -> master;  b (level 1) -> master.
  Project project;
  TestInstances instances;
  addSynthTrack(project, instances, {{0, 8, 60, 127}});
  addSynthTrack(project, instances, {{0, 8, 60, 127}});
  Track& busTrack = addTrack(project, "Bus");
  busTrack.fx.push_back(makeSlot(project));
  auto halve = instances.add<GainFx>(busTrack.fx[0].id);
  *halve->gain = 0.25f;
  const std::string a = project.tracks[0].id, b = project.tracks[1].id, bus = project.tracks[2].id;
  project.tracks[0].output = bus;
  project.tracks[0].volumeDb = kHalfDb;

  const auto level = [&] {
    for (auto& entry : instances.processors) entry.second->reset();
    const auto graph = compile(project, &instances);
    const Stereo out = play(*graph, 0, 4096);
    CHECK(out.left[4000] == Approx(out.right[4000]));
    return out.left[4000];
  };

  CHECK(level() == Approx(0.25 + 1.0));

  SECTION("a bus is processed after the tracks that feed it, whatever the track order") {
    std::swap(project.tracks[0], project.tracks[2]);
    CHECK(level() == Approx(1.25));
  }
  SECTION("mute") {
    project.findTrack(b)->mute = true;
    CHECK(level() == Approx(0.25));
    project.findTrack(a)->mute = true;
    CHECK(level() == Approx(0.0));
  }
  SECTION("a bypassed effect is skipped") {
    project.findTrack(bus)->fx[0].bypass = true;
    CHECK(level() == Approx(0.5 + 1.0));
  }
  SECTION("solo keeps the buses a soloed track feeds") {
    project.findTrack(a)->solo = true;
    CHECK(level() == Approx(0.25));
  }
  SECTION("soloing a bus keeps the tracks routed into it") {
    project.findTrack(bus)->solo = true;
    CHECK(level() == Approx(0.25));
  }
  SECTION("solo silences everything else") {
    project.findTrack(b)->solo = true;
    CHECK(level() == Approx(1.0));
  }
  SECTION("post-fader send follows the fader") {
    project.findTrack(b)->sends.push_back({project.allocId(idPrefix::send), bus, kHalfDb, false, json::object()});
    CHECK(level() == Approx(0.25 + 1.0 + 0.25));
    project.findTrack(b)->volumeDb = kHalfDb;
    CHECK(level() == Approx(0.25 + 0.5 + 0.125));
  }
  SECTION("pre-fader send ignores the fader but not mute") {
    project.findTrack(b)->sends.push_back({project.allocId(idPrefix::send), bus, kHalfDb, true, json::object()});
    project.findTrack(b)->volumeDb = kHalfDb;
    CHECK(level() == Approx(0.25 + 0.5 + 0.25));
    project.findTrack(b)->mute = true;
    CHECK(level() == Approx(0.25));
  }
  SECTION("a soloed bus still receives sends from tracks that are not soloed") {
    project.findTrack(b)->sends.push_back({project.allocId(idPrefix::send), bus, kHalfDb, true, json::object()});
    project.findTrack(bus)->solo = true;
    CHECK(level() == Approx(0.25 + 0.25));  // b's own output is silent, its send is not
  }
  SECTION("master volume") {
    project.master.volumeDb = kHalfDb;
    CHECK(level() == Approx(0.625));
  }
  SECTION("master effects") {
    project.master.fx.push_back(makeSlot(project));
    *instances.add<GainFx>(project.master.fx[0].id)->gain = 1.0f;
    CHECK(level() == Approx(2.5));
  }
}

TEST_CASE("pan is constant power with unity at the centre", "[graph]") {
  Project project;
  TestInstances instances;
  addSynthTrack(project, instances, {{0, 8, 60, 127}});
  const auto levels = [&](double pan) {
    project.tracks[0].pan = pan;
    for (auto& entry : instances.processors) entry.second->reset();  // the last pass left its note held
    const auto graph = compile(project, &instances);
    const Stereo out = play(*graph, 0, 2048);
    return std::pair<double, double>(out.left[1000], out.right[1000]);
  };
  CHECK(levels(0).first == Approx(1.0));
  CHECK(levels(0).second == Approx(1.0));
  CHECK(levels(-1).first == Approx(kSqrt2));
  CHECK(levels(-1).second == Approx(0.0).margin(1e-6));
  CHECK(levels(1).first == Approx(0.0).margin(1e-6));
  CHECK(levels(1).second == Approx(kSqrt2));
  const auto half = levels(0.5);
  CHECK(half.first == Approx(kSqrt2 * std::cos(3.14159265358979 * 0.375)));
  CHECK(half.second == Approx(kSqrt2 * std::sin(3.14159265358979 * 0.375)));
  CHECK(half.first * half.first + half.second * half.second == Approx(2.0));
}

TEST_CASE("automation moves volume, pan, mute and plugin parameters", "[graph]") {
  Project project;
  TestInstances instances;
  addSynthTrack(project, instances, {{0, 16, 60, 127}});
  Track& track = project.tracks[0];

  SECTION("volume ramps in dB, exact at block boundaries and straight in between") {
    track.automation.push_back({project.allocId(idPrefix::automation), "volume", {{0, -20}, {2, 0}}, json::object()});
    const auto graph = compile(project, &instances);
    const Stereo out = play(*graph, 0, 60000);
    const auto ideal = [](std::int64_t sample) { return std::pow(10.0, (-20.0 + 20.0 * sample / 48000.0) / 20.0); };
    CHECK(out.left[0] == Approx(0.1).epsilon(1e-4));
    for (const std::int64_t sample : {512, 5120, 24064, 47104}) {
      INFO("sample " << sample);
      // The gain reaches the lane's value at the end of each block...
      CHECK(out.left[at(sample - 1)] == Approx(ideal(sample)).epsilon(2e-3));
      // ...and stays within a hair of the ideal curve inside it.
      CHECK(out.left[at(sample + 256)] == Approx(ideal(sample + 256)).epsilon(2e-3));
    }
    // The block holding the lane's last point (beat 2 = sample 48000) ramps straight
    // to it: off the bent ideal by less than 0.03 dB.
    CHECK(out.left[at(47616 + 256)] == Approx(ideal(47616 + 256)).epsilon(4e-3));
    CHECK(out.left[at(50000)] == Approx(1.0).epsilon(1e-5));  // the last value holds
  }
  SECTION("the lane replaces the fader") {
    track.volumeDb = -60;
    track.automation.push_back({project.allocId(idPrefix::automation), "volume", {{0, 0}}, json::object()});
    const auto graph = compile(project, &instances);
    CHECK(play(*graph, 0, 2048).left[1000] == Approx(1.0));
  }
  SECTION("pan") {
    track.automation.push_back({project.allocId(idPrefix::automation), "pan", {{0, -1}, {2, 1}}, json::object()});
    const auto graph = compile(project, &instances);
    const Stereo out = play(*graph, 0, 50000);
    CHECK(out.left[0] == Approx(kSqrt2).epsilon(1e-3));
    CHECK(out.right[0] == Approx(0.0).margin(2e-3));
    CHECK(out.left[at(24063)] == Approx(1.0).epsilon(5e-3));
    CHECK(out.right[at(24063)] == Approx(1.0).epsilon(5e-3));
    CHECK(out.right[at(49000)] == Approx(kSqrt2).epsilon(1e-4));
    CHECK(out.left[at(49000)] == Approx(0.0).margin(1e-4));
  }
  SECTION("mute") {
    track.automation.push_back(
        {project.allocId(idPrefix::automation), "mute", {{0, 0}, {1, 0}, {1, 1}, {3, 1}, {3, 0}}, json::object()});
    const auto graph = compile(project, &instances);
    const Stereo out = play(*graph, 0, 100000);
    CHECK(out.left[at(23000)] == 1.0f);
    CHECK(out.left[at(26000)] == 0.0f);   // muted from beat 1, within a block
    CHECK(out.left[at(71000)] == 0.0f);
    CHECK(out.left[at(74000)] == 1.0f);   // and back from beat 3
  }
  SECTION("plugin parameters, by name, id or index") {
    track.fx.push_back(makeSlot(project));
    auto fx = instances.add<GainFx>(track.fx[0].id);
    const std::string target = GENERATE(std::string("Gain"), std::string("gain"), std::string("0"));
    track.automation.push_back(
        {project.allocId(idPrefix::automation), track.fx[0].id + ":" + target, {{0, 0.5}, {2, 1.0}}, json::object()});
    const auto graph = compile(project, &instances);
    CHECK(graph->warnings().empty());
    const Stereo out = play(*graph, 0, 60000);
    CHECK(out.left[100] == Approx(1.0).epsilon(1e-2));
    CHECK(out.left[at(24000 + 256)] == Approx(1.5).epsilon(2e-2));
    CHECK(out.left[at(55000)] == Approx(2.0));
    CHECK(fx->gain->get() == Approx(1.0f));
  }
  SECTION("an unknown target is reported, not fatal") {
    track.automation.push_back({project.allocId(idPrefix::automation), "p99:cutoff", {{0, 0.5}}, json::object()});
    const auto graph = compile(project, &instances);
    REQUIRE(graph->warnings().size() == 1);
    CHECK(graph->warnings()[0].find("p99:cutoff") != std::string::npos);
    CHECK(play(*graph, 0, 2048).left[1000] == 1.0f);
  }
}

TEST_CASE("latency of a plugin is compensated so parallel paths stay aligned", "[graph]") {
  Project project;
  TestInstances instances;
  addSynthTrack(project, instances, {{1, 1, 60, 127}});
  addSynthTrack(project, instances, {{1, 1, 60, 127}});
  const std::int64_t noteOn = 24000;

  SECTION("two tracks into the master, one with a latent effect") {
    project.tracks[1].fx.push_back(makeSlot(project));
    instances.add<LatencyFx>(project.tracks[1].fx[0].id, 100);
    const auto graph = compile(project, &instances);
    CHECK(graph->latencySamples() == 100);
    CHECK(graph->trackLatency(0) == 0);
    CHECK(graph->trackLatency(1) == 100);
    const Stereo out = play(*graph, 0, 60000);
    // Both rectangles arrive together, 100 samples late; uncompensated, the first
    // track would already be heard at `noteOn`.
    CHECK(out.left[at(noteOn + 99)] == 0.0f);
    CHECK(out.left[at(noteOn + 100)] == 2.0f);
    CHECK(out.left[at(noteOn + 24000 + 99)] == 2.0f);
    CHECK(out.left[at(noteOn + 24000 + 100)] == 0.0f);
  }
  SECTION("a bypassed effect adds no latency") {
    project.tracks[1].fx.push_back(makeSlot(project));
    project.tracks[1].fx[0].bypass = true;
    instances.add<LatencyFx>(project.tracks[1].fx[0].id, 100);
    const auto graph = compile(project, &instances);
    CHECK(graph->latencySamples() == 0);
    CHECK(play(*graph, 0, 30000).left[at(noteOn)] == 2.0f);
  }
  SECTION("through a bus, a send and the master chain") {
    Track& bus = addTrack(project, "Bus");
    bus.fx.push_back(makeSlot(project));
    instances.add<LatencyFx>(bus.fx[0].id, 50);
    const std::string busId = bus.id;
    project.tracks[0].output = busId;                                                              // 50 late
    project.tracks[1].sends.push_back({project.allocId(idPrefix::send), busId, 0, true, json::object()});  // direct + 50 late
    project.master.fx.push_back(makeSlot(project));
    instances.add<LatencyFx>(project.master.fx[0].id, 7);
    const auto graph = compile(project, &instances);
    CHECK(graph->latencySamples() == 57);
    const Stereo out = play(*graph, 0, 60000);
    CHECK(out.left[at(noteOn + 56)] == 0.0f);
    CHECK(out.left[at(noteOn + 57)] == 3.0f);  // track 1 via bus + track 2 direct + track 2's send
    CHECK(out.left[at(noteOn + 24000 + 56)] == 3.0f);
    CHECK(out.left[at(noteOn + 24000 + 57)] == 0.0f);
  }
  SECTION("a bus's own instrument is aligned with its late input") {
    project.tracks[0].fx.push_back(makeSlot(project));
    instances.add<LatencyFx>(project.tracks[0].fx[0].id, 64);
    project.tracks[0].output = project.tracks[1].id;  // track 2 is the bus and also plays a note itself
    const auto graph = compile(project, &instances);
    CHECK(graph->latencySamples() == 64);
    const Stereo out = play(*graph, 0, 60000);
    CHECK(out.left[at(noteOn + 63)] == 0.0f);
    CHECK(out.left[at(noteOn + 64)] == 2.0f);
  }
}

TEST_CASE("audio clips play from disk with offset, gain, fades and sample-rate conversion", "[graph]") {
  test::TempDir dir;
  AudioFilePool pool;
  Project project;
  Track& track = addTrack(project, "Audio");
  Clip clip;
  clip.id = project.allocId(idPrefix::clip);
  clip.type = ClipType::Audio;
  clip.start = 1;   // sample 24000
  clip.length = 2;  // one second
  const double pi2 = 6.283185307179586;

  SECTION("same rate: the samples of the file, untouched") {
    clip.file = files::toUtf8(writeSineWav(dir.path() / "a48.wav", 48000, 1000, 1.0, 0.5f));
    track.clips.push_back(clip);
    const auto graph = compile(project, nullptr, &pool);
    CHECK(graph->warnings().empty());
    const Stereo out = play(*graph, 0, 80000);
    CHECK(out.left[at(23999)] == 0.0f);
    for (const std::int64_t i : {0, 1, 12, 5000, 47999}) {
      INFO("frame " << i);
      const auto expected = 0.5f * static_cast<float>(std::sin(pi2 * 1000.0 * static_cast<double>(i) / 48000.0));
      CHECK(out.left[at(24000 + i)] == Approx(expected).margin(1e-6));
      CHECK(out.right[at(24000 + i)] == Approx(expected).margin(1e-6));
    }
    CHECK(out.left[at(72000)] == 0.0f);  // the clip ends at beat 3
  }
  SECTION("44.1 kHz file in a 48 kHz graph keeps pitch, level and position") {
    clip.file = files::toUtf8(writeSineWav(dir.path() / "a44.wav", 44100, 1000, 1.0, 0.5f));
    track.clips.push_back(clip);
    const auto graph = compile(project, nullptr, &pool);
    const Stereo out = play(*graph, 0, 80000);
    double worst = 0;
    for (std::int64_t i = 200; i < 47800; ++i) {
      const double expected = 0.5 * std::sin(pi2 * 1000.0 * static_cast<double>(i) / 48000.0);
      worst = std::max(worst, std::abs(out.left[at(24000 + i)] - expected));
    }
    CHECK(worst < 1e-3);
    CHECK(out.left[at(23000)] == 0.0f);
    CHECK(out.left[at(72500)] == 0.0f);
  }
  SECTION("96 kHz file is band-limited on the way down") {
    clip.file = files::toUtf8(writeSineWav(dir.path() / "a96.wav", 96000, 1000, 1.0, 0.5f));
    track.clips.push_back(clip);
    const auto graph = compile(project, nullptr, &pool);
    const Stereo out = play(*graph, 0, 80000);
    double worst = 0;
    for (std::int64_t i = 200; i < 47800; ++i)
      worst = std::max(worst, std::abs(out.left[at(24000 + i)] - 0.5 * std::sin(pi2 * 1000.0 * static_cast<double>(i) / 48000.0)));
    CHECK(worst < 1e-3);
  }
  SECTION("offset, gain and fades") {
    clip.file = files::toUtf8(writeSineWav(dir.path() / "dc.wav", 48000, 0.25, 1.0, 1.0f));  // a slow quarter wave
    clip.offsetSec = 0.5;
    clip.gainDb = kHalfDb;
    clip.length = 1;  // 24000 samples
    clip.fadeIn = 0.25;
    clip.fadeOut = 0.5;
    track.clips.push_back(clip);
    const auto graph = compile(project, nullptr, &pool);
    const Stereo out = play(*graph, 0, 60000);
    const auto source = [&](std::int64_t i) { return std::sin(pi2 * 0.25 * (24000.0 + static_cast<double>(i)) / 48000.0); };
    CHECK(out.left[at(24000)] == Approx(0.0).margin(1e-6));                                  // fade-in starts at zero
    CHECK(out.left[at(24000 + 3000)] == Approx(0.5 * 0.5 * source(3000)).epsilon(1e-4));     // halfway up
    CHECK(out.left[at(24000 + 9000)] == Approx(0.5 * source(9000)).epsilon(1e-4));           // plateau
    CHECK(out.left[at(24000 + 18000)] == Approx(0.5 * 0.5 * source(18000)).epsilon(1e-4));   // halfway down
    CHECK(out.left[at(48000)] == 0.0f);
  }
  SECTION("realtime streaming gives the same audio as the offline read") {
    clip.file = files::toUtf8(writeSineWav(dir.path() / "rt.wav", 44100, 440, 1.0, 0.5f));
    track.clips.push_back(clip);
    const Stereo offline = play(*compile(project, nullptr, &pool), 0, 80000);
    AudioFilePool streaming;
    const auto graph = compile(project, nullptr, &streaming, {}, false);
    graph->prime(0);
    const Stereo realtime = play(*graph, 0, 80000);
    CHECK(realtime.left == offline.left);
  }
  SECTION("a missing file is a warning and silence") {
    clip.file = files::toUtf8(dir.path() / "nope.wav");
    track.clips.push_back(clip);
    const auto graph = compile(project, nullptr, &pool);
    REQUIRE(graph->warnings().size() == 1);
    CHECK(graph->warnings()[0].find("nope.wav") != std::string::npos);
    CHECK(play(*graph, 0, 30000).left[at(25000)] == 0.0f);
  }
  SECTION("a project-relative file resolves against the project directory") {
    std::filesystem::create_directories(dir.path() / "audio");
    writeSineWav(dir.path() / "audio" / "rel.wav", 48000, 1000, 1.0, 0.5f);
    clip.file = "audio/rel.wav";
    track.clips.push_back(clip);
    CHECK(compile(project, nullptr, &pool, dir.path())->warnings().empty());
    CHECK(compile(project, nullptr, &pool)->warnings().size() == 1);
  }
}

TEST_CASE("the player loops without hanging or retriggering notes", "[graph][player]") {
  Project project;
  project.loop = {0, 2, true};  // 48000 samples
  TestInstances instances;
  auto synth = addSynthTrack(project, instances, {{0.5, 3, 60, 127}});  // crosses the loop end
  project.tracks[0].clips[0].cc = {{0, 64, 127}};
  Player player;
  player.setGraph(compile(project, &instances, nullptr, {}, false));

  SECTION("wrap inside a block") {
    PlayerDriver driver(player, 441);  // 48000 is not a multiple: the wrap lands mid-block
    player.play(0.0);
    driver.run(300);  // 132300 samples: two wraps
    const Stereo& out = driver.out;
    CHECK(player.wrapCount() == 2);
    for (const std::int64_t loopStart : {0, 48000, 96000}) {
      INFO("loop pass starting at " << loopStart);
      CHECK(out.left[at(loopStart)] == 0.0f);           // released at the wrap, not hanging
      CHECK(out.left[at(loopStart + 11999)] == 0.0f);   // and not retriggered before its start
      CHECK(out.left[at(loopStart + 12000)] == 1.0f);
      if (loopStart > 0) CHECK(out.left[at(loopStart - 1)] == 1.0f);
    }
    CHECK(player.positionBeats() == Approx(132300.0 / 24000.0 - 4.0));

    player.stop();
    driver.run(2);
    CHECK(driver.out.left.back() == 0.0f);
    CHECK(synth->heldNotes() == 0);
    CHECK_FALSE(player.isPlaying());
    // The sustain pedal the sequence pressed is released with the notes.
    const auto& last = synth->events.back();
    CHECK((last.status == 0xB0 && last.data1 == 64 && last.data2 == 0));
  }
  SECTION("starting inside a note does not retrigger it, but chases controllers") {
    PlayerDriver driver(player, 480);
    player.play(1.0);
    driver.run(10);
    CHECK(driver.out.left[0] == 0.0f);
    CHECK(driver.out.left.back() == 0.0f);
    REQUIRE(!synth->events.empty());
    CHECK((synth->events[0].status == 0xB0 && synth->events[0].data1 == 64 && synth->events[0].data2 == 127));
    CHECK(synth->events[0].sample == 0);
    driver.run(100);  // through the wrap at beat 2 and on to the note at 0.5
    CHECK(driver.out.left.back() == 1.0f);
  }
  SECTION("seek while playing releases the notes") {
    PlayerDriver driver(player, 480);
    player.play(0.5);
    driver.run(10);
    CHECK(driver.out.left.back() == 1.0f);
    player.seek(0.0);
    driver.run(1);
    CHECK(driver.out.left.back() == 0.0f);
    CHECK(synth->heldNotes() == 0);
  }
  SECTION("with the loop off the transport runs past the loop end") {
    project.loop.enabled = false;
    player.setGraph(compile(project, &instances, nullptr, {}, false));
    PlayerDriver driver(player, 480);
    player.play(0.0);
    driver.run(110);
    CHECK(player.wrapCount() == 0);
    CHECK(player.positionBeats() == Approx(2.2));
  }
}

TEST_CASE("an edit during playback neither cuts held notes nor leaves removed ones hanging", "[graph][player]") {
  Project project;
  TestInstances instances;
  auto synth = addSynthTrack(project, instances, {{0, 8, 60, 127}});
  Player player;
  player.setGraph(compile(project, &instances, nullptr, {}, false));
  PlayerDriver driver(player, 480);
  player.play(0.0);
  driver.run(20);
  REQUIRE(driver.out.left.back() == 1.0f);
  const std::size_t eventsBefore = synth->events.size();

  SECTION("a fader move keeps the note sounding and ramps without a jump") {
    project.tracks[0].volumeDb = kHalfDb;
    player.setGraph(compile(project, &instances, nullptr, {}, false, player.graph().get()));
    driver.run(1);
    CHECK(synth->events.size() == eventsBefore);  // no note-off, no retrigger
    const std::size_t first = driver.out.left.size() - 480;
    CHECK(driver.out.left[first] == Approx(1.0).margin(2e-3));  // starts from the old gain
    CHECK(driver.out.left.back() == Approx(0.5).margin(2e-3));  // and arrives within the block
    driver.run(1);
    CHECK(driver.out.left.back() == Approx(0.5));
  }
  SECTION("a note that was deleted under the playhead is released") {
    project.tracks[0].clips[0].notes.clear();
    player.setGraph(compile(project, &instances, nullptr, {}, false, player.graph().get()));
    driver.run(1);
    CHECK(driver.out.left.back() == 0.0f);
    CHECK(synth->heldNotes() == 0);
  }
  SECTION("a tempo change keeps the beat position") {
    const double beat = player.positionBeats();
    project.tempo = {{0, 60}};
    player.setGraph(compile(project, &instances, nullptr, {}, false, player.graph().get()));
    driver.run(1);
    CHECK(player.positionBeats() == Approx(beat + 480.0 / 48000.0).margin(1e-3));
  }
}

TEST_CASE("unchanged tracks reuse their compiled events", "[graph]") {
  Project project;
  TestInstances instances;
  addSynthTrack(project, instances, {{0, 1, 60, 127}});
  addSynthTrack(project, instances, {{0, 1, 60, 127}});
  const auto first = compile(project, &instances);

  // Both tracks lose their note, but only the second is declared dirty: the first
  // must still play what `first` compiled, which shows it was not compiled again.
  project.tracks[0].clips[0].notes.clear();
  project.tracks[1].clips[0].notes.clear();
  GraphConfig config;
  config.sampleRate = kRate;
  config.maxBlockSize = kBlock;
  config.offline = true;
  const std::set<std::string> dirty = {project.tracks[1].id};
  PlaybackGraph::CompileInput input{project, {}, config, &instances, nullptr, first.get(), &dirty};
  const auto second = PlaybackGraph::compile(input);
  CHECK(play(*second, 0, 1024).left[500] == 1.0f);

  // A tempo change invalidates everything, declared dirty or not.
  project.tempo = {{0, 90}};
  PlaybackGraph::CompileInput retimed{project, {}, config, &instances, nullptr, second.get(), &dirty};
  for (auto& entry : instances.processors) entry.second->reset();
  CHECK(play(*PlaybackGraph::compile(retimed), 0, 1024).left[500] == 0.0f);
}

TEST_CASE("live MIDI reaches armed tracks, auditions reach their track, panic silences all", "[graph][player]") {
  Project project;
  TestInstances instances;
  auto armed = addSynthTrack(project, instances, {});
  auto other = addSynthTrack(project, instances, {});
  project.tracks[0].arm = true;
  Player player;
  player.setGraph(compile(project, &instances, nullptr, {}, false));
  PlayerDriver driver(player, 480);

  // Not playing: a human can still play the armed instrument.
  driver.run(1);
  player.pushLiveMidi(juce::MidiMessage::noteOn(1, 60, static_cast<juce::uint8>(127)), driver.seconds + 0.005);
  driver.run(1);
  CHECK(armed->heldNotes() == 1);
  CHECK(other->heldNotes() == 0);
  // Stamped halfway through the 10 ms before the block that plays it: it lands halfway into that block.
  REQUIRE(armed->events.size() == 1);
  CHECK(armed->events[0].sample == 480 + 240);

  player.audition(trackKey(project.tracks[1].id), 72, 100, 0.02);  // 960 samples
  driver.run(1);
  CHECK(other->heldNotes() == 1);
  driver.run(3);
  CHECK(other->heldNotes() == 0);
  REQUIRE(other->events.size() == 2);
  CHECK(other->events[1].sample - other->events[0].sample == 960);

  player.panic();
  driver.run(1);
  CHECK(armed->heldNotes() == 0);
  CHECK(driver.out.left.back() == 0.0f);
}

TEST_CASE("a track's midiChannel hint sets the channel its instrument is played on", "[graph][player]") {
  Project project;
  TestInstances instances;
  auto drums = addSynthTrack(project, instances, {{0, 1, 36, 100}});
  auto keys = addSynthTrack(project, instances, {{0, 1, 60, 100}});
  project.tracks[0].extra["midiChannel"] = 10;
  project.tracks[0].clips[0].cc = {{0, 7, 90}};
  project.tracks[0].arm = true;
  project.tracks[1].arm = true;
  Player player;
  player.setGraph(compile(project, &instances, nullptr, {}, false));
  PlayerDriver driver(player, 480);
  player.play(0.0);
  driver.run(60);  // past the note end at 24000
  player.stop();
  driver.run(1);

  REQUIRE(drums->events.size() == 3);
  CHECK(drums->events[0].status == 0xB9);  // controller, channel 10
  CHECK(drums->events[1].status == 0x99);
  CHECK(drums->events[2].status == 0x89);
  REQUIRE(keys->events.size() == 2);
  CHECK(keys->events[0].status == 0x90);  // no hint: channel 1
  CHECK(keys->events[1].status == 0x80);

  // Live input from a keyboard on channel 1 is re-channelled for the drum track only.
  player.pushLiveMidi(juce::MidiMessage::noteOn(1, 38, static_cast<juce::uint8>(90)), driver.seconds);
  driver.run(1);
  CHECK(drums->events.back().status == 0x99);
  CHECK(drums->events.back().data1 == 38);
  CHECK(keys->events.back().status == 0x90);
  CHECK(keys->events.back().data1 == 38);
}

TEST_CASE("note-offs an instrument misses while it is busy arrive with its next block", "[graph][player]") {
  Project project;
  TestInstances instances;
  auto synth = addSynthTrack(project, instances, {{0, 0.5, 60, 127}});  // ends at sample 12000
  Player player;
  player.setGraph(compile(project, &instances, nullptr, {}, false));
  PlayerDriver driver(player, 480);
  player.play(0.0);
  driver.run(20);
  REQUIRE(synth->heldNotes() == 1);

  // Another thread (a state change, say) holds the instrument while the note ends.
  std::atomic<bool> locked{false}, release{false};
  std::thread holder([&] {
    const juce::ScopedLock lock(synth->getCallbackLock());
    locked.store(true);
    while (!release.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  });
  while (!locked.load()) std::this_thread::yield();
  driver.run(10);  // samples 9600..14400: the note-off at 12000 falls in here
  CHECK(driver.out.left.back() == 0.0f);  // the busy instrument is silent, not stale
  release.store(true);
  holder.join();

  driver.run(1);
  CHECK(synth->heldNotes() == 0);
  REQUIRE_FALSE(synth->events.empty());
  CHECK(synth->events.back().status == 0x80);
  CHECK(driver.out.left.back() == 0.0f);
}

TEST_CASE("a plugin that changes its latency is noticed", "[graph]") {
  Project project;
  TestInstances instances;
  addSynthTrack(project, instances, {{0, 1, 60, 127}});
  project.tracks[0].fx.push_back(makeSlot(project));
  auto fx = instances.add<LatencyFx>(project.tracks[0].fx[0].id, 64);
  const auto graph = compile(project, &instances);
  CHECK(graph->latencySamples() == 64);
  CHECK_FALSE(graph->latencyChanged());
  fx->setLatencySamples(128);
  CHECK(graph->latencyChanged());
  CHECK(compile(project, &instances, nullptr, {}, true, graph.get())->latencySamples() == 128);
}

TEST_CASE("graphs are swapped under a running audio thread and released on the caller's thread", "[graph][player][stress]") {
  Project project;
  TestInstances instances;
  addSynthTrack(project, instances, {{0, 1, 60, 127}});
  addSynthTrack(project, instances, {{0.5, 1, 64, 100}});
  Player player;
  player.setGraph(compile(project, &instances, nullptr, {}, false));
  player.setAttached(true);
  player.play(0.0);

  std::atomic<bool> running{true};
  std::atomic<long long> blocks{0};
  std::atomic<bool> bad{false};
  std::thread audio([&] {
    std::vector<float> left(256), right(256);
    float* channels[2] = {left.data(), right.data()};
    double seconds = 0;
    while (running.load()) {
      player.process(channels, 2, 256, kRate, seconds);
      seconds += 256.0 / kRate;
      for (const float value : left)
        if (!(value >= 0.0f && value <= 4.0f)) bad.store(true);
      blocks.fetch_add(1);
    }
  });

  std::vector<std::weak_ptr<const PlaybackGraph>> published;
  for (int i = 0; i < 1500; ++i) {
    // The kind of edit a piano-roll drag makes, one compile per mouse move.
    project.tracks[static_cast<std::size_t>(i % 2)].clips[0].notes[0].start = (i % 16) * 0.125;
    project.tracks[0].volumeDb = -(i % 12);
    auto graph = compile(project, &instances, nullptr, {}, false, player.graph().get());
    published.push_back(graph);
    player.setGraph(std::move(graph));
    if (i % 50 == 0) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  // Give the audio thread time to pick up the last graph and hand the others back.
  for (int i = 0; i < 200; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    player.collectGarbage();
  }
  running.store(false);
  audio.join();
  player.setAttached(false);
  player.collectGarbage();

  CHECK_FALSE(bad.load());
  CHECK(blocks.load() > 100);
  int alive = 0;
  for (const auto& graph : published) alive += graph.expired() ? 0 : 1;
  CHECK(alive == 1);  // only the current graph is left
  CHECK(player.graph() == published.back().lock());
}
