#include <cmath>
#include <cstring>
#include <fstream>

#include <catch2/catch_approx.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "LiveUiSupport.h"
#include "core/live/RecordingWriter.h"
#include "core/session/MediaFolder.h"
#include "ui/live/GrowingFile.h"

// The song as its instruments in the live window: how each of them is found and heard, muted or
// alone, and how a recording is followed while an agent makes it.

using namespace maxdaw;
using namespace maxdaw::test;
using namespace maxdaw::ui;
using Catch::Approx;

namespace {

// A recording that is being made, as RecordingWriter writes it.
struct Growing {
  static constexpr double kRate = 8000;
  std::string id = live::newId();
  fs::path part = live::recordingsDirectory() / (id + ".part");
  std::int64_t frames = 0;

  Growing() {
    files::createDirectories(part.parent_path());
    const std::vector<char> header = live::floatWavHeader(kRate, 0);
    std::ofstream(part, std::ios::binary).write(header.data(), static_cast<std::streamsize>(header.size()));
  }
  void add(double seconds, float level) {
    const std::vector<float> sound(static_cast<std::size_t>(seconds * kRate) * 2, level);
    std::ofstream(part, std::ios::binary | std::ios::app).write(reinterpret_cast<const char*>(sound.data()), static_cast<std::streamsize>(sound.size() * sizeof(float)));
    frames += static_cast<std::int64_t>(sound.size() / 2);
  }
  // Its header gets the length, and it its name. False when something kept the host from that.
  bool finish() {
    {
      const std::vector<char> header = live::floatWavHeader(kRate, static_cast<std::uint64_t>(frames));
      std::fstream out(part, std::ios::binary | std::ios::in | std::ios::out);
      out.write(header.data(), static_cast<std::streamsize>(header.size()));
    }
    std::error_code ec;
    fs::rename(part, fs::path(part).replace_extension(".wav"), ec);
    return !ec;
  }
  live::Take take(double seconds) const {
    live::Take out = takeOf(id, part, Kind::Recording);
    out.growing = true;
    out.seconds = seconds;
    return out;
  }
};

// An audio clip over all of `beats`.
std::string addAudio(Project& project, const std::string& track, const std::string& file, double beats) {
  Clip clip;
  clip.id = project.allocId(idPrefix::clip);
  clip.type = ClipType::Audio;
  clip.length = beats;
  clip.file = file;
  Track& owner = project.requireTrack(track);
  owner.clips.push_back(std::move(clip));
  return owner.clips.back().id;
}

// A song that is put together of recordings, as the agents leave it: every instrument is an audio
// track, and the notes it was recorded from are muted below it.
struct Mixed {
  fs::path folder;
  Project project = smallProject("Samuel");

  explicit Mixed(const fs::path& at, double seconds = 20) : folder(at) {
    project.tempo = {{0, 60}};
    const std::string room = addTrack(project, "Sala");
    float level = 0.1f;
    for (const char* name : {"Violinos", "Violas", "Baixo", "Bateria", "Piano"}) {
      const std::string track = addTrack(project, name);
      const std::string file = "audio/" + std::string(name) + ".wav";
      writeSound(folder / files::fromUtf8(file), seconds, steady(level), 1, 8000);
      addAudio(project, track, file, seconds);
      Send send;
      send.id = project.allocId(idPrefix::send);
      send.to = room;
      project.requireTrack(track).sends.push_back(send);
      level += 0.05f;
    }
    const std::string notes = addTrack(project, "MIDI - Violas");
    addNotes(project, notes, 0, seconds, 8);
    project.requireTrack(notes).mute = true;
  }
};

// The host is making that recording, with these of its tracks. `more`: what else it says of it.
void makes(HostFiles& host, const Growing& recording, const std::string& what, const std::vector<std::string>& sounding, double from = 0, double to = 20, const json& more = json::object()) {
  host.running();
  host.status["log"]["running"] = {{{"command", "render"}, {"text", "recording"}, {"by", "opus"}, {"since", live::nowMs()}, {"fraction", 0.1}}};
  host.status["export"] = {{"by", "opus"},  {"fraction", 0.1},           {"startBeat", from}, {"endBeat", to},         {"beat", from},
                           {"what", what},  {"mix", false},              {"alone", true},     {"sounding", sounding},  {"startSec", from},
                           {"seconds", to - from}, {"copy", recording.id}};
  host.status["export"].update(more);
  host.write();
}

// It is done with it, and nothing is running there any more.
void finishes(HostFiles& host, Growing& recording, const live::Identity& who, const std::string& what, double seconds) {
  REQUIRE(recording.finish());
  live::writeObject(live::recordingsDirectory() / (recording.id + ".json"), {{"at", live::nowMs()}, {"by", "opus"}, {"keys", who.keys}, {"title", who.title}, {"what", what}, {"mix", false},
                                                                             {"audio", recording.id + ".wav"}, {"alone", true}, {"startBeat", 0}, {"endBeat", seconds}, {"seconds", seconds}});
  host.status["log"]["running"] = json::array();
  host.status.erase("export");
  host.write();
}

TakePlayer::Item songOf(std::vector<live::Take> takes, std::vector<std::string> lines) {
  TakePlayer::Item item{"song", "the song", std::move(takes), true};
  item.lines = std::move(lines);
  return item;
}

}  // namespace

// --- a recording while it is made ----------------------------------------------------------

TEST_CASE("a recording can be read while its host goes on writing it", "[ui][live][growing]") {
  LiveUi f;
  Growing recording;
  recording.add(0.5, 0.25f);
  auto file = GrowingFile::open(recording.part);
  REQUIRE(file != nullptr);
  CHECK(file->sampleRate() == Growing::kRate);
  CHECK(file->frames() == 4000);
  CHECK_FALSE(file->isComplete());
  CHECK(file->peak(0, 4000) == Approx(0.25));

  juce::AudioBuffer<float> block(2, 1000);
  file->setNextReadPosition(3500);
  file->getNextAudioBlock(juce::AudioSourceChannelInfo(block));
  CHECK(block.getSample(1, 499) == Approx(0.25));
  CHECK(block.getSample(0, 500) == 0.0f);  // there is no more of it yet

  recording.add(0.5, 0.5f);
  CHECK(file->frames() == 4000);
  file->look();
  CHECK(file->frames() == 8000);
  CHECK(file->peak(0, 8000) == Approx(0.5));
  CHECK_FALSE(file->isComplete());
  // Its host gives it its name although somebody has it open.
  REQUIRE(recording.finish());
  file->look();
  CHECK(file->isComplete());
  CHECK(file->frames() == 8000);
  // Whoever comes a moment too late finds it there.
  file = GrowingFile::open(recording.part);
  REQUIRE(file != nullptr);
  CHECK(file->isComplete());
  file.reset();
  CHECK(GrowingFile::open(live::recordingsDirectory() / "nothing.part") == nullptr);
}

TEST_CASE("a recording that its host gave up is over", "[ui][live][growing]") {
  LiveUi f;
  Growing recording;
  recording.add(0.5, 0.25f);
  const auto file = GrowingFile::open(recording.part);
  REQUIRE(file != nullptr);
  std::error_code ec;
  REQUIRE(fs::remove(recording.part, ec));
  file->look();
  CHECK(file->isComplete());
}

TEST_CASE("the player follows a recording and waits where there is no more of it yet", "[ui][live][growing]") {
  LiveUi f;
  Growing recording;
  Ear ear;
  ear.player.setVolume(1);
  recording.add(2, 0.25f);
  TakePlayer::Item item = itemOf(recording.take(4));
  item.asked = false;
  ear.player.offer(item);
  ear.untilPlaying(recording.id);
  CHECK(ear.player.state().length == Approx(4).margin(0.01));  // as long as it will be
  ear.hear(0.2);
  CHECK(ear.at(0.1) == Approx(0.5).margin(0.02));  // a quiet one is made louder
  ear.until([&] { return ear.player.state().waits; });
  const double at = ear.player.state().position;
  CHECK(at < 2);
  for (int i = 0; i < 50; ++i) ear.listen();
  CHECK(ear.player.state().id == recording.id);
  CHECK(ear.player.state().position == Approx(at).margin(0.6));

  recording.add(2, 0.25f);
  REQUIRE(recording.finish());
  ear.until([&] { return !ear.player.state().waits; });
  ear.untilSilent();
  CHECK(static_cast<double>(ear.left.size()) / TakePlayer::kRate == Approx(4).margin(0.3));
  CHECK(ear.player.state().error.isEmpty());
}

// --- the lines of the song -----------------------------------------------------------------

TEST_CASE("each instrument can be muted or heard alone while the song goes on", "[ui][live][player]") {
  LiveUi f;
  Ear ear;
  ear.player.setVolume(1);
  const auto part = [&](const char* name, float level) {
    return takeOf(name, writeSound(f.live.outside() / (std::string(name) + ".wav"), 30, steady(level), 1, 8000), Kind::Part);
  };
  ear.player.play(songOf({part("violas", 0.1f), part("baixo", 0.2f), part("coro", 0.4f)}, {"violas", "baixo", "coro"}));
  ear.untilPlaying("song");
  // What is ready is thrown away: the change is heard at once, and the song goes on from there.
  const auto becomes = [&](TakePlayer::Hearing hearing, float level) {
    const double before = ear.player.state().position;
    ear.player.hear(std::move(hearing));
    ear.left.clear();
    ear.until([&] { return !ear.left.empty() && std::abs(ear.left.back() - level) < 0.005f; });
    ear.hear(0.2);
    CHECK(ear.at(0.01) == Approx(level).margin(0.01));
    CHECK(ear.at(0.19) == Approx(level).margin(0.01));
    CHECK(ear.player.state().position == Approx(before + 0.5).margin(0.4));
  };
  becomes({}, 0.7f);
  becomes({{"baixo"}, {}}, 0.5f);
  becomes({{"baixo", "coro"}, {}}, 0.1f);
  becomes({{}, {"baixo"}}, 0.2f);
  becomes({{"baixo"}, {"baixo", "coro"}}, 0.6f);  // alone counts more
  const auto levels = ear.player.state().levels;
  CHECK(levels.at("violas") == Approx(0).margin(0.001));
  CHECK(levels.at("coro") == Approx(0.4).margin(0.01));
  // What is alone but not in here silences nothing.
  becomes({{}, {"flauta"}}, 0.7f);
  becomes({{"violas", "baixo", "coro"}, {}}, 0.0f);
  becomes({}, 0.7f);
  CHECK(ear.ids == std::vector<std::string>{"song"});
}

TEST_CASE("the mix is heard until an instrument is muted, and the rest is as loud as it was", "[ui][live][player]") {
  LiveUi f;
  Ear ear;
  ear.player.setVolume(1);
  const auto take = [&](const char* name, float level, Kind kind) {
    // Not the same all the time, or the sum of the lines would say nothing about their power.
    const Wave wave = [level, name](double t, int) { return level * static_cast<float>(std::sin(t * 6.2831853 * (name[0] == 'v' ? 220 : name[0] == 'b' ? 90 : 150))); };
    return takeOf(name, writeSound(f.live.outside() / (std::string(name) + ".wav"), 30, wave, 1, 8000), kind);
  };
  TakePlayer::Item item = songOf({take("violas", 0.1f, Kind::Part), take("baixo", 0.1f, Kind::Part)}, {"violas", "baixo"});
  item.mix = take("mix", 0.4f, Kind::Mix);
  ear.player.play(item);
  ear.untilPlaying("song");
  const auto loudness = [&] {
    ear.hear(0.8);
    double sum = 0;
    const auto from = static_cast<std::size_t>(0.4 * TakePlayer::kRate);
    for (std::size_t i = from; i < ear.left.size(); ++i) sum += std::pow(ear.left[i], 2.0);
    return std::sqrt(sum / static_cast<double>(ear.left.size() - from));
  };
  const double mixed = 0.4 / std::sqrt(2.0);
  CHECK(loudness() == Approx(mixed).epsilon(0.05));
  CHECK_FALSE(ear.player.state().parts);
  // One of two that are equally loud: half of the power of the mix.
  ear.player.hear({{"baixo"}, {}});
  ear.until([&] { return ear.player.state().parts; });  // it compares them with the mix first
  CHECK(loudness() == Approx(mixed / std::sqrt(2.0)).epsilon(0.05));
  ear.player.hear({});
  ear.until([&] { return !ear.player.state().parts; });
  CHECK(loudness() == Approx(mixed).epsilon(0.05));
  CHECK_FALSE(ear.player.state().parts);
}

TEST_CASE("what the instruments are turned down by is not taken from the mix", "[ui][live][player]") {
  LiveUi f;
  Ear ear;
  ear.player.setVolume(1);
  const auto take = [&](const char* name, float level, Kind kind) { return takeOf(name, writeSound(f.live.outside() / (std::string(name) + ".wav"), 30, steady(level), 1, 8000), kind); };
  // Together they are far too loud; the mix is not.
  TakePlayer::Item item = songOf({take("violas", 0.9f, Kind::Part), take("baixo", 0.9f, Kind::Part), take("coro", 0.01f, Kind::Part)}, {"violas", "baixo", "coro"});
  item.mix = take("mix", 0.9f, Kind::Mix);
  item.hearing = TakePlayer::Hearing{{}, {"coro"}};
  ear.player.play(item);
  ear.untilPlaying("song");
  CHECK(ear.player.state().parts);
  ear.player.hear({{"coro"}, {}});
  ear.until([&] { return !ear.left.empty() && ear.left.back() > 0.8f; });
  ear.player.hear({});
  ear.until([&] { return !ear.player.state().parts; });
  ear.hear(0.4);
  CHECK(ear.at(0.3) == Approx(0.9).margin(0.01));
}

TEST_CASE("a recording of several lines is silent when all of them are muted", "[ui][live][player]") {
  LiveUi f;
  Ear ear;
  TakePlayer::Item item = songOf({takeOf("strings", writeSound(f.live.outside() / "strings.wav", 10, steady(0.2f))), takeOf("piano", writeSound(f.live.outside() / "piano.wav", 10, steady(0.1f)))},
                                 {"violas", "piano"});
  item.with["violas"] = {"violas", "violinos"};
  ear.player.play(std::move(item));
  ear.untilPlaying("song");
  const auto levels = [&](const std::set<std::string>& muted, const std::set<std::string>& soloed) {
    ear.player.hear({muted, soloed});
    ear.hear(0.5);
    auto now = ear.player.state().levels;
    return std::pair{now["violas"] > 0.01f, now["piano"] > 0.01f};
  };
  CHECK(levels({"violas"}, {}) == std::pair{true, true});
  CHECK(levels({"violinos"}, {}) == std::pair{true, true});
  CHECK(levels({"violinos", "violas"}, {}) == std::pair{false, true});
  CHECK(levels({}, {"violinos"}) == std::pair{true, false});
  CHECK(levels({}, {"piano"}) == std::pair{false, true});
  CHECK(levels({}, {}) == std::pair{true, true});
}

TEST_CASE("what plays by itself goes on with other things beside it", "[ui][live][player]") {
  LiveUi f;
  Ear ear;
  const live::Take violas = takeOf("violas", writeSound(f.live.outside() / "violas.wav", 10, steady(0.2f)), Kind::Recording);
  const live::Take piano = takeOf("piano", writeSound(f.live.outside() / "piano.wav", 10, steady(0.1f)), Kind::Recording);
  TakePlayer::Item with = songOf({violas, piano}, {"violas", "piano"});
  with.id = "violas";
  // Nothing to exchange, or something else.
  ear.player.exchange(with);
  CHECK(ear.player.state().id.empty());
  ear.player.offer(itemOf(violas));
  ear.untilPlaying("violas");
  ear.until([&] { return ear.player.state().position > 2; });
  ear.player.offer(itemOf(takeOf("tuba", writeSound(f.live.outside() / "tuba.wav", 1, steady(0.1f)), Kind::Recording)));
  with.id = "piano";
  ear.player.exchange(with);
  ear.hear(0.2);
  CHECK(ear.player.state().levels.count("piano") == 0);
  with.id = "violas";
  ear.player.exchange(with);
  CHECK(ear.player.state().next == "the tuba");
  ear.untilPlaying("violas");
  ear.until([&] { return ear.player.state().levels["piano"] > 0.01f; });
  CHECK(ear.player.state().position == Approx(2.3).margin(0.3));
  CHECK_FALSE(ear.player.state().asked);
  ear.untilPlaying("tuba");
  // Silence is silence, whatever is on its way.
  ear.player.offer(itemOf(violas));
  ear.player.next();
  ear.untilPlaying("violas");
  ear.player.exchange(with);
  ear.player.stopOffered();
  ear.player.exchange(with);
  ear.untilSilent();
  ear.player.offer(itemOf(piano));
  ear.untilPlaying("piano");
  // One that waits begins as it is then.
  ear.player.offer(itemOf(violas));
  ear.player.exchange(with);
  CHECK(ear.player.state().id == "piano");
  ear.player.next();
  ear.untilPlaying("violas");
  ear.until([&] { return ear.player.state().levels["piano"] > 0.01f; });
  // What the human asked for stays as it is.
  ear.player.play(itemOf(violas));
  ear.untilPlaying("violas");
  ear.player.exchange(with);
  ear.hear(0.2);
  CHECK(ear.player.state().asked);
  CHECK(ear.player.state().levels.count("piano") == 0);
}

TEST_CASE("a recording that was given up does not leave the rest of the song playing", "[ui][live][player]") {
  LiveUi f;
  Ear ear;
  live::Take gone = takeOf("violinos", f.live.outside() / "gone.part", Kind::Recording);
  gone.growing = true;
  gone.seconds = 20;
  TakePlayer::Item item = songOf({gone, takeOf("violas", writeSound(f.live.outside() / "violas.wav", 5, steady(0.2f)), Kind::Part)}, {"violinos", "violas"});
  item.asked = false;
  ear.player.offer(item);
  ear.until([&] { return !ear.player.state().id.empty(); });
  ear.untilSilent();
  CHECK(ear.left.empty());
  CHECK(ear.player.state().error.isEmpty());  // that is no news
}

TEST_CASE("the song begins where the human wants it to", "[ui][live][player]") {
  LiveUi f;
  Ear ear;
  ear.player.setVolume(1);
  const Wave rising = [](double t, int) { return static_cast<float>(t / 40); };
  live::Take first = takeOf("violas", writeSound(f.live.outside() / "a.wav", 20, rising, 1, 8000), Kind::Part);
  live::Take later = takeOf("baixo", writeSound(f.live.outside() / "b.wav", 10, steady(0.1f), 1, 8000), Kind::Part);
  later.startSec = 10;  // only the second half of the song was recorded
  TakePlayer::Item item = songOf({first, later}, {"violas", "baixo"});
  item.startAt = 5;
  ear.player.play(item);
  ear.untilPlaying("song");
  CHECK(ear.player.state().from == Approx(0));
  CHECK(ear.player.state().length == Approx(20).margin(0.01));
  ear.hear(0.2);
  CHECK(ear.at(0.1) == Approx(5.1 / 40).margin(0.01));
  ear.player.seek(12);
  ear.until([&] { return ear.player.state().position >= 12; });
  ear.hear(0.2);
  CHECK(ear.at(0.1) == Approx(12.1 / 40 + 0.1).margin(0.015));
}

TEST_CASE("a place in the song that is asked for while it is still being opened is the one", "[ui][live][player]") {
  LiveUi f;
  Ear ear;
  live::Take late = takeOf("oboe", writeSound(f.live.outside() / "a.wav", 20, steady(0.2f), 1, 8000), Kind::Part);
  late.startSec = 10;
  ear.player.play(itemOf(late));
  CHECK(ear.player.state().id == "oboe");  // at once: a second click is about this one
  CHECK(ear.player.state().length == 0);
  ear.player.seekSong(18);
  ear.untilPlaying("oboe");
  ear.until([&] { return ear.player.state().position >= 8; });
  CHECK(ear.player.state().from == Approx(10));
  CHECK(ear.player.state().position < 9);
  ear.player.seekSong(12);
  ear.until([&] { return ear.player.state().position < 3; });
  CHECK(ear.player.state().position >= 2);
  // What is on its way begins where that is to begin, wherever the last one did.
  TakePlayer::Item song = itemOf(takeOf("song", late.file));
  song.startAt = 5;
  ear.player.play(song);
  CHECK(ear.player.state().from + ear.player.state().position == Approx(5));
  ear.untilPlaying("song");
  CHECK(ear.player.state().from + ear.player.state().position == Approx(5).margin(0.5));
}

TEST_CASE("a track of audio is heard as its project has it", "[ui][live][track]") {
  LiveUi f;
  live::HostSeen host;
  host.directory = f.live.outside() / "song";
  host.media = f.live.outside() / "media";
  writeSound(host.media / "audio" / "violas.wav", 10, steady(0.5f), 1, 8000);
  Project project = smallProject("Samuel");
  project.tempo = {{0, 60}};
  const std::string id = addTrack(project, "Violas");
  addAudio(project, id, "audio/violas.wav", 4);
  Track& track = project.requireTrack(id);
  track.clips[0].start = 2;
  track.clips[0].gainDb = -6.0206;
  track.clips[0].fadeIn = 1;
  const auto levelAt = [&](double seconds, int channel = 0) {
    const auto sound = TrackSound::of(project, track, host);
    REQUIRE(sound != nullptr);
    const auto source = sound->open();
    REQUIRE(source != nullptr);
    source->prepareToPlay(480, TrackSound::kRate);
    // A filter needs some samples before it lets the level through.
    source->setNextReadPosition(static_cast<juce::int64>(seconds * TrackSound::kRate) - 400);
    juce::AudioBuffer<float> block(2, 480);
    source->getNextAudioBlock(juce::AudioSourceChannelInfo(block));
    return block.getSample(channel, 400);
  };
  CHECK(levelAt(1) == Approx(0).margin(0.001));
  CHECK(levelAt(2.5) == Approx(0.125).margin(0.01));  // half of the fade
  CHECK(levelAt(4) == Approx(0.25).margin(0.01));
  CHECK(levelAt(6.5) == Approx(0).margin(0.001));

  // Its fader, those behind it, and the place between left and right.
  track.volumeDb = -6.0206;
  CHECK(levelAt(4) == Approx(0.125).margin(0.01));
  project.master.volumeDb = 6.0206;
  CHECK(levelAt(4) == Approx(0.25).margin(0.01));
  track.pan = -1;
  CHECK(levelAt(4, 1) == Approx(0).margin(0.001));
  CHECK(levelAt(4, 0) == Approx(0.25 * std::sqrt(2.0)).margin(0.01));
  track.pan = 0;
  AutomationLane lane;
  lane.target = "volume";
  lane.points = {{2, -60}, {4, 0}, {6, 0}};
  track.automation = {lane};
  CHECK(levelAt(5) == Approx(0.5).margin(0.01));
  CHECK(levelAt(3) < 0.02f);

  // Next to the project is a place as well; a file that is not there, or not the project's, is not.
  host.media.clear();
  CHECK(TrackSound::of(project, track, host) == nullptr);
  writeSound(host.directory / "audio" / "violas.wav", 10, steady(0.5f), 1, 8000);
  CHECK(TrackSound::of(project, track, host) != nullptr);
  track.clips[0].file = "../violas.wav";
  writeSound(f.live.outside() / "violas.wav", 1, steady(0.5f), 1, 8000);
  CHECK(TrackSound::of(project, track, host) == nullptr);
  track.clips.clear();
  CHECK(TrackSound::of(project, track, host) == nullptr);
}

TEST_CASE("the song is the project in which it is put together, each instrument once", "[ui][live][lines]") {
  LiveUi f;
  Scene scene;
  Mixed mixed(f.live.outside() / "song", 4);
  scene.add(1, "", mixed.project).directory = mixed.folder;
  // The hosts that recorded two of them, and one that works on something new.
  scene.add(2, "Violinos", oneTrack("k", "k", 4));
  scene.add(3, "Violas", oneTrack("k", "k", 4));
  scene.add(4, "Coro", oneTrack("k", "k", 4));
  // An older state of the song.
  Mixed older(f.live.outside() / "older", 4);
  addNotes(older.project, addTrack(older.project, "Tuba"), 0, 4, 4);
  live::HostSeen& before = scene.add(5, "", older.project);
  before.lastWork = live::nowMs() - 100000;
  before.running = false;
  const SongLines song = SongLines::of(scene.song, scene.snapshot);
  REQUIRE(song.main != nullptr);
  CHECK(song.main->pid == 1);
  CHECK(song.seconds == Approx(4));
  std::vector<std::string> names;
  for (const SongLine& line : song.lines) names.push_back(line.line);
  // By families, without the room that others go through and without the notes of the violas.
  CHECK(names == std::vector<std::string>{"coro", "violinos", "violas", "piano", "baixo", "bateria"});
  const SongLine* violas = song.find("violas");
  REQUIRE(violas != nullptr);
  CHECK(violas->family == live::Family::Strings);
  CHECK(violas->isFrom(1, violas->data->id));
  CHECK(violas->isFrom(3, "t1"));
  CHECK(violas->sources.size() == 3);  // and the notes
  CHECK(song.find("violinos")->colour != violas->colour);
  CHECK(song.find("flauta") == nullptr);
}

namespace {
Project section(const std::string& name, const std::vector<std::string>& tracks, double beats = 4) {
  Project out = smallProject(name);
  out.tempo = {{0, 60}};
  for (const std::string& track : tracks) addNotes(out, addTrack(out, track), 0, beats, 4);
  return out;
}
std::vector<std::string> linesOf(const SongLines& song) {
  std::vector<std::string> out;
  for (const SongLine& line : song.lines) out.push_back(line.line);
  return out;
}
}  // namespace

TEST_CASE("a host for a section is not the song, however many tracks it has", "[ui][live][lines]") {
  LiveUi f;
  Scene scene;
  const Project strings = section("Cordas", {"Violinos", "Violas", "Cellos", "Contrabaixos"});
  SECTION("beside the project in which all is put together") {
    scene.add(1, GENERATE("", "Mix"), section("Samuel", {"Violinos", "Trompas", "Piano", "Bateria", "Violas"}));
    scene.add(2, "Cordas", strings);  // it has worked last
    scene.add(3, "Metais", section("Metais", {"Trompas", "Tuba"}));
    scene.add(4, "Violas", section("Violas", {"Violas Legato"}));
    const SongLines song = SongLines::of(scene.song, scene.snapshot);
    REQUIRE(song.main != nullptr);
    CHECK(song.main->pid == 1);
    CHECK(linesOf(song) == std::vector<std::string>{"trompas", "metais: tuba", "violinos", "violas", "cordas: cellos", "cordas: contrabaixos", "piano", "bateria"});
    // The same instruments, wherever they are recorded.
    CHECK(song.find("trompas")->isFrom(3, "t1"));
    CHECK(song.find("violas")->isFrom(4, "t1"));
    CHECK(song.find("violas")->isHeardIn(4, std::vector<std::string>{"Violas Legato"}));
    CHECK(song.find("trompas")->isHeardIn(3, std::vector<std::string>{"Trompas"}));
    CHECK_FALSE(song.find("trompas")->isHeardIn(3, std::vector<std::string>{"Tuba"}));
    CHECK_FALSE(song.find("trompas")->isHeardIn(2, std::nullopt));
  }
  SECTION("with sections only") {
    scene.add(2, "Cordas", strings);
    scene.add(3, "Metais", section("Metais", {"Trompas", "Trompetes", "Trombones", "Tuba"}));
    const SongLines song = SongLines::of(scene.song, scene.snapshot);
    CHECK(song.main == nullptr);
    CHECK(song.lines.size() == 8);
    CHECK(song.called("cordas").size() == 4);
    REQUIRE(song.called("Tuba").size() == 1);
    CHECK(song.called("Tuba")[0]->line == "metais: tuba");
    CHECK(song.called("flauta").empty());
  }
  SECTION("unless the project says that it is the song") {
    scene.add(2, "Piano", section("Samuel", {"Violinos", "Violas", "Cellos", "Piano"}));
    const SongLines song = SongLines::of(scene.song, scene.snapshot);
    REQUIRE(song.main != nullptr);
    CHECK(song.main->pid == 2);
  }
}

TEST_CASE("one recording of a section is heard once, for all of its lines", "[ui][live][lines]") {
  LiveUi f;
  Scene scene;
  scene.add(2, "Cordas", section("Cordas", {"Violinos", "Violas"}));
  live::Take strings = takeOf("s1", "cordas.wav", Kind::Part);
  strings.what = "Cordas";
  scene.song.parts = {strings};
  const SongLines song = SongLines::of(scene.song, scene.snapshot);
  REQUIRE(linesOf(song) == std::vector<std::string>{"cordas: violinos", "cordas: violas"});
  const SongLines::Voices voices = song.voices(scene.song);
  CHECK(voices.lines == std::vector<std::string>{"cordas: violinos"});
  CHECK(voices.with == std::map<std::string, std::string>{{"cordas: violinos", "cordas: violinos"}, {"cordas: violas", "cordas: violinos"}});
}

TEST_CASE("a few bars that were tried out do not hide the recording of all of it", "[ui][live][lines]") {
  LiveUi f;
  Scene scene;
  scene.add(2, "Violas", oneTrack("k", "Violas Legato", 32));
  scene.add(1, "", section("Samuel", {"Violas", "Trompas", "Piano", "Bateria"}, 32));
  const std::int64_t now = live::nowMs();
  const auto recorded = [&](const char* id, const char* what, double from, double to, std::int64_t at) {
    live::Take take = takeOf(id, "a.wav", Kind::Recording);
    take.what = what;
    take.alone = true;
    take.startBeat = from;
    take.endBeat = to;
    take.at = at;
    scene.song.recordings.insert(scene.song.recordings.begin(), take);
  };
  const auto violas = [&] {
    const SongLines song = SongLines::of(scene.song, scene.snapshot);
    CHECK(linesOf(song) == std::vector<std::string>{"trompas", "violas", "piano", "bateria"});
    REQUIRE(song.find("violas") != nullptr);
    CHECK(song.voices(scene.song).with.count("violas") == 1);
    return song.find("violas")->take;
  };
  recorded("all", "Violas Legato", 0, 32, now - 3000);
  recorded("bars", "Violas", 16, 20, now - 2000);
  CHECK(violas() == "all");
  recorded("newer", "Violas", 0, 32, now - 1000);
  CHECK(violas() == "newer");
}

TEST_CASE("without a project of the whole song its instruments come from their own hosts", "[ui][live][lines]") {
  LiveUi f;
  Scene scene;
  scene.add(2, "Violinos", oneTrack("k", "k", 4));
  live::Take choir = takeOf("s1", "coro.wav", Kind::Part);
  choir.what = "Coro";
  choir.seconds = 9;
  scene.song.parts = {choir};
  const SongLines song = SongLines::of(scene.song, scene.snapshot);
  CHECK(song.main == nullptr);
  REQUIRE(song.lines.size() == 2);
  CHECK(song.lines[0].line == "coro");  // nothing but a recording is known of it
  CHECK(song.lines[0].take == "s1");
  CHECK(song.lines[0].data == nullptr);
  CHECK(song.seconds == Approx(9));
  const SongLines::Voices voices = song.voices(scene.song);
  CHECK(voices.lines == std::vector<std::string>{"coro"});
}

TEST_CASE("the picture of a sound is there for finished files and for one that grows", "[ui][live][waves]") {
  LiveUi f;
  SongWaves waves;
  int changes = 0;
  waves.onChange = [&] { ++changes; };
  const fs::path file = writeSound(f.live.outside() / "a.wav", 4, [](double t, int) { return t < 2 ? 0.1f : 0.8f; }, 1, 8000);
  Growing recording;
  recording.add(1, 0.3f);
  const SongWaves::Wanted whole = SongWaves::of(file);
  const SongWaves::Wanted growing = SongWaves::of(recording.take(4));
  const SongWaves::Wanted missing = SongWaves::of(fs::path(f.live.outside() / "gone.wav"));
  CHECK(growing.growing);
  waves.want({growing, whole, missing});
  WindowFixture::waitFor([&] { return waves.find(whole.id) != nullptr && waves.find(whole.id)->complete && waves.find(growing.id) != nullptr; });
  const auto wave = waves.find(whole.id);
  CHECK(wave->seconds == Approx(4).margin(0.01));
  CHECK(wave->highest == Approx(0.8).margin(0.01));
  const auto peakAt = [&](double seconds) { return wave->peaks.at(static_cast<std::size_t>(seconds * wave->perSecond)); };
  CHECK(peakAt(1) == Approx(0.1).margin(0.01));
  CHECK(peakAt(3) == Approx(0.8).margin(0.01));
  CHECK(waves.find(missing.id) == nullptr);
  WindowFixture::waitFor([&] { return changes > 0; });
  recording.add(1, 0.6f);
  WindowFixture::waitFor([&] { return waves.find(growing.id)->highest > 0.55f; });
  REQUIRE(recording.finish());
  WindowFixture::waitFor([&] { return waves.find(growing.id)->complete; });
  CHECK(waves.find(growing.id)->seconds == Approx(2).margin(0.05));
  waves.want({growing});
  CHECK(waves.find(whole.id) == nullptr);
}

// --- what it looks like --------------------------------------------------------------------

TEST_CASE("the buttons of a lane mute it, let it be heard alone and play it", "[ui][live][picture]") {
  LiveUi f;
  LivePicture picture;
  std::vector<std::string> told;
  picture.onMute = [&](const std::string& line) { told.push_back("mute " + line); };
  picture.onSolo = [&](const std::string& line) { told.push_back("solo " + line); };
  picture.onPlay = [&](const std::string& line) { told.push_back("play " + line); };
  Scene scene;
  scene.add(1, "Violinos", oneTrack("k", "k", 32));
  scene.add(2, "Baixo", oneTrack("k", "k", 32));
  live::Take part = takeOf("s1", "a.wav", Kind::Part);
  part.what = "Violinos";
  scene.song.parts = {part};
  picture.setSize(kPictureWidth, heightOf(2));
  picture.show(&scene.song, scene.snapshot);
  clickAt(picture, picture.muteOf(0).getCentre());
  clickAt(picture, picture.soloOf(1).getCentre());
  clickAt(picture, picture.playOf(0).getCentre());
  CHECK(told == std::vector<std::string>{"mute violinos", "solo baixo", "play violinos"});
  CHECK(picture.about().isEmpty());
  for (int lane = 0; lane < 2; ++lane) {
    CHECK_FALSE(picture.muteOf(lane).intersects(picture.soloOf(lane)));
    CHECK(picture.boundsOf(lane).contains(picture.muteOf(lane)));
  }

  // What is not heard is dim, and says so at its button.
  const auto brightness = [&](int lane) {
    const juce::Image image = imageOf(picture);
    double sum = 0;
    const auto area = picture.boundsOf(lane).withLeft(kNames);
    for (int y = area.getY(); y < area.getBottom(); ++y)
      for (int x = area.getX(); x < area.getRight(); ++x) sum += image.getPixelAt(x, y).getBrightness() * image.getPixelAt(x, y).getFloatAlpha();
    return sum;
  };
  const auto lit = [&](juce::Rectangle<int> box, juce::Colour colour) {
    return countPixels(imageOf(picture), box, [&](juce::Colour each) { return each == colour; }) > 20;
  };
  const double loud = brightness(0);
  CHECK_FALSE(lit(picture.muteOf(0), look::mute));
  picture.setHearing({{"violinos"}, {}});
  CHECK(lit(picture.muteOf(0), look::mute));
  CHECK(brightness(0) < loud * 0.8);
  picture.setHearing({{}, {"baixo"}});
  CHECK(lit(picture.soloOf(1), look::solo));
  CHECK(brightness(0) < loud * 0.8);
  picture.setHearing({});
  CHECK(brightness(0) == Approx(loud));
}

TEST_CASE("the strip of the song plays it, goes to a place in it, and hears all again", "[ui][live][picture]") {
  LiveUi f;
  LivePicture picture;
  SongStrip strip;
  int played = 0;
  int all = 0;
  std::vector<double> places;
  strip.onPlay = [&] { ++played; };
  strip.onAll = [&] { ++all; };
  strip.onSeek = [&](double seconds) { places.push_back(seconds); };
  Scene scene;
  scene.add(1, "", oneTrack("Samuel", "Baixo", 32));
  picture.setSize(kPictureWidth, heightOf(1));
  picture.show(&scene.song, scene.snapshot);
  strip.setSize(kPictureWidth, SongStrip::kHeight);
  strip.show(picture.song(), picture.scale(), std::nullopt, "one part");
  imageOf(strip);
  clickAt(strip, strip.playButton().getCentre());
  CHECK(played == 1);
  CHECK(strip.allButton().isEmpty());
  clickAt(strip, {inBar(picture, 5, 0).x, SongStrip::kRuler + 20});
  REQUIRE(places.size() == 1);
  CHECK(places[0] == Approx(18).margin(0.3));  // the middle of bar 5
  strip.setPlayback({"song", true, 4, {}}, true, false, 0.4f);
  imageOf(strip);
  REQUIRE_FALSE(strip.allButton().isEmpty());
  CHECK_FALSE(strip.allButton().intersects(strip.playButton()));
  clickAt(strip, strip.allButton().getCentre());
  CHECK(all == 1);
  CHECK(played == 1);
}

TEST_CASE("the mix that an agent makes grows over the strip of the song", "[ui][live][picture][growing]") {
  LiveUi f;
  LivePicture picture;
  SongWaves waves;
  SongStrip strip(&waves);
  Scene scene;
  scene.add(1, "", section("Samuel", {"Violinos", "Violas", "Baixo", "Piano"}, 32));
  picture.setSize(kPictureWidth, heightOf(4));
  picture.show(&scene.song, scene.snapshot);
  strip.setSize(kPictureWidth, SongStrip::kHeight);
  const live::Take before = takeOf("m1", writeSound(f.live.outside() / "mix.wav", 32, steady(0.5f), 1, 8000));
  Growing recording;
  recording.add(16, 0.25f);
  live::Doing doing;
  doing.pid = 1;
  doing.by = "opus";
  doing.recording = true;
  doing.ofSong = true;
  doing.endBeat = 32;
  doing.beat = 16;
  doing.take = recording.take(32);
  waves.want({SongWaves::of(doing.take), SongWaves::of(before)});
  strip.show(picture.song(), picture.scale(), before, "Mix of 14:32");
  WindowFixture::waitFor([&] { return waves.find(SongWaves::of(before).id) != nullptr && waves.find(SongWaves::of(doing.take).id) != nullptr; });
  strip.wavesChanged();
  const juce::Image quiet = imageOf(strip);
  const auto row = [](int x) { return juce::Rectangle<int>(x, SongStrip::kRuler + 4, 1, 12); };
  // Where it has come to; -1: nothing is made.
  const auto lineAt = [&] {
    const juce::Image now = imageOf(strip);
    for (int x = kNames; x < kPictureWidth; ++x)
      if (countPixels(now, row(x), [](juce::Colour colour) { return colour == look::record; }) == 12) return x;
    return -1;
  };
  const auto changedIn = [&](juce::Rectangle<int> area) {
    const juce::Image now = imageOf(strip);
    int count = 0;
    for (int y = area.getY(); y < area.getBottom(); ++y)
      for (int x = area.getX(); x < area.getRight(); ++x) count += now.getPixelAt(x, y) != quiet.getPixelAt(x, y) ? 1 : 0;
    return count;
  };
  CHECK(lineAt() == -1);

  strip.setMaking(Sweep::of(doing, scene.snapshot));
  WindowFixture::waitFor([&] { return lineAt() >= kNames + 4 * 40 - 3; });  // the end of bar 4
  CHECK(lineAt() <= kNames + 4 * 40 + 1);
  // It takes the place of the one before as far as it has come; the rest is still that.
  const int made = countPixels(imageOf(strip), {kNames, SongStrip::kRuler, 4 * 40 - 20, SongStrip::kHeight - SongStrip::kRuler}, [](juce::Colour colour) { return colour.getRed() > 200 && colour.getBlue() < 200; });
  CHECK(made > 500);
  CHECK(changedIn({kNames + 6 * 40, SongStrip::kRuler, 2 * 40, SongStrip::kHeight - SongStrip::kRuler}) == 0);
  // It goes on from there.
  doing.beat = 24;
  strip.setMaking(Sweep::of(doing, scene.snapshot));
  CHECK(lineAt() >= kNames + 4 * 40 - 3);
  strip.setMaking(std::nullopt);
  CHECK(changedIn(strip.getLocalBounds()) == 0);
  // A host whose project is not known has no place in the song.
  doing.pid = 7;
  CHECK_FALSE(Sweep::of(doing, scene.snapshot).has_value());
}

TEST_CASE("while the agent mixes the song, that is said and shown, and no instrument is recorded", "[ui][live][hear]") {
  LiveWindowFixture f;
  live::changeSettings([](live::Settings& settings) { settings.sound = true; });
  Mixed mixed(f.live.outside() / "song");
  HostFiles host(11, f.violinos, mixed.project);
  host.status["part"] = "";
  host.status["dir"] = files::toUtf8(mixed.folder);
  host.running().write();
  LiveComponent& window = f.openWith("Samuel");
  f.waitFor([&] { return window.picture().lanes().size() == 5; });
  window.setSize(1100, 760);
  const auto red = [&](juce::Component& component) {
    return countPixels(imageOf(component), component.getLocalBounds().withTrimmedLeft(window.picture().scale().names), [](juce::Colour colour) { return colour == look::record; });
  };
  Growing recording;
  recording.add(3, 0.25f);
  makes(host, recording, "Violinos, Violas and 3 more", {"Violinos", "Violas", "Baixo", "Bateria", "Piano"}, 0, 20, {{"mix", true}, {"ofSong", true}, {"beat", 10}});
  f.waitFor([&] { return f.playing() == recording.id; });
  CHECK(window.thought().headline() == "Mixing the song");
  CHECK(window.player().state().label == "Live: the song");
  CHECK(red(window.strip()) > 20);
  CHECK(window.picture().laneAtWork().empty());
  CHECK(red(window.picture()) == 0);

  // Of one instrument it is the other way round.
  Growing violas;
  violas.add(3, 0.25f);
  makes(host, violas, "Violas", {"Violas"});
  f.waitFor([&] { return window.thought().headline() == "Recording Violas"; });
  CHECK(red(window.strip()) == 0);
  CHECK_FALSE(window.picture().laneAtWork().empty());
  CHECK(red(window.picture()) > 20);
}

TEST_CASE("what the agent thinks is in one place, whichever host it speaks from", "[ui][live][widgets]") {
  LiveUi f;
  LiveThought thought;
  thought.setSize(420, 260);
  Scene scene;
  scene.add(1, "Violas", oneTrack("k", "k", 32));
  const auto show = [&] {
    thought.show(&scene.song, scene.snapshot);
    imageOf(thought);
  };
  scene.tell("edit", "Violas: 48 notes in bars 1-8");
  show();
  CHECK(thought.thought() == "Last step: Violas: 48 notes in bars 1-8");
  scene.song.saidText = "The violas answer the violins";
  scene.song.saidNext = "record the bass";
  scene.song.saidAt = live::nowMs() - 5000;
  show();
  CHECK(thought.thought() == "The violas answer the violins");
  CHECK(thought.next() == "record the bass");
  // An answer to the human is what it thinks now; what the human said is not.
  scene.tell("reply", "Softer, then", "opus");
  live::FeedLine& human = scene.tell("message", "Softer!", "Félix");
  human.human = true;
  show();
  CHECK(thought.thought() == "Softer, then");
  CHECK(thought.next() == "record the bass");
  CHECK(thought.heightFor(300) >= thought.leastHeight());
  // Less room, less said: it is drawn all the same.
  thought.setSize(300, thought.leastHeight());
  const juce::Image said = imageOf(thought);
  scene.tell("reply", "Louder, then", "opus");
  thought.show(&scene.song, scene.snapshot);
  // But what it thinks is among what is left, below the headline.
  WindowFixture::waitFor([&] {
    const juce::Image now = imageOf(thought);
    int changed = 0;
    for (int y = 42; y < now.getHeight(); ++y)
      for (int x = 74; x < now.getWidth(); ++x) changed += now.getPixelAt(x, y) != said.getPixelAt(x, y) ? 1 : 0;
    return changed > 20;
  });
}

TEST_CASE("a project that is opened again and again is told once", "[ui][live][feed]") {
  LiveUi f;
  LiveFeed feed;
  feed.setSize(400, 300);
  Scene scene;
  for (int i = 0; i < 4; ++i) {
    scene.tell("project", "Opened Samuel (5 tracks)").at += 2 * i;
    scene.tell("recording", "Recorded 2:51, -15.5 LUFS").at += 2 * i + 1;
  }
  feed.show(&scene.song);
  const auto lines = juce::StringArray::fromLines(feed.text());
  CHECK(lines.size() == 5);
  CHECK(lines[3].contains("Opened Samuel"));  // when it was last
}

TEST_CASE("a run of small steps takes three lines until the human wants to see them all", "[ui][live][feed]") {
  LiveUi f;
  LiveFeed feed;
  feed.setSize(400, 60);
  Scene scene;
  for (int i = 0; i < 12; ++i) scene.tell("edit", "Violas: " + std::to_string(i) + " notes").at += i;
  scene.tell("say", "Now the bass").at += 20;
  feed.show(&scene.song);
  CHECK(feed.text().contains("Violas: 0 notes"));  // nothing is lost
  juce::Component& rows = *WindowFixture::find<juce::Viewport>(feed)->getViewedComponent();
  const int folded = rows.getHeight();
  const auto places = hands(rows, {200, 0}, {200, rows.getHeight()});
  REQUIRE(places.size() == 1);
  clickAt(rows, places[0]);
  CHECK(rows.getHeight() > folded + 100);
  // It stays open when the next line comes.
  scene.tell("edit", "Baixo: 4 notes").at += 30;
  feed.show(&scene.song);
  CHECK(rows.getHeight() > folded + 100);
}

// --- the window ------------------------------------------------------------------------------

TEST_CASE("the window hears the instruments of a song one by one", "[ui][live][hear]") {
  LiveWindowFixture f;
  const std::int64_t now = live::nowMs();
  HostFiles(11, f.violinos, oneTrack("k", "k", 20)).write();
  record(f.violinos, "Violinos", 20, false, now - 60000, /*wholePart=*/true);
  record(f.violas, "Violas", 20, false, now - 50000, /*wholePart=*/true);
  const std::string mix = record(f.violinos, "Samuel", 20, true, now - 40000);
  LiveComponent& window = f.openWith("Samuel");
  f.waitFor([&] { return window.picture().lanes().size() == 2 && window.song()->mixes.size() == 1; });
  LivePicture& picture = window.picture();
  REQUIRE(namesOf(picture) == std::vector<std::string>{"Violinos", "Violas"});
  CHECK(WindowFixture::saysSomewhere(window, "2 instruments, all recorded"));

  clickAt(window.strip(), window.strip().playButton().getCentre());
  f.waitFor([&] { return f.playing() == mix && window.player().state().length > 0; });
  CHECK_FALSE(window.player().state().parts);
  clickAt(picture, picture.muteOf(0).getCentre());
  CHECK(window.hearing().muted == std::set<std::string>{"violinos"});
  f.waitFor([&] { return window.player().state().parts; });
  CHECK(f.playing() == mix);  // it goes on
  CHECK(window.strip().detail() == "without Violinos");
  clickAt(picture, picture.soloOf(0).getCentre());
  CHECK(window.strip().detail() == "only Violinos");
  f.waitFor([&] { return window.player().state().levels.count("violinos") != 0 && window.player().state().levels.at("violinos") > 0.01f; });
  clickAt(window.strip(), window.strip().allButton().getCentre());
  CHECK(window.hearing().isAll());
  f.waitFor([&] { return !window.player().state().parts; });
  CHECK(window.strip().detail().startsWith("Mix of "));

  // The arrow plays one by itself, and stops it.
  clickAt(picture, picture.playOf(1).getCentre());
  f.waitFor([&] { return window.player().state().label == "Violas"; });
  clickAt(picture, picture.playOf(1).getCentre());
  f.waitFor([&] { return f.playing().empty(); });

  // A click in the strip begins the song there.
  clickAt(window.strip(), {window.picture().scale().names + static_cast<int>(window.picture().scale().room() / 2), SongStrip::kRuler + 20});
  f.waitFor([&] { return f.playing() == mix && window.player().state().length > 0; });
  CHECK(window.player().state().position == Approx(10).margin(1.0));
}

TEST_CASE("the instruments of a mixed song are heard one by one long after its host has gone", "[ui][live][hear]") {
  LiveWindowFixture f;
  Mixed mixed(f.live.outside() / "song");
  HostFiles host(11, f.violinos, mixed.project, live::nowMs() - 60000);
  host.status["part"] = "";
  host.status["dir"] = files::toUtf8(mixed.folder);
  host.write();
  LiveComponent& window = f.openWith("Samuel");
  LivePicture& picture = window.picture();
  f.waitFor([&] { return picture.lanes().size() == 5; });
  REQUIRE(namesOf(picture) == std::vector<std::string>{"Violinos", "Violas", "Piano", "Baixo", "Bateria"});
  for (int lane = 0; lane < 5; ++lane) CHECK_FALSE(picture.playOf(lane).isEmpty());
  // There is no mix as a file: the lines are the song.
  window.hearAlone("violas");
  window.listen();
  f.waitFor([&] { return f.playing() == "parts" && window.player().state().length > 0; });
  f.waitFor([&] { return window.player().state().levels["violas"] > 0.01f; });
  CHECK(window.player().state().levels["baixo"] == 0.0f);
  CHECK(window.player().state().length == Approx(20).margin(0.1));
  CHECK(window.player().state().label == "5 instruments together");
  CHECK(window.notice().key().empty());
}

TEST_CASE("the lane where the agent goes on to work comes into view", "[ui][live][window]") {
  LiveWindowFixture f;
  Mixed mixed(f.live.outside() / "song");
  HostFiles song(11, f.violinos, mixed.project, live::nowMs() - 60000);
  song.status["part"] = "";
  song.write();
  LiveComponent& window = f.openWith("Samuel");
  window.setSize(700, 520);
  LivePicture& picture = window.picture();
  f.waitFor([&] { return picture.lanes().size() == 5; });
  auto& view = *picture.findParentComponentOfClass<juce::Viewport>();
  const auto isSeen = [&](int lane) { return view.getViewArea().getVerticalRange().contains(picture.boundsOf(lane).getVerticalRange()); };
  REQUIRE(isSeen(0));
  REQUIRE_FALSE(isSeen(4));
  CHECK(picture.laneAtWork().empty());

  HostFiles host(0, live::identityFromNames("ni-samuel-bateria", {}), oneTrack("k", "k", 20));
  host.running();
  host.status["log"]["running"].push_back({{"command", "render"}, {"text", "recording"}, {"by", "opus"}, {"since", live::nowMs()}, {"fraction", 0.1}});
  host.status["export"] = {{"by", "opus"}, {"fraction", 0.1}, {"startBeat", 0}, {"endBeat", 20}, {"beat", 3}, {"what", "Bateria"}, {"mix", false}};
  host.write();
  f.waitFor([&] { return isSeen(4); });
  CHECK(picture.laneAtWork() == picture.lanes()[4].key);
  CHECK(picture.lanes().size() == 5);  // the same instrument, wherever it is recorded
  // Who looks at something else meanwhile is left there.
  view.setViewPosition(0, 0);
  f.waitUntilRead();
  CHECK(isSeen(0));
}

TEST_CASE("an agent's copy of a song is told from it by its folder", "[ui][live][window]") {
  LiveWindowFixture f;
  const std::int64_t now = live::nowMs();
  const auto keep = [&](long long pid, const char* folder, std::int64_t at) {
    HostFiles host(pid, f.refrao, oneTrack("Refrão", "Violinos", 20), at);
    host.status["keys"] = {std::string("project:d:/") + folder};
    host.status["dir"] = std::string("D:/") + folder;
    host.write();
  };
  keep(11, "refrão", now);
  keep(12, "cópia", now - 60000);
  HostFiles(13, f.violinos, oneTrack("k", "k", 20), now - 120000).write();
  LiveComponent& window = f.openWith("Refrão");
  window.setSize(1240, 780);
  f.waitFor([&] { return f.songChips().chips().size() == 2; });
  CHECK(f.songChips().chips()[0].text == utf8("Refrão (cópia)"));
  CHECK(f.songChips().chips()[1].text == "Samuel");
}

TEST_CASE("an instrument that nobody has recorded is not said to be in a mix that is not there", "[ui][live][hear]") {
  LiveWindowFixture f;
  HostFiles(11, f.violinos, oneTrack("k", "k", 20)).write();
  LiveComponent& window = f.openWith("Samuel");
  f.waitFor([&] { return window.picture().lanes().size() == 1; });
  window.mute("violinos");
  CHECK(window.notice().text() == "Violinos has no recording of its own yet.");
}

TEST_CASE("an instrument that is only in the mix cannot be muted, and that is said", "[ui][live][hear]") {
  LiveWindowFixture f;
  HostFiles(11, f.violinos, oneTrack("k", "k", 20)).write();
  record(f.violinos, "Samuel", 20, true);
  LiveComponent& window = f.openWith("Samuel");
  f.waitFor([&] { return window.picture().lanes().size() == 1; });
  window.mute("violinos");
  CHECK(window.hearing().isAll());
  CHECK(window.notice().key() == "alone");
  CHECK(window.notice().text() == "Violinos has no recording of its own yet: it is only heard within the mix.");
}

TEST_CASE("each song keeps what was muted in it", "[ui][live][hear]") {
  LiveWindowFixture f;
  const std::int64_t now = live::nowMs();
  HostFiles(11, f.violinos, oneTrack("k", "k", 20), now).write();
  HostFiles(12, f.refrao, oneTrack("Refrão", "Violinos", 20), now - 3600000).write();
  record(f.violinos, "Violinos", 20, false, now - 60000, true);
  LiveComponent& window = f.openWith("Samuel");
  f.waitFor([&] { return window.picture().lanes().size() == 1 && window.picture().lanes()[0].isHeard(); });
  window.mute("violinos");
  REQUIRE_FALSE(window.hearing().isAll());
  clickAt(f.songChips(), chipsIn(f.songChips()).at(0));
  REQUIRE(f.shownSong() == "Refrão");
  CHECK(window.hearing().isAll());
  clickAt(f.songChips(), chipsIn(f.songChips()).at(0));
  CHECK_FALSE(window.hearing().isAll());
}

TEST_CASE("live, a recording is heard from its first seconds on, and once", "[ui][live][hear]") {
  LiveWindowFixture f;
  const bool withSong = GENERATE(false, true);
  live::changeSettings([&](live::Settings& settings) {
    settings.sound = true;
    settings.withSong = withSong;
  });
  const std::int64_t now = live::nowMs();
  record(f.violas, "Violas", 20, false, now - 3600000, /*wholePart=*/true);
  record(f.violinos, "Violinos", 20, false, now - 3600000, /*wholePart=*/true);
  LiveComponent& window = f.openWith("Samuel");
  f.waitUntilRead();
  CHECK(f.playing().empty());

  Growing recording;
  recording.add(3, 0.25f);
  HostFiles host(0, f.violinos, oneTrack("k", "Violinos", 20));
  host.running();
  host.status["about"] = "Violinos";
  host.status["log"]["running"].push_back({{"command", "render"}, {"text", "recording"}, {"by", "opus"}, {"since", live::nowMs()}, {"fraction", 0.1}});
  host.status["export"] = {{"by", "opus"},  {"fraction", 0.1}, {"startBeat", 0}, {"endBeat", 20}, {"beat", 3}, {"what", "Violinos"}, {"mix", false},
                           {"alone", true}, {"startSec", 0},   {"seconds", 20},  {"copy", recording.id}};
  host.write();
  f.waitFor([&] { return f.playing() == recording.id; });
  CHECK(window.player().state().label == (withSong ? "Live: Violinos, with the song" : "Live: Violinos"));
  CHECK_FALSE(window.player().state().asked);
  CHECK(f.withSongLamp().isOn() == withSong);
  if (withSong) {
    f.waitFor([&] { return window.player().state().levels.count("violas") != 0; });
    // Not the old one of the same: that is as loud as the violas.
    f.waitFor([&] { return window.player().state().levels["violinos"] > 0.01f; });
    // It is a line of the song like the others.
    window.hearAlone("violinos");
    f.waitFor([&] { return window.player().state().levels["violas"] == 0.0f; });
    CHECK(f.playing() == recording.id);
    window.hearAlone("violinos");
    window.hearAlone("violas");
    f.waitFor([&] { return window.player().state().levels["violinos"] == 0.0f && window.player().state().levels["violas"] > 0.01f; });
    window.hearAll();
  }
  window.mute("violinos");
  f.waitFor([&] { return window.player().state().levels["violinos"] == 0.0f; });
  window.mute("violinos");
  CHECK(window.hearing().isAll());
  CHECK(window.thought().headline() == "Recording Violinos");

  // The finished recording is the same one: it is not played again.
  recording.add(1, 0.25f);
  REQUIRE(recording.finish());
  live::writeObject(live::recordingsDirectory() / (recording.id + ".json"),
                    {{"at", live::nowMs()}, {"by", "opus"}, {"keys", f.violinos.keys}, {"title", "Samuel"}, {"what", "Violinos"}, {"mix", false},
                     {"audio", recording.id + ".wav"}, {"alone", true}, {"startBeat", 0}, {"endBeat", 20}, {"seconds", 4}});
  host.status["log"]["running"] = json::array();
  host.status.erase("export");
  host.write();
  f.waitFor([&] { return window.song()->recordings.size() == 3; });
  CHECK(window.player().state().next.isEmpty());
  f.waitFor([&] { return f.playing().empty(); });
  f.waitUntilRead();
  CHECK(f.playing().empty());
}

TEST_CASE("switched on during a recording, that one is heard and not the last finished one", "[ui][live][hear]") {
  LiveWindowFixture f;
  live::changeSettings([](live::Settings& settings) { settings.sound = false; });
  record(f.violas, "Violas", 20, false, live::nowMs() - 120000, /*wholePart=*/true);
  Growing recording;
  recording.add(3, 0.25f);
  HostFiles host(0, f.violinos, oneTrack("k", "Violinos", 20));
  host.running();
  host.status["log"]["running"].push_back({{"command", "render"}, {"text", "recording"}, {"by", "opus"}, {"since", live::nowMs()}, {"fraction", 0.1}});
  host.status["export"] = {{"by", "opus"},  {"fraction", 0.1}, {"startBeat", 0}, {"endBeat", 20}, {"beat", 3}, {"what", "Violinos"}, {"mix", false},
                           {"alone", true}, {"startSec", 0},   {"seconds", 20},  {"copy", recording.id}};
  host.write();
  LiveComponent& window = f.openWith("Samuel");
  f.waitFor([&] { return !window.song()->doing.empty() && !window.song()->recordings.empty(); });
  f.waitUntilRead();
  CHECK(f.playing().empty());
  f.liveLamp().triggerClick();
  f.waitFor([&] { return f.playing() == recording.id; });
  CHECK(window.player().state().next.isEmpty());

  // Played again by itself it is heard, whatever is muted in the song, and is not called muted.
  window.mute("violinos");
  f.waitFor([&] { return f.only<PlayBar>().label().endsWith("(muted)"); });
  recording.add(1, 0.25f);
  REQUIRE(recording.finish());
  live::writeObject(live::recordingsDirectory() / (recording.id + ".json"),
                    {{"at", live::nowMs()}, {"by", "opus"}, {"keys", f.violinos.keys}, {"title", "Samuel"}, {"what", "Violinos"}, {"mix", false},
                     {"audio", recording.id + ".wav"}, {"alone", true}, {"startBeat", 0}, {"endBeat", 20}, {"seconds", 4}});
  host.status["log"]["running"] = json::array();
  host.status.erase("export");
  host.write();
  f.waitFor([&] { return window.song()->recordings.size() == 2; });
  window.player().stop();
  f.waitFor([&] { return f.playing().empty(); });
  window.listenTo(recording.id);
  f.waitFor([&] { return f.playing() == recording.id && window.player().state().level > 0.01f; });
  CHECK(window.hearing().muted == std::set<std::string>{"violinos"});
  f.waitFor([&] { return f.only<PlayBar>().label() == "Violinos"; });
}

TEST_CASE("a passage of the song that is recorded leaves alone what the human has muted", "[ui][live][hear]") {
  LiveWindowFixture f;
  live::changeSettings([](live::Settings& settings) { settings.sound = true; });
  Mixed mixed(f.live.outside() / "song");
  HostFiles host(11, f.violinos, mixed.project);
  host.status["part"] = "";
  host.status["dir"] = files::toUtf8(mixed.folder);
  host.running().write();
  LiveComponent& window = f.openWith("Samuel");
  f.waitFor([&] { return window.picture().lanes().size() == 5 && window.picture().lanes()[1].isHeard(); });
  const bool solo = GENERATE(false, true);
  const std::set<std::string> violas = {"violas"};
  solo ? window.hearAlone("violas") : window.mute("violas");
  Growing recording;
  recording.add(3, 0.25f);
  makes(host, recording, "Violinos, Violas and 3 more", {"Violinos", "Violas", "Baixo", "Bateria", "Piano"}, 4, 12, {{"ofSong", true}});
  f.waitFor([&] { return f.playing() == recording.id && window.player().state().level > 0.01f; });
  CHECK((solo ? window.hearing().soloed : window.hearing().muted) == violas);
  CHECK((solo ? window.hearing().muted : window.hearing().soloed).empty());
  f.waitFor([&] { return f.only<PlayBar>().label() == "Live: the song"; });  // not muted
  // It is of no line, so a click is for the song.
  window.hearAll();
  window.mute("piano");
  CHECK(window.hearing().muted == std::set<std::string>{"piano"});
  CHECK(window.player().state().level > 0.01f);
}

TEST_CASE("a section that is recorded as one is silent only when all of it is muted", "[ui][live][hear]") {
  LiveWindowFixture f;
  live::changeSettings([](live::Settings& settings) { settings.sound = true; });
  const live::Identity strings = live::identityFromNames("ni-samuel-cordas", {});
  HostFiles host(0, strings, section("Cordas", {"Violinos", "Violas"}, 20));
  host.running().write();
  for (const char* name : {"Violinos", "Violas"}) {
    const fs::path file = live::recordingsDirectory() / (record(strings, name, 20, false, live::nowMs() - 60000, true) + ".json");
    json take = live::readObject(file);
    take["part"] = "Cordas";
    live::writeObject(file, take);
  }
  LiveComponent& window = f.openWith("Samuel");
  f.waitFor([&] { return window.picture().lanes().size() == 2 && window.song()->recordings.size() == 2; });
  window.mute("cordas: violas");
  Growing recording;
  recording.add(5, 0.25f);
  makes(host, recording, "Cordas", {"Violinos", "Violas"});
  f.waitFor([&] { return f.playing() == recording.id && window.player().state().level > 0.01f; });
  CHECK(window.hearing().muted == std::set<std::string>{"cordas: violas"});
  window.mute("cordas: violinos");
  CHECK(window.hearing().muted == std::set<std::string>{"cordas: violinos", "cordas: violas"});
  f.waitFor([&] { return f.only<PlayBar>().label().endsWith("(muted)"); });
  window.mute("cordas: violas");
  CHECK(window.hearing().isAll());
  f.waitFor([&] { return !f.only<PlayBar>().label().endsWith("(muted)"); });
}

TEST_CASE("another recording that is finished does not take the place of the one being made", "[ui][live][hear]") {
  LiveWindowFixture f;
  live::changeSettings([](live::Settings& settings) { settings.sound = true; });
  HostFiles host(0, f.violinos, oneTrack("k", "Violinos", 20));
  host.running().write();
  LiveComponent& window = f.openWith("Samuel");
  f.waitUntilRead();
  Growing recording;
  recording.add(3, 0.25f);
  makes(host, recording, "Violinos", {"Violinos"});
  f.waitFor([&] { return f.playing() == recording.id; });
  record(f.violas, "Violas", 4, false, live::nowMs(), true);
  f.waitFor([&] { return window.song()->recordings.size() == 1; });
  CHECK(window.player().state().next.isEmpty());
  CHECK(f.playing() == recording.id);
}

TEST_CASE("a recording of a song that has just been chosen is heard with that song", "[ui][live][hear]") {
  LiveWindowFixture f;
  live::changeSettings([](live::Settings& settings) { settings.sound = settings.withSong = true; });
  // Its other instruments are known only once its project has been read.
  Mixed mixed(f.live.outside() / "song");
  HostFiles host(11, f.violinos, mixed.project, live::nowMs() - 3600000);
  host.status["part"] = "";
  host.status["dir"] = files::toUtf8(mixed.folder);
  host.write();
  Growing recording;
  recording.add(3, 0.25f);
  HostFiles violas(12, f.violas, oneTrack("k", "k", 20));
  violas.status["part"] = "Violas";
  HostFiles(13, f.refrao, oneTrack("Refrão", "Violinos", 20)).write();
  LiveComponent& window = f.openWith("Refrão");
  window.messageField().setText("Mais suave");  // they are at this one
  makes(violas, recording, "Violas", {"k"});
  f.waitFor([&] { return !chipsIn(f.songChips()).empty(); });
  f.waitUntilRead();
  REQUIRE(f.shownSong() == "Refrão");
  CHECK(f.playing().empty());
  window.messageField().clear();
  clickAt(f.songChips(), chipsIn(f.songChips()).at(0));
  f.waitFor([&] { return f.playing() == recording.id && window.player().state().length > 0; });
  f.waitFor([&] { return window.player().state().levels["piano"] > 0.01f; });
  CHECK(window.player().state().levels.count("violas") == 1);
}

TEST_CASE("the song joins a recording that is heard, and leaves it, also when that is finished by now", "[ui][live][hear]") {
  LiveWindowFixture f;
  live::changeSettings([](live::Settings& settings) { settings.sound = true; });
  record(f.violas, "Violas", 20, false, live::nowMs() - 60000, true);
  HostFiles host(0, f.violinos, oneTrack("k", "Violinos", 20));
  host.running().write();
  LiveComponent& window = f.openWith("Samuel");
  f.waitFor([&] { return window.picture().lanes().size() == 2 && window.picture().lanes()[1].isHeard(); });
  Growing recording;
  recording.add(20, 0.25f);
  makes(host, recording, "Violinos", {"Violinos"});
  f.waitFor([&] { return f.playing() == recording.id && window.player().state().position > 1.5; });
  if (GENERATE(false, true)) {
    finishes(host, recording, f.violinos, "Violinos", 20);
    f.waitFor([&] { return window.song()->doing.empty() && window.song()->findTake(recording.id) != nullptr; });
  }
  for (const bool with : {true, false}) {
    INFO(with);
    const double before = window.player().state().position;
    window.setWithSong(with);
    f.waitFor([&] { return window.player().state().levels.count("violas") == (with ? 1 : 0) && window.player().state().level > 0.01f; });
    CHECK(f.playing() == recording.id);
    CHECK_FALSE(window.player().state().asked);
    CHECK(window.player().state().position >= before);
    f.waitFor([&] { return f.only<PlayBar>().label() == (with ? "Live: Violinos, with the song" : "Live: Violinos"); });
  }
}

TEST_CASE("a recording that waits begins as the human wants it by then", "[ui][live][hear]") {
  LiveWindowFixture f;
  live::changeSettings([](live::Settings& settings) { settings.sound = true; });
  record(f.violas, "Violas", 20, false, live::nowMs() - 60000, true);
  const std::string mix = record(f.violinos, "Samuel", 20, true, live::nowMs() - 50000);
  HostFiles host(0, f.violinos, oneTrack("k", "Violinos", 20), live::nowMs() - 3600000);
  host.running().write();
  LiveComponent& window = f.openWith("Samuel");
  f.waitFor([&] { return window.picture().lanes().size() == 2 && window.song()->mixes.size() == 1 && window.picture().lanes()[1].isHeard(); });
  window.listenTo(mix);
  f.waitFor([&] { return f.playing() == mix && window.player().state().length > 0; });
  Growing recording;
  recording.add(20, 0.25f);
  makes(host, recording, "Violinos", {"Violinos"});
  f.waitFor([&] { return window.player().state().next == "Live: Violinos"; });
  window.setWithSong(true);
  CHECK(f.playing() == mix);
  CHECK(window.player().state().next == "Live: Violinos, with the song");
  window.player().next();
  f.waitFor([&] { return f.playing() == recording.id && window.player().state().levels["violas"] > 0.01f; });
}

TEST_CASE("a recording that was given up is heard to where it came", "[ui][live][hear]") {
  LiveWindowFixture f;
  live::changeSettings([](live::Settings& settings) { settings.sound = true; });
  record(f.violas, "Violas", 20, false, live::nowMs() - 60000, true);
  HostFiles host(0, f.violinos, oneTrack("k", "Violinos", 20));
  host.running().write();
  LiveComponent& window = f.openWith("Samuel");
  Growing recording;
  recording.add(20, 0.25f);
  makes(host, recording, "Violinos", {"Violinos"});
  f.waitFor([&] { return f.playing() == recording.id && window.player().state().length > 0; });
  fs::remove(recording.part);
  host.status["log"]["running"] = json::array();
  host.status.erase("export");
  host.write();
  f.waitFor([&] { return window.song()->doing.empty(); });
  window.setWithSong(true);
  CHECK(window.player().state().label == "Live: Violinos");
  CHECK(f.playing() == recording.id);
}

TEST_CASE("Live that is switched on again plays the recording that was made meanwhile", "[ui][live][hear]") {
  LiveWindowFixture f;
  live::changeSettings([](live::Settings& settings) { settings.sound = true; });
  HostFiles host(0, f.violinos, oneTrack("k", "Violinos", 20));
  host.running().write();
  LiveComponent& window = f.openWith("Samuel");
  Growing recording;
  recording.add(20, 0.25f);
  makes(host, recording, "Violinos", {"Violinos"});
  f.waitFor([&] { return f.playing() == recording.id && window.player().state().length > 0; });
  window.setRecordingsHeard(false);
  f.waitFor([&] { return f.playing().empty(); });
  finishes(host, recording, f.violinos, "Violinos", 20);
  f.waitFor([&] { return window.song()->doing.empty() && window.song()->findTake(recording.id) != nullptr; });
  window.setRecordingsHeard(true);
  f.waitFor([&] { return f.playing() == recording.id; });
}

TEST_CASE("the strip names the mix that plays, not the one that has come since", "[ui][live][hear]") {
  LiveWindowFixture f;
  const std::int64_t hourAgo = live::nowMs() - 3600000;
  HostFiles(11, f.violinos, oneTrack("k", "k", 20)).write();
  const std::string first = record(f.violinos, "Samuel", 20, true, hourAgo);
  LiveComponent& window = f.openWith("Samuel");
  f.waitFor([&] { return window.song()->mixes.size() == 1; });
  window.listen();
  f.waitFor([&] { return f.playing() == first; });
  const std::int64_t now = live::nowMs();
  record(f.violinos, "Samuel", 20, true, now);
  f.waitFor([&] { return window.song()->mixes.size() == 2; });
  f.waitUntilRead();
  CHECK(f.playing() == first);
  CHECK(window.strip().detail() == "Mix of " + clockText(hourAgo));
  window.listen();
  f.waitFor([&] { return f.playing().empty(); });
  f.waitFor([&] { return window.strip().detail() == "Mix of " + clockText(now); });
}

TEST_CASE("what is heard alone is not when the parts that play do not have it", "[ui][live][hear]") {
  LiveWindowFixture f;
  Mixed mixed(f.live.outside() / "song");
  HostFiles host(11, f.violinos, mixed.project, live::nowMs() - 200000);
  host.status["part"] = "";
  host.status["dir"] = files::toUtf8(mixed.folder);
  host.write();
  const std::string mix = record(f.violinos, "Samuel", 20, true, live::nowMs() - 100000);
  record(f.violinos, "Violinos", 20, false, live::nowMs() - 60000, true);
  record(f.violas, "Violas", 20, false, live::nowMs() - 50000, true);
  LiveComponent& window = f.openWith("Samuel");
  f.waitFor([&] { return window.picture().lanes().size() == 5 && window.song()->recordings.size() == 2 && window.picture().lanes()[3].isHeard(); });
  window.hearAlone("baixo");
  REQUIRE(window.hearing().soloed == std::set<std::string>{"baixo"});
  window.listen();
  f.waitFor([&] { return f.playing() == mix && window.player().state().length > 0; });
  f.waitForButton("Hear the parts together");
  f.press("Hear the parts together");
  f.waitFor([&] { return f.playing() == "parts" && window.player().state().length > 0; });
  CHECK(window.hearing().isAll());
  CHECK(window.notice().text() == "Baixo is not in what is heard here.");
  CHECK(window.strip().detail() == "2 parts together");
  window.hearAlone("violas");
  f.waitFor([&] { return window.player().state().levels["violas"] > 0.01f && window.player().state().levels["violinos"] == 0.0f; });
  // Nor does it bring the old tracks of the project back.
  window.hearAlone("baixo");
  CHECK(window.notice().text() == "Baixo is not in what is heard here.");
  CHECK(window.hearing().soloed == std::set<std::string>{"violas"});
  CHECK(window.player().state().levels.count("piano") == 0);
}

TEST_CASE("why an instrument cannot be muted is said as it is", "[ui][live][hear]") {
  LiveWindowFixture f;
  Project project = section("Samuel", {"Violinos", "Violas", "Piano", "Baixo"}, 20);
  project.tracks[0].mute = true;
  HostFiles(11, f.violinos, project).write();
  record(f.violinos, "Violinos", 20, false, live::nowMs() - 60000, true);
  record(f.violas, "Violas", 2, false, live::nowMs() - 50000);
  record(f.violinos, "Samuel", 20, true, live::nowMs() - 40000);
  LiveComponent& window = f.openWith("Samuel");
  f.waitFor([&] { return window.picture().lanes().size() == 4 && window.song()->recordings.size() == 2; });
  window.mute("violinos");
  CHECK(window.notice().text() == "Violinos is muted in the project, so it is not in the song now.");
  window.mute("violas");
  CHECK(window.notice().text() == "Violas has only some bars recorded so far: mute and solo do not work for it in the song yet.");
  window.mute("piano");
  CHECK(window.notice().text() == "Piano has no recording of its own yet: it is only heard within the mix.");
  CHECK(window.hearing().isAll());
}

TEST_CASE("a recording that plays by itself is not the song", "[ui][live][hear]") {
  LiveWindowFixture f;
  const std::string only = record(f.violinos, "Violinos", 20, false, live::nowMs() - 60000, true);
  LiveComponent& window = f.openWith("Samuel");
  f.waitFor([&] { return window.picture().lanes().size() == 1; });
  // The only one is the song when that is asked for, and then has a line.
  window.listen();
  f.waitFor([&] { return f.playing() == only; });
  window.mute("violinos");
  f.waitFor([&] { return window.player().state().levels["violinos"] == 0.0f; });
  window.hearAll();
  window.listen();
  f.waitFor([&] { return f.playing().empty(); });
  window.listenToLine("violinos");
  f.waitFor([&] { return f.playing() == only; });
  window.mute("violinos");
  CHECK(window.notice().key() == "single");
  window.hearAll();
  window.player().stop();
  f.waitFor([&] { return f.playing().empty(); });

  // A click in the song goes to that place of the song, whatever short thing plays.
  const std::string mix = record(f.violinos, "Samuel", 20, true, live::nowMs() - 50000);
  const std::string bars = record(f.violinos, "Violinos", 2, false, live::nowMs() - 40000);
  f.waitFor([&] { return window.song()->mixes.size() == 1 && window.song()->recordings.size() == 2; });
  window.listenTo(bars);
  f.waitFor([&] { return f.playing() == bars && window.player().state().length > 0; });
  window.listenFrom(12);
  f.waitFor([&] { return f.playing() == mix && window.player().state().length > 0; });
  CHECK(window.player().state().position == Approx(12).margin(1.0));
}

TEST_CASE("a few bars that were tried out are not the song when its audio is there", "[ui][live][hear]") {
  LiveWindowFixture f;
  Mixed mixed(f.live.outside() / "song");
  HostFiles host(11, f.violinos, mixed.project, live::nowMs() - 60000);
  host.status["part"] = "";
  host.status["dir"] = files::toUtf8(mixed.folder);
  host.write();
  record(f.violinos, "Samuel, bars 1-2", 4, false, live::nowMs() - 50000);
  LiveComponent& window = f.openWith("Samuel");
  f.waitFor([&] { return window.picture().lanes().size() == 5 && window.song()->recordings.size() == 1; });
  window.listen();
  f.waitFor([&] { return f.playing() == "parts" && window.player().state().length > 0; });
  CHECK(window.player().state().label == "5 instruments together");
  CHECK(window.player().state().length == Approx(20).margin(0.1));
}

TEST_CASE("an agent can let the human hear single instruments", "[ui][live][hear]") {
  LiveWindowFixture f;
  const std::int64_t now = live::nowMs();
  HostFiles(11, f.violinos, oneTrack("k", "k", 20)).write();
  record(f.violinos, "Violinos", 20, false, now - 60000, true);
  record(f.violas, "Violas", 20, false, now - 50000, true);
  LiveComponent& window = f.openWith("Samuel");
  f.waitFor([&] { return window.picture().lanes().size() == 2; });
  live::request({{"do", "listen"}, {"keys", f.violinos.keys}, {"only", {"VIOLAS"}}});
  f.waitFor([&] { return f.playing() == "parts"; });
  CHECK(window.hearing().soloed == std::set<std::string>{"violas"});
  live::request({{"do", "listen"}, {"keys", f.violinos.keys}, {"without", {"Violas"}}});
  f.waitFor([&] { return !window.hearing().muted.empty(); });
  CHECK(window.hearing().soloed.empty());
  live::request({{"do", "listen"}, {"keys", f.violinos.keys}});
  f.waitFor([&] { return window.hearing().isAll(); });
}

TEST_CASE("an agent that means no instrument of the song does not let all of it be heard", "[ui][live][hear]") {
  LiveWindowFixture f;
  const std::int64_t now = live::nowMs();
  HostFiles(11, f.violinos, oneTrack("k", "k", 20)).write();
  HostFiles(12, live::identityFromNames("ni-samuel-oboe", {}), oneTrack("k", "k", 20)).write();
  record(f.violinos, "Violinos", 20, false, now - 60000, true);
  record(f.violas, "Violas", 20, false, now - 50000, true);
  LiveComponent& window = f.openWith("Samuel");
  f.waitFor([&] { return window.picture().lanes().size() == 3; });
  window.mute("violinos");
  live::request({{"do", "listen"}, {"keys", f.violinos.keys}, {"only", {"Violaz"}}});
  f.waitFor([&] { return window.notice().key() == "unknown"; });
  CHECK(window.notice().text() == "This song has no instrument called Violaz.");
  CHECK(f.playing().empty());
  CHECK(window.hearing().muted == std::set<std::string>{"violinos"});  // as the human left it
  live::request({{"do", "listen"}, {"keys", f.violinos.keys}, {"only", {"Oboe"}}});
  f.waitFor([&] { return window.notice().key() == "alone"; });
  CHECK(f.playing().empty());
  // Of several names those that there are.
  live::request({{"do", "listen"}, {"keys", f.violinos.keys}, {"only", {"Violas", "Violaz"}}});
  f.waitFor([&] { return f.playing() == "parts"; });
  CHECK(window.hearing().soloed == std::set<std::string>{"violas"});
  CHECK(window.notice().key() == "unknown");
}

TEST_CASE("an agent lets single instruments of a song be heard that is not shown yet", "[ui][live][hear]") {
  LiveWindowFixture f;
  Mixed mixed(f.live.outside() / "song");
  HostFiles host(11, f.violinos, mixed.project, live::nowMs() - 3600000);
  host.status["part"] = "";
  host.status["dir"] = files::toUtf8(mixed.folder);
  host.write();
  HostFiles(12, f.refrao, oneTrack("Refrão", "Violinos", 20)).write();
  LiveComponent& window = f.openWith("Refrão");
  // Its instruments are known only once its project has been read.
  live::request({{"do", "listen"}, {"keys", f.violinos.keys}, {"only", {"Baixo"}}});
  f.waitFor([&] { return f.playing() == "parts" && window.player().state().levels["baixo"] > 0.01f; });
  CHECK(f.shownSong() == "Samuel");
  CHECK(window.hearing().soloed == std::set<std::string>{"baixo"});
  CHECK(window.player().state().levels["violas"] == 0.0f);
}

TEST_CASE("the instruments of a section that has one recording are muted together", "[ui][live][hear]") {
  LiveWindowFixture f;
  const live::Identity strings = live::identityFromNames("ni-samuel-cordas", {});
  HostFiles(11, strings, section("Cordas", {"Violinos", "Violas"}, 20)).write();
  handOver(strings, "Cordas", writeSound(f.live.outside() / "cordas.wav", 20, steady(0.2f), 1, 8000));
  handOver(strings, "Piano", writeSound(f.live.outside() / "piano.wav", 20, steady(0.1f), 1, 8000));
  LiveComponent& window = f.openWith("Samuel");
  f.waitFor([&] { return window.picture().lanes().size() == 3 && window.song()->parts.size() == 2; });
  window.mute("cordas: violas");
  CHECK(window.hearing().muted == std::set<std::string>{"cordas: violinos", "cordas: violas"});
  CHECK(window.strip().detail() == "without Cordas");
  window.listen();
  f.waitFor([&] { return window.player().state().levels["piano"] > 0.01f; });
  CHECK(window.player().state().levels["cordas: violinos"] == 0.0f);
  window.mute("cordas: violinos");
  CHECK(window.hearing().isAll());
  f.waitFor([&] { return window.player().state().levels["cordas: violinos"] > 0.01f; });
  window.listenToLine("cordas: violas");
  f.waitFor([&] { return window.player().state().label == "Cordas"; });
}

TEST_CASE("one that is muted stays so when its section is recorded as one", "[ui][live][hear]") {
  LiveWindowFixture f;
  const live::Identity strings = live::identityFromNames("ni-samuel-cordas", {});
  HostFiles(11, strings, section("Cordas", {"Violinos", "Violas"}, 32)).write();
  for (const char* name : {"Violinos", "Violas"}) {
    const fs::path file = live::recordingsDirectory() / (record(strings, name, 32, false, live::nowMs() - 60000, true) + ".json");
    json take = live::readObject(file);
    take["part"] = "Cordas";
    live::writeObject(file, take);
  }
  LiveComponent& window = f.openWith("Samuel");
  f.waitFor([&] { return window.picture().lanes().size() == 2 && window.song()->recordings.size() == 2; });
  window.mute("cordas: violas");
  REQUIRE(window.hearing().muted == std::set<std::string>{"cordas: violas"});
  handOver(strings, "Cordas", writeSound(f.live.outside() / "cordas.wav", 32, steady(0.2f), 1, 8000));
  handOver(strings, "Piano", writeSound(f.live.outside() / "piano.wav", 32, steady(0.1f), 1, 8000));
  f.waitFor([&] { return window.song()->parts.size() == 2; });
  window.listen();
  CHECK(window.hearing().muted == std::set<std::string>{"cordas: violinos", "cordas: violas"});
  f.waitFor([&] { return window.player().state().levels["piano"] > 0.01f; });
  CHECK(window.player().state().levels["cordas: violinos"] == 0.0f);
}

TEST_CASE("an instrument that was recorded since the song began can be heard alone in it", "[ui][live][hear]") {
  LiveWindowFixture f;
  const std::int64_t now = live::nowMs();
  record(f.violinos, "Violinos", 20, false, now - 60000, true);
  record(f.violinos, "Piano", 20, false, now - 60000, true);
  LiveComponent& window = f.openWith("Samuel");
  f.waitFor([&] { return window.picture().lanes().size() == 2; });
  window.listenFrom(8);
  f.waitFor([&] { return f.playing() == "parts" && window.player().state().length > 0; });
  record(f.violas, "Violas", 20, false, live::nowMs() - 30000, true);
  f.waitFor([&] { return window.picture().lanes().size() == 3; });
  window.hearAlone("violas");
  f.waitFor([&] { return window.player().state().levels["violas"] > 0.01f; });
  CHECK(window.player().state().levels["violinos"] == 0.0f);
  CHECK(window.player().state().position > 7.9);  // from where it was
  CHECK(window.player().state().position < 14);

  // One recording by itself is not the song.
  window.hearAll();
  window.listenToLine("piano");
  f.waitFor([&] { return window.player().state().label == "Piano"; });
  window.hearAlone("violinos");
  CHECK(window.notice().key() == "single");
  f.press("Hear the song");
  f.waitFor([&] { return f.playing() == "parts" && window.player().state().levels["violinos"] > 0.01f; });
}

TEST_CASE("what is muted stays when the song gets another first name", "[ui][live][hear]") {
  LiveWindowFixture f;
  const std::int64_t now = live::nowMs();
  record(f.violinos, "Violinos", 20, false, now - 60000, true);
  HostFiles first(11, f.violinos, oneTrack("k", "k", 20), now - 50000);
  first.status["keys"] = {"project:d:/violinos", f.violinos.keys.front()};
  first.write();
  LiveComponent& window = f.openWith("Samuel");
  f.waitFor([&] { return window.picture().lanes().size() == 1 && window.picture().lanes()[0].isHeard(); });
  window.mute("violinos");
  const std::string before = window.song()->keys.front();
  HostFiles second(12, f.violas, oneTrack("k", "k", 20), now - 55000);
  second.status["keys"] = {"project:d:/violas", f.violinos.keys.front()};
  second.write();
  f.waitFor([&] { return window.picture().lanes().size() == 2; });
  first.status["keys"] = {f.violinos.keys.front()};
  first.write();
  f.waitFor([&] { return window.song()->keys.front() != before; });
  CHECK(window.hearing().muted == std::set<std::string>{"violinos"});
  CHECK(window.strip().detail() == "without Violinos");
}

TEST_CASE("the song is the version of now when that is newer than the agent's mix", "[ui][live][hear]") {
  LiveWindowFixture f;
  const std::int64_t now = live::nowMs();
  const Project project = section("Samuel", {"Violinos", "Violas"}, 20);
  HostFiles host(11, f.violinos, project, now - 60000);
  host.status["part"] = "";
  host.status["dir"] = "D:/Musicas/Samuel";
  host.write();
  const std::string mix = record(f.violinos, "Samuel", 20, true, now - 50000);
  LiveComponent& window = f.openWith("Samuel");
  f.waitFor([&] { return window.picture().lanes().size() == 2 && window.song()->mixes.size() == 1; });
  window.listen();
  f.waitFor([&] { return f.playing() == mix; });
  LiveComponent::Rendered ready{takeOf("now", writeSound(f.live.outside() / "now.wav", 20, steady(0.2f), 1, 8000)), f.violinos.keys, 11, 1};
  for (const Track& track : project.tracks) {
    ready.tracks[track.id] = takeOf("now:" + track.id, writeSound(f.live.outside() / (track.id + ".wav"), 20, steady(0.1f), 1, 8000), Kind::Part);
    ready.tracks[track.id].alone = true;
    ready.names[track.id] = track.name;
  }
  ready.directory = "D:/Musicas/Samuel";
  CHECK(window.lacksInstruments());
  window.rendered(ready);
  CHECK(window.lacksInstruments());  // the next version will need them too
  REQUIRE(window.notice().key() == "ready");
  f.press("Hear it");
  f.waitFor([&] { return f.playing() == "now"; });
  // It is the song: with its instruments.
  window.hearAlone("violas");
  f.waitFor([&] { return window.player().state().parts && window.player().state().levels["violas"] > 0.01f; });
  CHECK(window.player().state().levels["violinos"] == 0.0f);
  CHECK(f.playing() == "now");
  window.listen();
  f.waitFor([&] { return f.playing().empty(); });
  window.listenFrom(4);
  f.waitFor([&] { return f.playing() == "now" && window.player().state().parts; });

  // The next version is ready while this one plays, which has them all the same.
  LiveComponent::Rendered next = ready;
  next.take.id = "next";
  next.tracks.clear();
  window.rendered(next);
  window.hearAlone("violas");
  CHECK(window.hearing().isAll());
  window.mute("violas");
  CHECK(window.hearing().muted == std::set<std::string>{"violas"});
  CHECK(f.playing() == "now");
  f.waitFor([&] { return window.player().state().levels["violinos"] > 0.01f && window.player().state().levels["violas"] == 0.0f; });
  window.player().stop();
  f.waitFor([&] { return f.playing().empty(); });
  // The agent opens the project again, in another host: it is the same song.
  window.rendered(ready);
  f.waitFor([&] { return f.playing() == "now"; });
  window.player().stop();
  std::error_code ec;
  fs::remove(live::directory() / "hosts" / "11.json", ec);
  host.status["pid"] = 12;
  host.write();
  f.waitFor([&] { return !window.picture().lanes().empty() && window.picture().lanes()[0].sources.at(0).pid == 12; });
  window.hearAll();
  window.mute("violas");
  CHECK(window.hearing().muted == std::set<std::string>{"violas"});

  // It puts the song together anew there: the same ids are of other tracks now.
  window.hearAll();
  host.status["number"] = 2;
  host.project = section("Samuel", {"Piano", "Violinos"}, 20);
  host.write();
  f.waitFor([&] { return window.picture().song().find("piano") != nullptr; });
  window.listen();
  f.waitFor([&] { return f.playing() == "now" && window.player().state().length > 0; });
  window.mute("piano");
  CHECK(window.hearing().isAll());
  window.mute("violinos");  // t2 now, and was t1
  CHECK(window.hearing().isAll());
  window.player().stop();
  f.waitFor([&] { return f.playing().empty(); });

  // The mix of before has none of them by themselves: nothing says that it had.
  window.listenTo(mix);
  f.waitFor([&] { return f.playing() == mix; });
  CHECK(window.hearing().isAll());
  CHECK(window.notice().key() == "alone");
}

TEST_CASE("the arrow of an instrument plays it although another song has one of that name", "[ui][live][hear]") {
  LiveWindowFixture f;
  Mixed first(f.live.outside() / "one");
  Mixed second(f.live.outside() / "two");
  second.project.name = "Refrão";
  const auto keep = [&](long long pid, const live::Identity& who, const Mixed& mixed, std::int64_t at) {
    HostFiles host(pid, who, mixed.project, at);
    host.status["part"] = "";
    host.status["dir"] = files::toUtf8(mixed.folder);
    host.write();
  };
  keep(11, f.violinos, first, live::nowMs());
  keep(12, f.refrao, second, live::nowMs() - 3600000);
  LiveComponent& window = f.openWith("Samuel");
  f.waitFor([&] { return window.picture().lanes().size() == 5; });
  window.listenToLine("violas");
  f.waitFor([&] { return f.playing() == "track:violas"; });
  clickAt(f.songChips(), chipsIn(f.songChips()).at(0));
  f.waitFor([&] { return f.shownSong() == "Refrão" && window.picture().lanes().size() == 5; });
  window.listenToLine("violas");
  f.waitFor([&] { return window.player().state().song == window.song()->keys; });
  CHECK(f.playing() == "track:violas");
}

TEST_CASE("the audio of a project is found as soon as its media folder is known", "[ui][live][track]") {
  LiveWindowFixture f;
  Mixed mixed(f.live.outside() / "media");
  HostFiles host(11, f.violinos, mixed.project);
  host.status["part"] = "";
  host.status["dir"] = files::toUtf8(f.live.outside() / "song");
  host.write();
  LiveComponent& window = f.openWith("Samuel");
  f.waitFor([&] { return window.picture().lanes().size() == 5; });
  CHECK_FALSE(window.picture().lanes()[0].isHeard());
  host.status["media"] = files::toUtf8(mixed.folder);
  writeHost(host.status);  // the project is what it was
  f.waitFor([&] { return window.picture().lanes().size() == 5 && window.picture().lanes()[0].isHeard(); });
}

TEST_CASE("the audio of a project of a host that does not say where it is", "[ui][live][track]") {
  LiveWindowFixture f;
  // As a host of 0.4.0 left it.
  const fs::path root = f.live.outside() / "root";
  Mixed mixed(root / "samuel-1a2b");
  mixed.project.media = "samuel-1a2b";
  media::configureRoot(root);
  HostFiles host(11, f.violinos, mixed.project, live::nowMs() - 60000);
  host.status["part"] = "";
  host.status["dir"] = files::toUtf8(f.live.outside() / "song");
  host.write();
  LiveComponent& window = f.openWith("Samuel");
  const bool found = soon([&] { return window.picture().lanes().size() == 5 && window.picture().lanes()[0].isHeard(); });
  media::configureRoot({});
  CHECK(found);
}

TEST_CASE("what an earlier version does not write into the settings stays as it is", "[ui][live][window]") {
  LiveWindowFixture f;
  LiveComponent& window = f.openWith("");
  window.setWithSong(true);
  REQUIRE(live::settings().withSong);
  json before = live::readObject(live::directory() / "settings.json");
  before.erase("withSong");
  before["onTop"] = true;
  live::writeObject(live::directory() / "settings.json", before);
  f.waitFor([&] { return !f.onTop.empty(); });
  CHECK(f.withSongLamp().isOn());
  // Nor by what an agent changes then.
  live::changeSettings([](live::Settings& settings) { settings.onTop = false; });
  f.waitFor([&] { return f.onTop.size() == 2; });
  CHECK(f.withSongLamp().isOn());
  window.setRecordingsHeard(true);  // and is written down again
  CHECK(live::settings().withSong);
}
