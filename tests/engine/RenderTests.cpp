#include <algorithm>
#include <chrono>
#include <utility>
#include <vector>

#include <catch2/catch_approx.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "GraphTestSupport.h"
#include "core/commands/CoreCommands.h"
#include "engine/Engine.h"
#include "engine/io/Transport.h"
#include "engine/render/Renderer.h"

using namespace maxdaw;
using namespace maxdaw::graphtest;
using Catch::Approx;

namespace {

struct RenderRig {
  test::TempDir dir;
  Session session;
  TestInstances instances;
  std::unique_ptr<Transport> transport;
  std::unique_ptr<Renderer> renderer;

  // `withTransport` false: the renderer works alone, as in an engine without realtime.
  void start(bool withTransport = true) {
    if (withTransport) transport = std::make_unique<Transport>(session, &instances, nullptr);
    renderer = std::make_unique<Renderer>(session, &instances, transport.get());
  }

  std::string file(const std::string& name) const { return files::toUtf8(dir.path() / name); }
  // Ids come from the project's one counter, so they are not t1, t2, t3.
  std::string track(int index) const { return session.project().tracks.at(static_cast<std::size_t>(index)).id; }

  juce::AudioBuffer<float> read(const std::string& path, double* rate = nullptr) const {
    double sampleRate = 0;
    auto audio = readAudioFile(files::fromUtf8(path), sampleRate);
    if (rate != nullptr) *rate = sampleRate;
    return audio;
  }
};

// Two synth tracks (the second through an echo) and a 44.1 kHz audio clip.
void buildSong(RenderRig& rig) {
  writeSineWav(rig.dir.path() / "tone.wav", 44100, 440, 0.5, 0.25f);
  rig.session.transact("setup", [&](Project& project) {
    addSynthTrack(project, rig.instances, {{0, 1, 60, 64}, {2, 1, 64, 32}}, 4);
    addSynthTrack(project, rig.instances, {{1, 0.5, 67, 50}}, 4);
    project.tracks[1].volumeDb = -6;
    project.tracks[1].pan = -0.5;
    project.tracks[1].fx.push_back(makeSlot(project));
    rig.instances.add<EchoFx>(project.tracks[1].fx[0].id);
    Track& audio = addTrack(project, "Audio");
    Clip clip;
    clip.id = project.allocId(idPrefix::clip);
    clip.type = ClipType::Audio;
    clip.start = 0.5;
    clip.length = 1;
    clip.file = files::toUtf8(rig.dir.path() / "tone.wav");
    audio.clips.push_back(clip);
  });
}

}  // namespace

TEST_CASE("rendering the same project twice gives bit-identical files", "[render]") {
  RenderRig rig;
  buildSong(rig);
  rig.start();
  const json first = rig.renderer->render({{"file", rig.file("a.wav")}, {"tracks", {"*"}}});
  const json second = rig.renderer->render({{"file", rig.file("b.wav")}, {"tracks", {"*"}}});

  const auto a = files::readBytes(rig.dir.path() / "a.wav");
  const auto b = files::readBytes(rig.dir.path() / "b.wav");
  CHECK(a.size() > 100000);
  CHECK((a == b));
  for (const std::string& stem : {rig.track(0), rig.track(1), rig.track(2)}) {
    INFO("stem " << stem);
    const auto stemA = files::readBytes(rig.dir.path() / ("a." + stem + ".wav"));
    CHECK(stemA.size() > 1000);
    CHECK((stemA == files::readBytes(rig.dir.path() / ("b." + stem + ".wav"))));
  }
  CHECK(first["lufs"] == second["lufs"]);
  CHECK(first["peakDb"] == second["peakDb"]);
  CHECK(first["perTrack"] == second["perTrack"]);

  // Playing in realtime in between does not change the next render either.
  rig.transport->playFrom(0.0);
  PlayerDriver driver(rig.transport->player(), 441);
  driver.run(77);
  rig.renderer->render({{"file", rig.file("c.wav")}});
  CHECK((a == files::readBytes(rig.dir.path() / "c.wav")));
}

TEST_CASE("render covers start to the end of the last clip plus a tail, and reports what it measured", "[render]") {
  RenderRig rig;
  buildSong(rig);
  rig.start();

  SECTION("default range and automatic tail") {
    const json result = rig.renderer->render({{"file", rig.file("mix.wav")}});
    CHECK(result["file"] == rig.file("mix.wav"));
    CHECK(result["format"] == "wav");
    CHECK(result["sampleRate"] == 48000.0);
    CHECK(result["bitDepth"] == 24);
    CHECK(result["startBeat"] == 0.0);
    CHECK(result["endBeat"] == 4.0);  // clips are 4 beats long = 2 s
    // Nothing rings after beat 4 (the echo of the note at beat 1 has long died away),
    // so only the short run of silence that ended the tail is kept.
    CHECK(result["tailSec"].get<double>() <= 0.06);
    CHECK(result["durationSec"].get<double>() == Approx(2.0 + result["tailSec"].get<double>()).margin(1e-3));
    CHECK(result["clipping"] == false);
    CHECK(result["silent"] == false);
    CHECK(result["peakDb"].get<double>() < 0.0);
    CHECK(result["peakDb"].get<double>() > -12.0);
    CHECK(result["truePeakDb"].get<double>() >= result["peakDb"].get<double>());
    CHECK(result["lufs"].get<double>() > -40.0);
    CHECK(result["rmsDb"].get<double>() < result["peakDb"].get<double>());
    for (const std::string& id : {rig.track(0), rig.track(1), rig.track(2)}) {
      INFO("track " << id);
      REQUIRE(result["perTrack"].contains(id));
      CHECK(result["perTrack"][id]["silent"] == false);
    }
    CHECK(result["perTrack"][rig.track(0)]["peakDb"] == Approx(-6.0).margin(0.06));   // velocity 64 of 127
    CHECK(result["perTrack"][rig.track(2)]["peakDb"] == Approx(-12.0).margin(0.15));  // the 0.25 sine

    double rate = 0;
    const auto audio = rig.read(rig.file("mix.wav"), &rate);
    CHECK(rate == 48000.0);
    CHECK(audio.getNumChannels() == 2);
    CHECK(audio.getNumSamples() == static_cast<int>(std::lround(result["durationSec"].get<double>() * 48000.0)));
    // 24-bit: the first sample of the first note is there, at its level.
    CHECK(audio.getSample(0, 0) == Approx(64.0 / 127.0).margin(1e-6));
  }
  SECTION("the tail lasts as long as the effects ring") {
    // Echo on the track whose note ends right at the range end.
    const json result = rig.renderer->render({{"file", rig.file("tail.wav")}, {"end", 1.5}});
    // The echo halves every 50 ms: about 0.45 s to fall below -60 dBFS, where the
    // automatic tail stops (and fades the last 50 ms out).
    CHECK(result["tailSec"].get<double>() > 0.3);
    CHECK(result["tailSec"].get<double>() < 0.8);
    CHECK_FALSE(result.contains("tailTruncated"));
    const auto audio = rig.read(rig.file("tail.wav"));
    CHECK(audio.getMagnitude(0, 36000 + 2400, 2400) > 0.01f);  // still ringing after the end
    CHECK(audio.getMagnitude(0, audio.getNumSamples() - 1000, 1000) < 1e-3f);  // below -60 dBFS
    CHECK(audio.getMagnitude(0, audio.getNumSamples() - 10, 10) < 1e-5f);      // faded, no click
  }
  SECTION("a fixed tail, a sub-range") {
    const json result = rig.renderer->render({{"file", rig.file("part.wav")}, {"start", 2}, {"end", 3}, {"tailSec", 0.25}});
    CHECK(result["durationSec"] == 0.75);
    CHECK(result["tailSec"] == 0.25);
    const auto audio = rig.read(rig.file("part.wav"));
    CHECK(audio.getNumSamples() == 36000);
    CHECK(audio.getSample(0, 0) == Approx(32.0 / 127.0).margin(1e-6));  // the note at beat 2 starts the file
    CHECK(audio.getSample(0, 23999) == Approx(32.0 / 127.0).margin(1e-3));
    CHECK(std::abs(audio.getSample(0, 24100)) < 1e-3f);  // released at the range end
  }
  SECTION("stems are post-fader and line up with the mix") {
    const std::string t1 = rig.track(0), t2 = rig.track(1), t3 = rig.track(2);
    const json result = rig.renderer->render({{"file", rig.file("s.wav")}, {"tracks", {t1, t2}}, {"tailSec", 0}});
    REQUIRE(result["stems"].size() == 2);
    CHECK(result["stems"][t2] == rig.file("s." + t2 + ".wav"));
    const auto mix = rig.read(rig.file("s.wav"));
    const auto one = rig.read(rig.file("s." + t1 + ".wav"));
    const auto two = rig.read(rig.file("s." + t2 + ".wav"));
    const auto three = rig.renderer->analyze({{"track", t3}, {"tailSec", 0}});
    REQUIRE(one.getNumSamples() == mix.getNumSamples());
    REQUIRE(two.getNumSamples() == mix.getNumSamples());
    // t2: velocity 50, fader -6 dB, panned half left.
    const double gain = 50.0 / 127.0 * std::pow(10.0, -6.0 / 20.0) * 1.4142135623730951;
    CHECK(two.getSample(0, 24000 + 100) == Approx(gain * std::cos(3.14159265358979 * 0.125)).epsilon(1e-3));
    CHECK(two.getSample(1, 24000 + 100) == Approx(gain * std::sin(3.14159265358979 * 0.125)).epsilon(1e-3));
    // Where the audio track is silent the mix is the sum of the two stems.
    for (const int sample : {100, 60000, 70000})
      CHECK(mix.getSample(0, sample) == Approx(one.getSample(0, sample) + two.getSample(0, sample)).margin(1e-5));
    CHECK(three["peakDb"] == Approx(-12.0).margin(0.15));
    CHECK(three["track"] == t3);
  }
  SECTION("normalize scales the mix to the target peak") {
    const std::string first = rig.track(0);
    const json result = rig.renderer->render({{"file", rig.file("n.wav")},
                                              {"normalize", true},
                                              {"normalizePeakDb", -3.0},
                                              {"bitDepth", 32},
                                              {"tracks", {first}}});
    CHECK(result["peakDb"] == -3.0);
    REQUIRE(result.contains("normalizeGainDb"));
    const double gainDb = result["normalizeGainDb"].get<double>();
    const auto audio = rig.read(rig.file("n.wav"));
    CHECK(audio.getMagnitude(0, audio.getNumSamples()) == Approx(std::pow(10.0, -3.0 / 20.0)).epsilon(1e-4));
    // The stem and the per-track level got the same gain as the mix.
    const auto stem = rig.read(rig.file("n." + first + ".wav"));
    const double stemPeakDb = 20.0 * std::log10(stem.getMagnitude(0, stem.getNumSamples()));
    CHECK(stemPeakDb == Approx(20.0 * std::log10(64.0 / 127.0) + gainDb).margin(0.06));
    CHECK(result["perTrack"][first]["peakDb"].get<double>() == Approx(stemPeakDb).margin(0.06));
  }
  SECTION("flac, 16 bit, another sample rate") {
    const json result = rig.renderer->render({{"file", rig.file("out.flac")}, {"bitDepth", 16}, {"sampleRate", 44100}});
    CHECK(result["format"] == "flac");
    CHECK(result["sampleRate"] == 44100.0);
    double rate = 0;
    const auto audio = rig.read(rig.file("out.flac"), &rate);
    CHECK(rate == 44100.0);
    CHECK(audio.getSample(0, 10) == Approx(64.0 / 127.0).margin(1e-4));
    // The note at beat 2 = 1 s starts on the same musical time at the other rate. The
    // echo of the second track still rings there (a slowly stepping DC), so look at the
    // step the note makes rather than at absolute values.
    const auto step = [&](int sample) { return audio.getSample(0, sample) - audio.getSample(0, sample - 1); };
    CHECK(std::abs(step(44099)) < 1e-4f);
    CHECK(step(44100) == Approx(32.0 / 127.0).margin(1e-4));
  }
  SECTION("analyze: false returns the basics only") {
    const json result = rig.renderer->render({{"file", rig.file("q.wav")}, {"analyze", false}});
    CHECK(result.contains("peakDb"));
    CHECK(result.contains("durationSec"));
    CHECK(result.contains("perTrack"));
    CHECK_FALSE(result.contains("lufs"));
  }
  SECTION("pictures of the mix") {
    const json result = rig.renderer->render(
        {{"file", rig.file("p.wav")}, {"spectrogram", rig.file("spec.png")}, {"waveform", rig.file("wave.png")}});
    CHECK(result["spectrogram"] == rig.file("spec.png"));
    CHECK(std::filesystem::file_size(rig.dir.path() / "spec.png") > 2000);
    CHECK(std::filesystem::file_size(rig.dir.path() / "wave.png") > 2000);
  }
  SECTION("bad requests") {
    CHECK(test::expectError([&] { rig.renderer->render({{"file", rig.file("x.wav")}, {"start", 8}}); }).code == errc::state);
    CHECK(test::expectError([&] { rig.renderer->render({{"file", rig.file("x.wav")}, {"tracks", {"t9"}}}); }).code ==
          errc::notFound);
    CHECK(test::expectError([&] { rig.renderer->render({{"file", rig.file("x.flac")}, {"bitDepth", 32}}); }).code ==
          errc::invalid);
    CHECK(test::expectError([&] { rig.renderer->render({{"file", rig.file("x.wav")}, {"format", "mp3"}}); }).code ==
          errc::invalid);
    CHECK(test::expectError([&] { rig.renderer->analyze(json::object()); }).code == errc::invalid);
    CHECK(test::expectError([&] { rig.renderer->analyze({{"file", rig.file("missing.wav")}}); }).code == errc::notFound);
    CHECK_FALSE(std::filesystem::exists(rig.dir.path() / "x.wav"));
  }
}

TEST_CASE("render warns about an instrument that stays silent and about notes outside its patch", "[render]") {
  RenderRig rig;
  rig.session.transact("setup", [&](Project& project) {
    Track& strings = addTrack(project, "Strings");
    strings.instrument = makeSlot(project, "vst3:Empty Library");
    rig.instances.add<RangedSynth>(strings.instrument->id, 1, 0);  // nothing loaded
    addMidiClip(project, project.tracks.back(), 0, 4, {{0, 1, 60, 100}, {2, 1, 62, 100}});
    Track& violins = addTrack(project, "Violins");
    violins.instrument = makeSlot(project, "vst3:Violins");
    rig.instances.add<RangedSynth>(violins.instrument->id, 55, 100);  // G3 and up
    addMidiClip(project, project.tracks.back(), 0, 4, {{0, 1, 48, 100}, {1, 1, 67, 100}, {2, 1, 50, 100}});
  });
  rig.start();
  const std::string strings = rig.track(0), violins = rig.track(1);
  const json result = rig.renderer->render({{"file", rig.file("w.wav")}});

  CHECK(result["perTrack"][strings]["silent"] == true);
  CHECK(result["perTrack"][strings]["notes"] == 2);
  CHECK(result["perTrack"][violins]["notes"] == 3);
  CHECK(result["perTrack"][violins]["silentNotes"] == 2);
  // Only the G4 sounded: half a second at velocity 100.
  CHECK(result["perTrack"][violins]["activeSec"].get<double>() == Approx(0.5).margin(0.02));
  CHECK(result["perTrack"][violins]["activeRmsDb"].get<double>() == Approx(-2.1).margin(0.2));
  CHECK(result["perTrack"][violins]["rmsDb"].get<double>() < -5.0);  // averaged over the whole render

  REQUIRE(result.contains("warnings"));
  std::string warnings;
  for (const auto& warning : result["warnings"]) warnings += warning.get<std::string>() + "\n";
  CHECK_THAT(warnings, Catch::Matchers::ContainsSubstring(strings + " \"Strings\" (Empty Library) rendered silent although 2 notes"));
  CHECK_THAT(warnings, Catch::Matchers::ContainsSubstring("2 of 3 notes played alone made no sound (pitches C3-D3, first at bar 1"));
  CHECK(result.value("tailTruncated", false) == false);

  SECTION("analyze --track reports the same about one track") {
    const json one = rig.renderer->analyze({{"track", violins}});
    CHECK(one["notes"] == 3);
    CHECK(one["silentNotes"] == 2);
    CHECK(one["activeSec"].get<double>() == Approx(0.5).margin(0.02));
    REQUIRE(one.contains("warnings"));
  }
}

TEST_CASE("an automatic tail that never goes quiet is cut, naming the tracks still sounding", "[render]") {
  RenderRig rig;
  rig.session.transact("setup", [&](Project& project) {
    addSynthTrack(project, rig.instances, {{0, 1, 60, 64}}, 4);
    project.tracks[0].fx.push_back(makeSlot(project));
    rig.instances.add<HumFx>(project.tracks[0].fx[0].id);
    addSynthTrack(project, rig.instances, {{0, 1, 60, 64}}, 4);
  });
  rig.start();
  const std::string humming = rig.track(0), quiet = rig.track(1);
  const json result = rig.renderer->render({{"file", rig.file("hum.wav")}, {"analyze", false}});
  CHECK(result["tailTruncated"] == true);
  CHECK(result["tailSec"].get<double>() == Approx(30.0).margin(0.1));
  CHECK(result["perTrack"][humming]["soundingAtEnd"] == true);
  CHECK(result["perTrack"][humming]["tailSec"].get<double>() > 29.0);
  CHECK_FALSE(result["perTrack"][quiet].contains("soundingAtEnd"));
  CHECK_FALSE(result["perTrack"][quiet].contains("tailSec"));
  REQUIRE(result.contains("warnings"));
  std::string warnings;
  for (const auto& warning : result["warnings"]) warnings += warning.get<std::string>() + "\n";
  CHECK_THAT(warnings, Catch::Matchers::ContainsSubstring("The tail was cut at 30 s while " + humming + " still sounded"));
  CHECK_THAT(warnings, !Catch::Matchers::ContainsSubstring(quiet + " still"));

  // A fixed tail is what was asked for: nothing is reported as cut.
  const json fixed = rig.renderer->render({{"file", rig.file("hum2.wav")}, {"tailSec", 1}, {"analyze", false}});
  CHECK_FALSE(fixed.contains("tailTruncated"));
}

TEST_CASE("an empty project cannot be rendered", "[render]") {
  RenderRig rig;
  rig.start(false);
  const CommandError error = test::expectError([&] { rig.renderer->render({{"file", rig.file("x.wav")}}); });
  CHECK(error.code == errc::state);
}

TEST_CASE("render removes plugin latency: the file starts where the range starts", "[render]") {
  RenderRig rig;
  rig.session.transact("setup", [&](Project& project) {
    addSynthTrack(project, rig.instances, {{1, 1, 60, 127}}, 4);
    addSynthTrack(project, rig.instances, {{1, 1, 60, 127}}, 4);
    project.tracks[1].fx.push_back(makeSlot(project));
    rig.instances.add<LatencyFx>(project.tracks[1].fx[0].id, 300);
  });
  rig.start(GENERATE(true, false));
  const json result = rig.renderer->render({{"file", rig.file("l.wav")}, {"tracks", {"*"}}, {"tailSec", 0}, {"bitDepth", 32}});
  CHECK(result["latencyCompensatedSamples"] == 300);
  CHECK(result["durationSec"] == 2.0);
  for (const std::string& name : {std::string("l.wav"), "l." + rig.track(0) + ".wav", "l." + rig.track(1) + ".wav"}) {
    INFO(name);
    const auto audio = rig.read(rig.file(name));
    const float level = name == "l.wav" ? 2.0f : 1.0f;
    REQUIRE(audio.getNumSamples() == 96000);
    CHECK(audio.getSample(0, 23999) == 0.0f);
    CHECK(audio.getSample(0, 24000) == level);
    CHECK(audio.getSample(0, 47999) == level);
    CHECK(audio.getSample(0, 48000) == 0.0f);
  }
}

TEST_CASE("render takes the processors offline and hands them back to realtime", "[render]") {
  RenderRig rig;
  std::shared_ptr<GateSynth> synth;
  rig.session.transact("setup", [&](Project& project) { synth = addSynthTrack(project, rig.instances, {{0, 8, 60, 127}}, 8); });
  rig.start();
  Transport& transport = *rig.transport;
  transport.playFrom(1.0);
  PlayerDriver driver(transport.player(), 480);
  driver.run(10);
  REQUIRE(transport.isPlaying());
  REQUIRE_FALSE(synth->isNonRealtime());

  const json result = rig.renderer->render({{"file", rig.file("r.wav")}});
  CHECK(result["silent"] == false);
  CHECK_FALSE(transport.isPlaying());      // a render stops playback
  CHECK_FALSE(synth->isNonRealtime());     // and gives the instrument back in realtime mode
  CHECK(synth->heldNotes() == 0);

  // An edit made "during" the render is compiled when it ends; playback works again.
  transport.playFrom(0.0);
  driver.out = {};
  driver.run(5);
  CHECK(driver.out.left.back() == 1.0f);
  transport.stop();
}

TEST_CASE("the render and analyze commands run on a worker against the engine", "[render]") {
  test::TempDir data;
  test::TempDir projectDir;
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
  REQUIRE(registry.find("render") != nullptr);
  CHECK(registry.find("render")->thread == CommandThread::Worker);
  CHECK(registry.find("analyze")->thread == CommandThread::Worker);

  // An audio-only project needs no plugin: import a tone and render it.
  run("project.save", {{"dir", projectDir.utf8()}});
  const auto tone = writeSineWav(data.path() / "tone.wav", 48000, 997, 2.0, 0.125892541f);  // -18 dBFS
  const json imported = run("audio.import", {{"file", files::toUtf8(tone)}});
  CHECK(imported["newTrack"] == true);

  const json result = run("render", {{"tailSec", 0}});
  const std::filesystem::path expected = projectDir.path() / "renders" / (session.project().name + ".wav");
  CHECK(std::filesystem::equivalent(files::fromUtf8(result["file"].get<std::string>()), expected));
  CHECK(result["durationSec"] == 2.0);
  CHECK(result["peakDb"] == Approx(-18.0).margin(0.05));
  CHECK(result["lufs"] == Approx(-18.0).margin(0.15));  // 997 Hz on both channels at -18 dBFS reads -18 LUFS
  CHECK(result["perTrack"][imported["track"].get<std::string>()]["peakDb"] == Approx(-18.0).margin(0.05));

  const json measured = run("analyze", {{"file", result["file"]}});
  CHECK(measured["lufs"] == result["lufs"]);
  CHECK(measured["spectrum"]["midDb"].get<double>() > -0.5);
}

namespace {

// A sample player still streaming its samples in: until `loadSec` of wall-clock time
// after it was created it plays nothing at all, whatever it is asked to.
class SlowLoadingSynth final : public TestProcessor {
 public:
  explicit SlowLoadingSynth(double loadSec)
      : TestProcessor(true), readyAt_(std::chrono::steady_clock::now() + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                                                             std::chrono::duration<double>(loadSec))) {}

  void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override {
    ++blocks;
    const bool loaded = std::chrono::steady_clock::now() >= readyAt_;
    for (const auto event : midi) {
      const auto message = event.getMessage();
      if (message.isNoteOn() && loaded) ++held_;
      if (message.isNoteOff() && held_ > 0) --held_;
    }
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
      juce::FloatVectorOperations::fill(buffer.getWritePointer(ch), held_ > 0 ? 0.5f : 0.0f, buffer.getNumSamples());
  }
  void reset() override { held_ = 0; }

  int blocks = 0;

 private:
  std::chrono::steady_clock::time_point readyAt_;
  int held_ = 0;
};

}  // namespace

TEST_CASE("render waits for a freshly loaded sample player to settle", "[render][settle]") {
  constexpr double kLoadSec = 0.8;
  RenderRig rig;
  std::shared_ptr<SlowLoadingSynth> synth;
  std::string slot;
  rig.session.transact("setup", [&](Project& project) {
    Track& track = addTrack(project);
    track.instrument = makeSlot(project);
    slot = track.instrument->id;
    synth = rig.instances.add<SlowLoadingSynth>(slot, kLoadSec);
    addMidiClip(project, project.tracks.back(), 0, 2, {{0, 1, 60, 100}});
  });
  rig.instances.settling[slot] = {std::chrono::steady_clock::now(), kLoadSec + 0.2};
  rig.start();

  SECTION("by default: as long as the plugin says it needs, and reports the wait") {
    std::vector<std::pair<double, std::string>> progress;
    const json result = rig.renderer->render({{"file", rig.file("settled.wav")}, {"tailSec", 0}},
                                             [&](double fraction, const std::string& message) {
                                               progress.emplace_back(fraction, message);
                                             });
    CHECK(result["silent"] == false);
    CHECK(result["peakDb"] == Approx(-6.0).margin(0.1));
    CHECK(result["waitedSec"].get<double>() >= 0.6);
    CHECK(result["waitedSec"].get<double>() <= 1.6);
    // The wait was spent processing, at about real time: blocks for the wait on top of
    // the 0.5 s pre-roll and the 1 s range.
    CHECK(synth->blocks > static_cast<int>((0.5 + 1.0 + 0.5) * kRate / Transport::kBlockSize));

    REQUIRE(progress.size() >= 3);
    CHECK(progress.front().first == 0.0);
    CHECK(progress.back().first == 1.0);
    for (std::size_t i = 1; i < progress.size(); ++i) CHECK(progress[i].first >= progress[i - 1].first);
    const bool toldWaiting = std::any_of(progress.begin(), progress.end(), [](const auto& entry) {
      return entry.second.find("waiting for") != std::string::npos;
    });
    CHECK(toldWaiting);

    // Settled now: the next render does not wait again.
    const json again = rig.renderer->render({{"file", rig.file("again.wav")}, {"tailSec", 0}});
    CHECK(again["waitedSec"] == 0.0);
    CHECK(again["silent"] == false);
  }
  SECTION("settleSec 0 renders at once, before the samples are in: silence") {
    const json result = rig.renderer->render({{"file", rig.file("early.wav")}, {"tailSec", 0}, {"settleSec", 0}});
    CHECK(result["waitedSec"] == 0.0);
    CHECK(result["silent"] == true);
  }
  SECTION("settleSec replaces the plugin's own settle time") {
    const json result = rig.renderer->render({{"file", rig.file("long.wav")}, {"tailSec", 0}, {"settleSec", 1.5}});
    CHECK(result["waitedSec"].get<double>() >= 1.3);
    CHECK(result["silent"] == false);
  }
}

TEST_CASE("effects and bypassed or idle instruments are not waited for", "[render][settle]") {
  RenderRig rig;
  std::string idle, bypassed, fx;
  rig.session.transact("setup", [&](Project& project) {
    addSynthTrack(project, rig.instances, {{0, 1, 60, 100}}, 2);
    project.tracks.back().fx.push_back(makeSlot(project));
    fx = project.tracks.back().fx.back().id;
    rig.instances.add<GainFx>(fx);
    Track& noClips = addTrack(project, "Idle");
    noClips.instrument = makeSlot(project);
    idle = noClips.instrument->id;
    rig.instances.add<GateSynth>(idle);
    addSynthTrack(project, rig.instances, {{0, 1, 62, 100}}, 2);
    project.tracks.back().instrument->bypass = true;
    bypassed = project.tracks.back().instrument->id;
  });
  const auto now = std::chrono::steady_clock::now();
  for (const auto& id : {idle, bypassed, fx}) rig.instances.settling[id] = {now, 30.0};
  rig.start();
  const json result = rig.renderer->render({{"file", rig.file("quick.wav")}, {"tailSec", 0}});
  CHECK(result["waitedSec"] == 0.0);
  CHECK(result["silent"] == false);
}
