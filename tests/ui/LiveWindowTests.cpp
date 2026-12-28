#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <typeinfo>

#include <juce_audio_formats/juce_audio_formats.h>
#include <catch2/catch_approx.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "UiTestSupport.h"
#include "core/LiveTestSupport.h"
#include "core/Version.h"
#include "core/live/LiveView.h"
#include "core/live/Messages.h"
#include "core/live/RecordingWriter.h"
#include "core/live/Said.h"
#include "core/model/ProjectJson.h"
#include "core/rpc/RpcServer.h"
#include "core/session/ProjectFolder.h"
#include "ui/Theme.h"
#include "ui/live/LiveComponent.h"
#include "ui/util/UiSettings.h"

// MaxDaw Live, the window in which the human follows the agents at work: what it plays, what
// it shows, and what it tells them. The agents are files in a live folder here, as their hosts
// write them (core/live/HostLink.cpp); nothing is seen on a screen or heard.

using namespace maxdaw;
using namespace maxdaw::test;
using namespace maxdaw::ui;
using Catch::Approx;

namespace fs = std::filesystem;

namespace {

using Kind = live::Take::Kind;

struct LiveUi {
  WindowFixture::OwnDesktop ownDesktop;
  juce::ScopedJuceInitialiser_GUI gui;
  LiveScope live;
};

juce::String utf8(const char* text) {
  return juce::String::fromUTF8(text);
}

// --- sound ---

using Wave = std::function<float(double seconds, int channel)>;

Wave steady(float level) {
  return [level](double, int) { return level; };
}

fs::path writeSound(const fs::path& file, double seconds, const Wave& wave, int channels = 1,
                    double rate = 48000) {
  files::createDirectories(file.parent_path());
  std::unique_ptr<juce::OutputStream> stream =
      juce::File(toJuce(files::toUtf8(file))).createOutputStream();
  auto writer = juce::WavAudioFormat().createWriterFor(stream, juce::AudioFormatWriterOptions()
                                                                   .withSampleRate(rate)
                                                                   .withNumChannels(channels)
                                                                   .withBitsPerSample(16));
  REQUIRE(writer != nullptr);
  juce::AudioBuffer<float> sound(channels, static_cast<int>(std::lround(seconds * rate)));
  for (int channel = 0; channel < channels; ++channel)
    for (int i = 0; i < sound.getNumSamples(); ++i)
      sound.setSample(channel, i, wave(i / rate, channel));
  REQUIRE(writer->writeFromAudioSampleBuffer(sound, 0, sound.getNumSamples()));
  return file;
}

live::Take takeOf(const std::string& id, const fs::path& file, Kind kind = Kind::Mix) {
  live::Take take;
  take.kind = kind;
  take.id = id;
  take.what = id;
  take.at = live::nowMs();
  take.file = file;
  return take;
}

TakePlayer::Item itemOf(const live::Take& take) {
  return {take.id, toJuce("the " + take.what), {take}, true};
}

// A player and what its sound device would get.
struct Ear {
  static constexpr int kBlock = 480;

  TakePlayer player{false};
  std::vector<float> left;
  std::vector<float> right;
  std::vector<std::string> ids;  // of all that was played, in turn

  void listen() {
    float l[kBlock];
    float r[kBlock];
    float* const channels[] = {l, r};
    const double before = player.state().position;
    player.pull(channels, 2, kBlock);
    const TakePlayer::State state = player.state();
    if (!state.id.empty() && (ids.empty() || ids.back() != state.id)) ids.push_back(state.id);
    // The file is read by a thread of its own: a block can be there in part, or not yet.
    const auto count =
        std::clamp<long>(std::lround((state.position - before) * TakePlayer::kRate), 0, kBlock);
    left.insert(left.end(), l, l + count);
    right.insert(right.end(), r, r + count);
  }
  void until(const std::function<bool()>& done,
             std::source_location from = std::source_location::current()) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!done()) {
      if (std::chrono::steady_clock::now() > deadline)
        FAIL("what line " << from.line() << " listens for did not happen");
      const std::size_t before = left.size();
      listen();
      if (left.size() == before) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  }
  void untilPlaying(const std::string& id,
                    std::source_location from = std::source_location::current()) {
    INFO(id);
    until([&] { return player.state().id == id && player.state().length > 0; }, from);
  }
  void untilSilent(std::source_location from = std::source_location::current()) {
    until([&] { return player.state().id.empty(); }, from);
  }
  // The next `seconds` of sound, and nothing of what was before.
  void hear(double seconds, std::source_location from = std::source_location::current()) {
    left.clear();
    right.clear();
    until([&] { return static_cast<double>(left.size()) >= seconds * TakePlayer::kRate; }, from);
  }
  float at(double seconds) const {
    return left.at(static_cast<std::size_t>(seconds * TakePlayer::kRate));
  }
  float rightAt(double seconds) const {
    return right.at(static_cast<std::size_t>(seconds * TakePlayer::kRate));
  }
};

// --- the mouse ---

juce::MouseEvent mouseAt(juce::Component& target, juce::Point<int> at, juce::Point<int> pressed) {
  return {juce::Desktop::getInstance().getMainMouseSource(),
          at.toFloat(),
          juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),
          juce::MouseInputSource::defaultPressure,
          juce::MouseInputSource::defaultOrientation,
          juce::MouseInputSource::defaultRotation,
          juce::MouseInputSource::defaultTiltX,
          juce::MouseInputSource::defaultTiltY,
          &target,
          &target,
          juce::Time::getCurrentTime(),
          pressed.toFloat(),
          juce::Time::getCurrentTime(),
          1,
          at != pressed};
}

void clickAt(juce::Component& target, juce::Point<int> at) {
  target.mouseDown(mouseAt(target, at, at));
  target.mouseUp(mouseAt(target, at, at));
}

// The second half of a double click, wherever the first one was.
void clickAgainAt(juce::Component& target, juce::Point<int> at) {
  const juce::MouseEvent one = mouseAt(target, at, at);
  const juce::MouseEvent two{one.source,        one.position,    one.mods,           one.pressure,
                             one.orientation,   one.rotation,    one.tiltX,          one.tiltY,
                             one.eventComponent, one.originalComponent, one.eventTime, one.mouseDownPosition,
                             one.mouseDownTime, 2,               false};
  target.mouseDown(two);
  target.mouseUp(two);
}

void drag(juce::Component& target, juce::Point<int> from, juce::Point<int> to) {
  target.mouseDown(mouseAt(target, from, from));
  target.mouseDrag(mouseAt(target, to, from));
  target.mouseUp(mouseAt(target, to, from));
}

// Where the mouse becomes a hand, along the line `from`..`to`: the middle of each such place.
std::vector<juce::Point<int>> hands(juce::Component& target, juce::Point<int> from,
                                    juce::Point<int> to) {
  std::vector<juce::Point<int>> found;
  const int steps = std::max(std::abs(to.x - from.x), std::abs(to.y - from.y));
  int first = -1;
  const auto point = [&](int step) { return from + (to - from) * step / std::max(1, steps); };
  for (int step = 0; step <= steps + 1; ++step) {
    bool hand = false;
    if (step <= steps) {
      target.mouseMove(mouseAt(target, point(step), point(step)));
      hand = target.getMouseCursor() == juce::MouseCursor::PointingHandCursor;
    }
    if (hand && first < 0) first = step;
    if (!hand && first >= 0) {
      found.push_back(point((first + step - 1) / 2));
      first = -1;
    }
  }
  return found;
}

std::vector<juce::Point<int>> chipsIn(ChipRow& row) {
  return hands(row, {0, 12}, {row.getWidth(), 12});
}

// Like WindowFixture::waitFor, for what a test can go on without: false after three seconds.
bool soon(const std::function<bool()>& done) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  WindowFixture::waitFor([&] { return done() || std::chrono::steady_clock::now() > deadline; });
  return done();
}

// --- songs, as LiveReader makes them of the files ---

// One beat is one second: `beats` of music in a project with one track.
Project oneTrack(const std::string& project, const std::string& track, double beats) {
  Project out = smallProject(project);
  out.tempo = {{0, 60}};
  addNotes(out, addTrack(out, track), 0, beats, static_cast<int>(beats));
  return out;
}

struct Scene {
  live::Song song;
  LiveModel::Snapshot snapshot;

  Scene() {
    song.keys = {"song:samuel"};
    song.title = "Samuel";
    song.lastWork = live::nowMs();
  }
  // A host that has worked after all the others.
  live::HostSeen& add(long long pid, const std::string& part, Project project) {
    live::HostSeen host;
    host.pid = pid;
    host.instance = part.empty() ? "estudio" : "ni-samuel-" + part;
    host.part = part;
    host.project = project.name;
    host.running = true;
    host.lastWork = live::nowMs();
    snapshot.projects[pid] = std::make_shared<const Project>(std::move(project));
    return *song.hosts.insert(song.hosts.begin(), std::move(host));
  }
  live::FeedLine& tell(const std::string& kind, const std::string& text,
                       const std::string& by = "opus") {
    live::FeedLine line;
    line.at = live::nowMs();
    line.kind = kind;
    line.by = by;
    line.text = text;
    return song.feed.emplace_back(std::move(line));
  }
};

std::vector<std::string> namesOf(const LivePicture& picture) {
  std::vector<std::string> names;
  for (const auto& lane : picture.lanes())
    names.push_back(toStd(lane.name));
  return names;
}

// Where things are in a LivePicture of 32 seconds, eight bars of oneTrack(): in front are the
// names, 132 wide, with an arrow at the end of those that can be heard.
constexpr int kNames = 132;
constexpr int kPictureWidth = kNames + 8 * 40 + 6;
constexpr int kRuler = 20;
constexpr int kLane = 40;
int heightOf(int lanes) {
  return kRuler + lanes * kLane;
}
int laneMiddle(const LivePicture& picture, int lane) {
  const int height = std::clamp(
      (picture.getHeight() - kRuler) / std::max(1, static_cast<int>(picture.lanes().size())), 22,
      64);
  return kRuler + lane * height + height / 2;
}
juce::Point<int> inBar(const LivePicture& picture, int bar, int lane) {
  return {kNames + static_cast<int>((bar - 0.5) * (picture.getWidth() - kNames - 6) / 8),
          laneMiddle(picture, lane)};
}
juce::Point<int> onName(const LivePicture& picture, int lane) {
  return {40, laneMiddle(picture, lane)};
}
juce::Point<int> onArrow(const LivePicture& picture, int lane) {
  return {kNames - 9, laneMiddle(picture, lane)};
}

// What the component looks like. Drawn without the graphics card, which takes its time.
juce::Image imageOf(juce::Component& component) {
  juce::Image image(juce::Image::ARGB, component.getWidth(), component.getHeight(), true,
                    juce::SoftwareImageType());
  juce::Graphics g(image);
  component.paintEntireComponent(g, true);
  return image;
}

int countPixels(const juce::Image& image, juce::Rectangle<int> area,
                const std::function<bool(juce::Colour)>& matches) {
  int count = 0;
  for (int y = area.getY(); y < area.getBottom(); ++y)
    for (int x = area.getX(); x < area.getRight(); ++x)
      count += matches(image.getPixelAt(x, y)) ? 1 : 0;
  return count;
}

// --- the live folder ---

// A host of an agent's and its project, as the files it keeps there.
struct HostFiles {
  json status;
  Project project;

  HostFiles(long long pid, const live::Identity& who, Project shown,
            std::int64_t lastWork = live::nowMs())
      : status(hostStatus(pid, who, lastWork)), project(std::move(shown)) {
    status["project"] = project.name;
  }
  // It runs as long as the test does. Only one of them can.
  HostFiles& running() {
    status["pid"] = currentProcessId();
    status["startedAt"] = processStartTime(currentProcessId());
    return *this;
  }
  HostFiles& did(const std::string& kind, const std::string& text,
                 std::int64_t at = live::nowMs()) {
    status["log"]["events"].push_back(
        {{"at", at}, {"kind", kind}, {"by", "opus"}, {"byKind", "agent"}, {"text", text}});
    return *this;
  }
  HostFiles& does(const std::string& text, double fraction = -1) {
    status["log"]["running"].push_back({{"command", "track.setInstrument"},
                                        {"text", text},
                                        {"by", "opus"},
                                        {"since", live::nowMs()},
                                        {"fraction", fraction}});
    return *this;
  }
  HostFiles& works(std::int64_t at = live::nowMs()) {
    status["log"]["lastAgentWork"] = at;
    return *this;
  }
  void write() const {
    live::writeObject(live::directory() / "projects" /
                          (std::to_string(status.at("pid").get<long long>()) + ".json"),
                      {{"revision", 1}, {"project", projectToJson(project)}});
    writeHost(status);
  }
};

// What RecordingWriter leaves there. Returns the id of the take.
std::string record(const live::Identity& who, const std::string& what, double seconds,
                   bool mix = false, std::int64_t at = live::nowMs(), bool wholePart = false) {
  const std::string id = live::newId();
  writeSound(live::recordingsDirectory() / (id + ".wav"), seconds, steady(0.25f), 1, 8000);
  live::writeObject(live::recordingsDirectory() / (id + ".json"), {{"at", at},
                                                                   {"by", "opus"},
                                                                   {"keys", who.keys},
                                                                   {"title", who.title},
                                                                   {"what", what},
                                                                   {"mix", mix},
                                                                   {"audio", id + ".wav"},
                                                                   {"alone", wholePart},
                                                                   {"startBeat", 0},
                                                                   {"endBeat", wholePart ? 32 : 0},
                                                                   {"seconds", seconds}});
  return id;
}

// What `live.say --part` or `--mix` does.
std::string handOver(const live::Identity& who, const std::string& part, const fs::path& audio) {
  live::Said said;
  said.by = "opus";
  said.keys = who.keys;
  said.title = who.title;
  said.part = part;
  said.mix = part.empty();
  return live::tell(said, audio).id;
}

struct LiveWindowFixture : LiveUi {
  live::Identity violinos = live::identityFromNames("ni-samuel-violinos", {});
  live::Identity violas = live::identityFromNames("ni-samuel-violas", {});
  live::Identity refrao = live::identityFromNames("default", "Refrão");
  std::unique_ptr<LiveComponent> window;
  juce::String title;
  int shown = 0;
  std::vector<bool> onTop;
  bool quiet = false;

  LiveWindowFixture() { UiSettings().setUserName("Félix"); }
  ~LiveWindowFixture() {
    window.reset();
    std::error_code ec;
    fs::remove(appDataDirectory() / "ui.json", ec);
  }

  LiveComponent& open() {
    LiveComponent::Options options;
    options.program =
        juce::File(toJuce(files::toUtf8(live.outside() / "maxdaw-host.exe")));  // there is none
    options.sound = false;
    options.quiet = [this] { return quiet; };
    window = std::make_unique<LiveComponent>(std::move(options));
    window->onTitle = [this](const juce::String& song) { title = song; };
    window->onShow = [this] { ++shown; };
    window->onAlwaysOnTop = [this](bool on) { onTop.push_back(on); };
    return *window;
  }
  // Opens it and waits until it shows the song.
  LiveComponent& openWith(const std::string& song) {
    open();
    waitForSong(song);
    return *window;
  }
  std::string shownSong() const {
    return window->song() == nullptr ? std::string() : window->song()->title;
  }
  void waitForSong(const std::string& song) {
    INFO(song);
    waitFor([&] { return shownSong() == song; });
  }
  static void waitFor(const std::function<bool()>& done,
                      std::source_location from = std::source_location::current()) {
    WindowFixture::waitFor(done, from);
  }

  // The window has read what the folder holds now, and done what was asked of it so far.
  void waitUntilRead() {
    const int before = shown;
    live::request({{"do", "show"}});
    waitFor([&] { return shown > before; });
  }

  std::string playing() const { return window->player().state().id; }
  template <typename Type>
  Type& only(const std::function<bool(Type&)>& matches = {}) {
    auto* found = WindowFixture::find<Type>(*window, matches);
    REQUIRE(found != nullptr);
    return *found;
  }
  ChipRow& songChips() { return only<ChipRow>(); }
  ChipRow& partChips() {
    return only<ChipRow>([this](ChipRow& row) { return &row != &songChips(); });
  }
  juce::Button& button(const char* text) { return WindowFixture::button(*window, utf8(text)); }
  void waitForButton(const char* text) {
    waitFor([&] {
      return WindowFixture::find<juce::Button>(*window, [&](juce::Button& each) {
               return each.getButtonText() == utf8(text);
             }) != nullptr;
    });
  }
  void press(const char* text) { WindowFixture::click(*window, utf8(text)); }
  void type(const char* text) { window->messageField().insertTextAtCaret(utf8(text)); }
};

}  // namespace

// --- TakePlayer --------------------------------------------------------------------------

TEST_CASE("a take plays from where its sound begins to where it ends", "[ui][live][player]") {
  LiveUi f;
  Ear ear;
  CHECK(ear.player.state().id.empty());
  live::Take take =
      takeOf("mix", writeSound(f.live.outside() / files::fromUtf8("canção.wav"), 2,
                               [](double t, int) { return t >= 0.5 && t < 1.5 ? 0.4f : 0.0f; }));
  take.soundFrom = 0.5;
  take.soundTo = 1.5;
  ear.player.setVolume(1);
  ear.player.play(itemOf(take));
  ear.untilPlaying("mix");
  const TakePlayer::State state = ear.player.state();
  CHECK(state.label == "the mix");
  CHECK(state.asked);
  CHECK(state.error.isEmpty());
  CHECK(state.length == Approx(1.6).margin(0.01));  // a little of the silence stays at both ends
  ear.untilSilent();
  CHECK(ear.at(0.2) == Approx(0).margin(0.01));
  CHECK(ear.at(0.4) == Approx(0.4).margin(0.01));
  CHECK(ear.at(1.2) == Approx(0.4).margin(0.01));
  CHECK(ear.at(1.4) == Approx(0).margin(0.01));
  CHECK(static_cast<double>(ear.left.size()) / TakePlayer::kRate == Approx(1.6).margin(0.05));
}

TEST_CASE("a quiet recording is made loud enough to follow, a mix stays as it is",
          "[ui][live][player]") {
  LiveUi f;
  Ear ear;
  ear.player.setVolume(1);
  const auto levelOf = [&](const std::string& id, float level, Kind kind, double peak = 0) {
    live::Take take =
        takeOf(id, writeSound(f.live.outside() / (id + ".wav"), 0.5, steady(level)), kind);
    take.peak = peak;
    ear.player.play(itemOf(take));
    ear.untilPlaying(id);
    ear.hear(0.1);
    return ear.at(0.05);
  };
  CHECK(levelOf("quiet", 0.05f, Kind::Recording) == Approx(0.5).margin(0.01));
  CHECK(levelOf("measured", 0.05f, Kind::Recording, 0.05) == Approx(0.5).margin(0.01));
  CHECK(levelOf("part", 0.9f, Kind::Part) == Approx(0.5).margin(0.01));
  CHECK(levelOf("whisper", 0.002f, Kind::Recording) ==
        Approx(0.032).margin(0.003));  // is not blown up to noise
  CHECK(levelOf("mix", 0.05f, Kind::Mix) == Approx(0.05).margin(0.003));
}

TEST_CASE("the volume goes from nothing to all of it", "[ui][live][player]") {
  LiveUi f;
  Ear ear;
  ear.player.play(itemOf(takeOf("mix", writeSound(f.live.outside() / "mix.wav", 3, steady(0.4f)))));
  ear.untilPlaying("mix");
  const auto levelAt = [&](double volume) {
    ear.player.setVolume(volume);
    ear.hear(0.1);
    return ear.at(0.09);
  };
  CHECK(levelAt(1) == Approx(0.4).margin(0.01));
  CHECK(levelAt(0.5) == Approx(0.1).margin(0.01));
  CHECK(levelAt(0) == 0);
  CHECK(levelAt(7) == Approx(0.4).margin(0.01));
}

TEST_CASE("the parts of a song sound together, each from its beginning, and never too loud",
          "[ui][live][player]") {
  LiveUi f;
  Ear ear;
  ear.player.setVolume(1);
  live::Take low =
      takeOf("violas", writeSound(f.live.outside() / "violas.wav", 0.5, steady(0.2f)), Kind::Part);
  live::Take late = takeOf("violinos",
                           writeSound(
                               f.live.outside() / "violinos.wav", 1,
                               [](double t, int) { return t < 0.3 ? 0.0f : 0.3f; }, 2),
                           Kind::Part);
  late.soundFrom = 0.3;  // that it begins later is part of the music
  late.soundTo = 1;
  ear.player.play({"parts", "2 parts", {low, late}, true});
  ear.untilPlaying("parts");
  CHECK(ear.player.state().length == Approx(1).margin(0.01));
  ear.untilSilent();
  CHECK(ear.at(0.1) == Approx(0.2).margin(0.01));
  CHECK(ear.at(0.4) == Approx(0.5).margin(0.01));
  CHECK(ear.at(0.8) == Approx(0.3).margin(0.01));

  live::Take loud =
      takeOf("tuba", writeSound(f.live.outside() / "tuba.wav", 0.5, steady(0.9f)), Kind::Part);
  live::Take loudToo = takeOf(
      "trompas", writeSound(f.live.outside() / "trompas.wav", 0.5, steady(0.8f)), Kind::Part);
  ear.left.clear();
  ear.player.play({"loud", "2 parts", {loud, loudToo}, true});
  ear.untilPlaying("loud");
  ear.untilSilent();
  CHECK(*std::max_element(ear.left.begin(), ear.left.end()) <= 1.0f);
  CHECK(ear.at(0.3) == Approx(0.97).margin(0.01));

  // One of them is gone: the others are heard.
  live::Take gone = takeOf("coro", f.live.outside() / "coro.wav", Kind::Part);
  ear.player.play({"rest", "2 parts", {gone, low}, true});
  ear.untilPlaying("rest");
  ear.hear(0.1);
  CHECK(ear.at(0.05) == Approx(0.2).margin(0.01));
}

TEST_CASE("files of any sample rate, mono or stereo, are heard as they were made",
          "[ui][live][player]") {
  LiveUi f;
  Ear ear;
  ear.player.setVolume(1);
  for (const double rate : {8000.0, 44100.0, 48000.0, 96000.0}) {
    INFO(rate);
    const std::string id = "at " + std::to_string(static_cast<int>(rate));
    const Wave wave = [](double t, int channel) {
      return t < 0.25 ? 0.0f : channel == 0 ? 0.4f : 0.2f;
    };
    ear.player.play(
        itemOf(takeOf(id, writeSound(f.live.outside() / (id + ".wav"), 0.5, wave, 2, rate))));
    ear.untilPlaying(id);
    CHECK(ear.player.state().length == Approx(0.5).margin(0.001));
    ear.left.clear();
    ear.right.clear();
    ear.untilSilent();
    CHECK(ear.at(0.1) == Approx(0).margin(0.01));
    CHECK(ear.at(0.4) == Approx(0.4).margin(0.02));
    CHECK(ear.rightAt(0.4) == Approx(0.2).margin(0.02));
  }
  ear.player.play(
      itemOf(takeOf("mono", writeSound(f.live.outside() / "mono.wav", 0.5, steady(0.3f)))));
  ear.untilPlaying("mono");
  ear.hear(0.1);
  CHECK(ear.at(0.05) == Approx(0.3).margin(0.01));
  CHECK(ear.rightAt(0.05) == Approx(0.3).margin(0.01));
}

TEST_CASE(
    "a recording that comes in waits for what the human listens to, and only the newest waits",
    "[ui][live][player]") {
  LiveUi f;
  Ear ear;
  const auto item = [&](const std::string& id, double seconds) {
    return itemOf(
        takeOf(id, writeSound(f.live.outside() / (id + ".wav"), seconds, steady(0.2f), 1, 8000)));
  };
  ear.player.play(item("song", 5));
  ear.untilPlaying("song");
  ear.player.offer(item("first", 0.2));
  ear.player.offer(item("second", 0.2));
  CHECK(ear.player.state().next == "the second");
  ear.hear(0.3);
  CHECK(ear.player.state().id == "song");
  CHECK(ear.player.state().asked);

  ear.player.next();
  ear.untilPlaying("second");
  CHECK_FALSE(ear.player.state().asked);
  CHECK(ear.player.state().next.isEmpty());
  // Whoever hears a recording hears it to the end.
  ear.player.offer(item("third", 0.2));
  CHECK(ear.player.state().next == "the third");
  ear.untilPlaying("third");
  ear.untilSilent();
  CHECK(ear.ids == std::vector<std::string>{"song", "second", "third"});

  // With nothing playing it is heard at once.
  ear.player.offer(item("fourth", 0.2));
  ear.untilPlaying("fourth");
  // Next, with nothing waiting: that was enough of it.
  ear.player.next();
  ear.untilSilent();
}

TEST_CASE("what the human asks for replaces what plays and what waits", "[ui][live][player]") {
  LiveUi f;
  Ear ear;
  const auto item = [&](const std::string& id, double seconds) {
    return itemOf(
        takeOf(id, writeSound(f.live.outside() / (id + ".wav"), seconds, steady(0.2f), 1, 8000)));
  };
  ear.player.play(item("song", 5));
  ear.untilPlaying("song");
  ear.hear(0.5);
  ear.player.offer(item("recording", 5));
  ear.player.play(item("part", 0.3));
  CHECK(ear.player.state().next.isEmpty());
  ear.untilPlaying("part");
  CHECK(ear.player.state().position < 0.2);
  ear.untilSilent();
  CHECK(ear.ids == std::vector<std::string>{"song", "part"});
  // An item without anything in it changes nothing.
  ear.player.play({"nothing", "nothing", {}, true});
  ear.player.offer({"nothing", "nothing", {}, true});
  ear.listen();
  CHECK(ear.player.state().id.empty());
  CHECK(ear.player.state().next.isEmpty());
}

TEST_CASE("stop ends all of it, turning the recordings off only what the human did not ask for",
          "[ui][live][player]") {
  LiveUi f;
  Ear ear;
  const auto item = [&](const std::string& id) {
    return itemOf(
        takeOf(id, writeSound(f.live.outside() / (id + ".wav"), 5, steady(0.2f), 1, 8000)));
  };
  ear.player.play(item("song"));
  ear.untilPlaying("song");
  ear.player.offer(item("recording"));
  ear.player.stop();
  CHECK(ear.player.state().next.isEmpty());
  ear.untilSilent();
  ear.left.clear();
  for (int i = 0; i < 20; ++i)
    ear.listen();
  CHECK(ear.left.empty());
  CHECK(ear.ids == std::vector<std::string>{"song"});

  ear.player.play(item("song"));
  ear.untilPlaying("song");
  ear.player.offer(item("recording"));
  ear.player.stopOffered();
  CHECK(ear.player.state().next.isEmpty());
  ear.hear(0.3);
  CHECK(ear.player.state().id == "song");
  ear.player.stop();
  ear.untilSilent();

  ear.player.offer(item("recording"));
  ear.untilPlaying("recording");
  ear.player.stopOffered();
  ear.untilSilent();
}

TEST_CASE("the human can go to any place of what plays", "[ui][live][player]") {
  LiveUi f;
  Ear ear;
  ear.player.setVolume(1);
  // How loud it is says where it is.
  ear.player.play(
      itemOf(takeOf("mix", writeSound(f.live.outside() / "mix.wav", 4,
                                      [](double t, int) { return static_cast<float>(t / 5); }))));
  ear.untilPlaying("mix");
  const auto placeAfter = [&] {
    const double before = ear.player.state().position;
    ear.hear(0.1);
    CHECK(ear.at(0.05) == Approx((before + 0.05) / 5).margin(0.01));
    return before;
  };
  ear.hear(0.1);
  ear.player.seek(3);
  ear.until([&] { return ear.player.state().position >= 3; });
  CHECK(placeAfter() == Approx(3).margin(0.1));
  ear.player.seek(1);
  ear.until([&] { return ear.player.state().position < 2; });
  CHECK(placeAfter() == Approx(1).margin(0.1));
  ear.player.seek(-7);
  ear.until([&] { return ear.player.state().position < 0.5; });
  CHECK(placeAfter() == Approx(0).margin(0.1));
  // Behind the end it is over.
  ear.player.seek(100);
  ear.untilSilent();
  // Nothing plays: there is nowhere to go.
  ear.player.seek(1);
  ear.listen();
  CHECK(ear.player.state().id.empty());
}

TEST_CASE("a file that cannot be played says so and keeps nothing else from playing",
          "[ui][live][player]") {
  LiveUi f;
  Ear ear;
  ear.player.setVolume(1);
  const fs::path good = writeSound(f.live.outside() / "good.wav", 0.3, steady(0.2f));
  const fs::path damaged = f.live.outside() / "damaged.wav";
  std::ofstream(damaged, std::ios::binary) << std::string(5000, 'x');
  const fs::path begun =
      f.live.outside() / "begun.wav";  // its header says that nothing is in it yet
  {
    const std::vector<char> header = live::floatWavHeader(48000, 0);
    std::ofstream out(begun, std::ios::binary);
    out.write(header.data(), static_cast<std::streamsize>(header.size()));
    out << std::string(80000, '\1');
  }
  const fs::path empty = f.live.outside() / "empty.wav";
  std::ofstream(empty, std::ios::binary).flush();
  for (const fs::path& file : {f.live.outside() / "missing.wav", damaged, begun, empty}) {
    INFO(files::toUtf8(file));
    ear.player.play(itemOf(takeOf("bad", file)));
    ear.until([&] { return ear.player.state().error.isNotEmpty(); });
    CHECK(ear.player.state().error.startsWith("the bad: "));
    CHECK(ear.player.state().error.contains("not there") == !fs::exists(file));
    CHECK(ear.player.state().id.empty());
    ear.player.offer(itemOf(takeOf("good", good)));
    ear.untilPlaying("good");
    CHECK(ear.player.state().error.isEmpty());
    ear.untilSilent();
  }
}

TEST_CASE("a file that ends before its header says is played with silence at the end",
          "[ui][live][player]") {
  LiveUi f;
  Ear ear;
  ear.player.setVolume(1);
  // As one looks that is still being written, or whose program was ended.
  const fs::path file = writeSound(f.live.outside() / "mix.wav", 1, steady(0.4f));
  fs::resize_file(file, fs::file_size(file) / 2);
  ear.player.play(itemOf(takeOf("mix", file)));
  ear.untilPlaying("mix");
  ear.untilSilent();
  CHECK(ear.player.state().error.isEmpty());
  CHECK(ear.at(0.3) == Approx(0.4).margin(0.01));
  if (ear.left.size() > 0.8 * TakePlayer::kRate) CHECK(ear.at(0.8) == Approx(0).margin(0.01));
}

TEST_CASE("an agent can delete its file while the human listens to it", "[ui][live][player]") {
  LiveUi f;
  Ear ear;
  ear.player.setVolume(1);
  live::Take take = takeOf("take", writeSound(f.live.outside() / "k.wav", 2, steady(0.4f)));
  take.ours = false;
  ear.player.play(itemOf(take));
  ear.untilPlaying("take");
  ear.hear(0.1);
  CHECK(fs::remove(take.file));
  writeSound(take.file, 1, steady(0));  // and write the next one there
  ear.player.seek(1.5);
  ear.until([&] { return ear.player.state().position >= 1.5; });
  ear.hear(0.1);
  CHECK(ear.at(0.05) == Approx(0.4).margin(0.01));
  // The copy goes when it is not needed any more.
  const auto copies = [&] {
    std::error_code ec;
    return std::distance(fs::directory_iterator(live::directory() / "listen", ec),
                         fs::directory_iterator());
  };
  CHECK(copies() == 1);
  ear.player.stop();
  ear.until([&] { return copies() == 0; });
  CHECK(fs::exists(take.file));
}

TEST_CASE("without a sound device time passes all the same", "[ui][live][player]") {
  LiveUi f;
  TakePlayer player(false);
  player.play(itemOf(takeOf("mix", writeSound(f.live.outside() / "mix.wav", 0.4, steady(0.4f)))));
  WindowFixture::waitFor([&] { return player.state().position > 0.1; });
  CHECK(player.state().id == "mix");
  CHECK(player.state().error.isEmpty());
  WindowFixture::waitFor([&] { return player.state().id.empty(); });
}

// --- LivePicture -------------------------------------------------------------------------

TEST_CASE("the picture has a lane for every track of a project", "[ui][live][picture]") {
  LiveUi f;
  LivePicture picture;
  Scene scene;
  CHECK(picture.lanes().empty());
  picture.show(nullptr, scene.snapshot);
  picture.show(&scene.song, scene.snapshot);
  CHECK(picture.lanes().empty());
  const int empty = picture.heightNeeded();

  Project project = oneTrack("Refrão", "Violões", 32);
  project.tracks[0].color = "#112233";
  addTrack(project, "Baixo");
  scene.add(1, "", project);
  live::Take part = takeOf("s1", "violoes.wav", Kind::Part);
  part.what = "violões";  // the agent need not write it the same way
  scene.song.parts = {part};
  picture.show(&scene.song, scene.snapshot);
  REQUIRE(namesOf(picture) == std::vector<std::string>{"Violões", "Baixo"});
  CHECK(picture.lanes()[0].colour == juce::Colour(0xff112233));
  CHECK(picture.lanes()[0].take == "s1");
  CHECK(picture.lanes()[1].take.empty());
  const int two = picture.heightNeeded();
  CHECK(two >= empty + 2 * 16);  // so that a name can be read
  addTrack(project, "Bateria");
  scene.snapshot.projects[1] = std::make_shared<const Project>(project);
  picture.show(&scene.song, scene.snapshot);
  CHECK(picture.heightNeeded() == two + (two - empty) / 2);
}

TEST_CASE("hosts that record one instrument each build up the picture part by part",
          "[ui][live][picture]") {
  LiveUi f;
  LivePicture picture;
  Scene scene;
  // Scripts call every project and every track "k".
  scene.add(1, "Violinos", oneTrack("k", "k", 16));
  scene.add(2, "Violas", oneTrack("k", "k", 16));
  Project brass = oneTrack("k", "Trompas", 16);
  addTrack(brass, "Tuba");
  scene.add(3, "Metais", brass);
  for (auto& [pid, project] : scene.snapshot.projects) {
    Project coloured = *project;
    for (std::size_t i = 0; i < coloured.tracks.size(); ++i)
      coloured.tracks[i].color = defaultTrackColor(i);
    project = std::make_shared<const Project>(std::move(coloured));
  }
  live::Take part = takeOf("s1", "a.wav", Kind::Part);
  part.what = "Violinos";
  scene.song.parts = {part};
  live::Take recording = takeOf("r1", "b.wav", Kind::Recording);
  recording.what = "Violinos";
  live::Take other = takeOf("r2", "c.wav", Kind::Recording);
  other.what = "Violas";
  scene.song.recordings = {recording, other};
  picture.show(&scene.song, scene.snapshot);
  REQUIRE(namesOf(picture) ==
          std::vector<std::string>{"Violinos", "Violas", "Metais: Trompas", "Metais: Tuba"});
  CHECK(picture.lanes()[0].take == "s1");  // the finished part, not an attempt at it
  CHECK(picture.lanes()[1].take == "r2");
  CHECK(picture.lanes()[2].take.empty());
  CHECK(picture.lanes()[0].colour != picture.lanes()[1].colour);
  CHECK(picture.lanes()[1].colour != picture.lanes()[2].colour);

  // Another host goes on with a part: that one is shown, once.
  scene.add(4, "Violinos", oneTrack("k", "k", 32));
  picture.show(&scene.song, scene.snapshot);
  const auto names = namesOf(picture);
  CHECK(names.size() == 4);
  CHECK(std::count(names.begin(), names.end(), "Violinos") == 1);
  const auto lane = std::find_if(picture.lanes().begin(), picture.lanes().end(),
                                 [](const auto& each) { return each.name == "Violinos"; });
  REQUIRE(lane != picture.lanes().end());
  CHECK(lane->pid == 4);

  // A host whose project has not been read yet is left out until it is.
  live::HostSeen starting;
  starting.pid = 5;
  starting.part = "Coro";
  scene.song.hosts.insert(scene.song.hosts.begin(), starting);
  picture.show(&scene.song, scene.snapshot);
  CHECK(picture.lanes().size() == 4);
}

TEST_CASE("what is selected are instruments, whatever happens to the lanes meanwhile",
          "[ui][live][picture]") {
  LiveUi f;
  LivePicture picture;
  int told = 0;
  picture.onSelection = [&] { ++told; };
  Scene scene;
  Project project = oneTrack("Refrão", "Violões", 32);
  addTrack(project, "Baixo");
  addTrack(project, "Bateria");
  scene.add(1, "", project);
  picture.setSize(kPictureWidth, heightOf(3));
  picture.show(&scene.song, scene.snapshot);
  const auto showTracks = [&](const std::vector<int>& indexes) {
    Project next = project;
    next.tracks.clear();
    for (const int index : indexes)
      next.tracks.push_back(project.tracks[static_cast<std::size_t>(index)]);
    scene.snapshot.projects[1] = std::make_shared<const Project>(std::move(next));
    picture.show(&scene.song, scene.snapshot);
  };
  drag(picture, inBar(picture, 3, 1), inBar(picture, 4, 1));
  REQUIRE(picture.about() == "Baixo, bars 3-4");
  showTracks({2, 1, 0});
  CHECK(picture.about() == "Baixo, bars 3-4");
  showTracks({1});
  CHECK(picture.about() == "Baixo, bars 3-4");
  imageOf(picture);
  told = 0;
  showTracks({0, 2});
  CHECK(picture.about().isEmpty());
  CHECK(told == 1);
  imageOf(picture);

  // The track that the mouse holds is removed, and so are all of them.
  for (const std::vector<int>& left : {std::vector<int>{0}, std::vector<int>{}}) {
    showTracks({0, 1, 2});
    const auto from = inBar(picture, 3, 2);
    const auto to = inBar(picture, 6, 2);
    picture.mouseDown(mouseAt(picture, from, from));
    picture.mouseDrag(mouseAt(picture, to, from));
    REQUIRE(picture.about() == "Bateria, bars 3-6");
    showTracks(left);
    picture.mouseDrag(mouseAt(picture, from.translated(60, 0), from));
    picture.mouseUp(mouseAt(picture, to, from));
    CHECK(picture.about().isEmpty());
    imageOf(picture);
  }
}

TEST_CASE("dragging over the picture says what the human points at", "[ui][live][picture]") {
  LiveUi f;
  LivePicture picture;
  int told = 0;
  picture.onSelection = [&] { ++told; };
  Scene scene;
  scene.add(1, "Violinos", oneTrack("k", "k", 32));
  Project fast = oneTrack("k", "k", 64);
  fast.tempo = {{0, 120}};
  scene.add(2, "Violas", fast);
  scene.add(3, "Tuba", oneTrack("k", "k", 32));
  picture.show(&scene.song, scene.snapshot);
  // Some room below the lanes, which are 64 high at most.
  picture.setSize(kPictureWidth, heightOf(3));
  CHECK(picture.about().isEmpty());

  drag(picture, inBar(picture, 3, 0), inBar(picture, 4, 0));
  CHECK(picture.about() == "Violinos, bars 3-4");
  CHECK(told > 0);
  // Backwards, and over several.
  drag(picture, inBar(picture, 6, 1), inBar(picture, 5, 0));
  CHECK(picture.about().startsWith("Violinos and Violas, bars "));
  drag(picture, inBar(picture, 2, 0).translated(-8, 0), inBar(picture, 2, 0).translated(8, 0));
  CHECK(picture.about() == "Violinos, bar 2");
  // Bars are those of the track's own project: this one has two of them in the time of one.
  drag(picture, inBar(picture, 3, 1).translated(-18, 0), inBar(picture, 3, 1).translated(18, 0));
  CHECK(picture.about() == "Violas, bars 5-6");
  drag(picture, inBar(picture, 1, 0), inBar(picture, 2, 2));
  CHECK(picture.about() == "everything, bars 1-2");
  // Out of the picture is its edge.
  drag(picture, inBar(picture, 7, 2), {kPictureWidth + 500, 900});
  CHECK(picture.about() == "Tuba, bars 7-8");
  // A name stands for all of the track.
  clickAt(picture, onName(picture, 1));
  CHECK(picture.about() == "Violas");
  drag(picture, onName(picture, 1), onName(picture, 2));
  CHECK(picture.about() == "Violas and Tuba");

  told = 0;
  clickAt(picture, inBar(picture, 4, 0));  // beside it
  CHECK(picture.about().isEmpty());
  CHECK(told > 0);
  drag(picture, inBar(picture, 3, 0), inBar(picture, 4, 0));
  picture.setSize(kPictureWidth, heightOf(3) + 200);
  clickAt(picture, {200, heightOf(3) + 190});  // below the lanes
  CHECK(picture.about().isEmpty());
  picture.setSize(kPictureWidth, heightOf(3));
  drag(picture, inBar(picture, 3, 0), inBar(picture, 4, 0));
  picture.clearSelection();
  CHECK(picture.about().isEmpty());

  f.live.speak("pt");
  drag(picture, inBar(picture, 3, 0), inBar(picture, 4, 0));
  CHECK(picture.about() == "Violinos, compassos 3-4");
  drag(picture, inBar(picture, 1, 0), inBar(picture, 1, 2));
  CHECK(picture.about() == "tudo, compasso 1");
  drag(picture, onName(picture, 0), onName(picture, 1));
  CHECK(picture.about() == "Violinos e Violas");

  // Without anything to point at.
  LivePicture none;
  none.setSize(400, 200);
  drag(none, {200, 50}, {300, 60});
  CHECK(none.about().isEmpty());
}

TEST_CASE("the bars that the human points at stay the same when the tempo changes",
          "[ui][live][picture]") {
  LiveUi f;
  LivePicture picture;
  Scene scene;
  Project project = oneTrack("Refrão", "Baixo", 32);
  scene.add(1, "", project);
  picture.setSize(kPictureWidth, heightOf(1));
  picture.show(&scene.song, scene.snapshot);
  drag(picture, inBar(picture, 8, 0), inBar(picture, 8, 0).translated(8, 0));
  REQUIRE(picture.about() == "Baixo, bar 8");
  LivePicture plain;  // the same without a selection
  plain.setSize(picture.getWidth(), picture.getHeight());
  const auto selectedFrom = [&] {
    plain.show(&scene.song, scene.snapshot);
    const juce::Image image = imageOf(picture);
    const juce::Image without = imageOf(plain);
    for (int x = 0; x < picture.getWidth(); ++x)
      if (image.getPixelAt(x, kRuler + 10) != without.getPixelAt(x, kRuler + 10)) return x;
    return -1;
  };
  const int before = selectedFrom();
  CHECK(before == Approx(inBar(picture, 8, 0).x - 20).margin(3));
  // Everything takes twice as long, so it is in the same place.
  project.tempo = {{0, 30}};
  scene.snapshot.projects[1] = std::make_shared<const Project>(project);
  picture.show(&scene.song, scene.snapshot);
  CHECK(picture.about() == "Baixo, bar 8");
  CHECK(std::abs(selectedFrom() - before) <= 1);
  // Now it is one of sixteen.
  addNotes(project, project.tracks[0].id, 32, 32, 32);
  scene.snapshot.projects[1] = std::make_shared<const Project>(project);
  picture.show(&scene.song, scene.snapshot);
  CHECK(picture.about() == "Baixo, bar 8");
  CHECK(selectedFrom() == Approx(inBar(picture, 4, 0).x).margin(3));
}

TEST_CASE("a project is still what the human points at when it gets a folder",
          "[ui][live][picture]") {
  LiveUi f;
  LivePicture picture;
  Scene scene;
  live::HostSeen& host = scene.add(1, "", oneTrack("Refrão", "Baixo", 32));
  host.number = 2;
  picture.setSize(kPictureWidth, heightOf(1));
  picture.show(&scene.song, scene.snapshot);
  drag(picture, inBar(picture, 3, 0), inBar(picture, 4, 0));
  REQUIRE(picture.about() == "Baixo, bars 3-4");
  host.directory = f.live.outside() / "song";
  picture.show(&scene.song, scene.snapshot);
  CHECK(picture.about() == "Baixo, bars 3-4");
  // Also while the mouse is down.
  host.directory = f.live.outside() / "song 2";
  picture.mouseDown(mouseAt(picture, inBar(picture, 5, 0), inBar(picture, 5, 0)));
  picture.show(&scene.song, scene.snapshot);
  picture.mouseDrag(mouseAt(picture, inBar(picture, 6, 0), inBar(picture, 5, 0)));
  picture.mouseUp(mouseAt(picture, inBar(picture, 6, 0), inBar(picture, 5, 0)));
  CHECK(picture.about() == "Baixo, bars 5-6");
  // Another project in the same host has a first track as well.
  host.directory = f.live.outside() / "other";
  host.number = 3;
  picture.show(&scene.song, scene.snapshot);
  CHECK(picture.about().isEmpty());
}

TEST_CASE("the arrow of a lane plays what there is of the track", "[ui][live][picture]") {
  LiveUi f;
  LivePicture picture;
  std::vector<std::string> played;
  picture.onPlay = [&](const std::string& take) { played.push_back(take); };
  Scene scene;
  scene.add(1, "Violinos", oneTrack("k", "k", 32));
  scene.add(2, "Violas", oneTrack("k", "k", 32));
  live::Take part = takeOf("s1", "a.wav", Kind::Part);
  part.what = "Violinos";
  scene.song.parts = {part};
  picture.setSize(kPictureWidth, heightOf(2));
  picture.show(&scene.song, scene.snapshot);
  const auto hand =
      hands(picture, {0, onName(picture, 0).y}, {kPictureWidth, onName(picture, 0).y});
  REQUIRE(hand.size() == 1);
  CHECK(std::abs(hand[0].x - onArrow(picture, 0).x) < 10);
  clickAt(picture, hand[0]);
  CHECK(played == std::vector<std::string>{"s1"});
  CHECK(picture.about().isEmpty());
  CHECK(hands(picture, {0, onName(picture, 1).y}, {kPictureWidth, onName(picture, 1).y}).empty());
  clickAt(picture, onArrow(picture, 1));
  CHECK(played.size() == 1);
}

TEST_CASE("what an agent has just changed lights up, and a recording sweeps across",
          "[ui][live][picture]") {
  LiveUi f;
  LivePicture picture;
  Scene scene;
  scene.add(1, "Violinos", oneTrack("k", "k", 32));
  scene.add(2, "Violas", oneTrack("k", "k", 32));
  picture.setSize(kPictureWidth, heightOf(2));
  const auto image = [&] { return imageOf(picture); };
  const auto lane = [](int index) {
    return juce::Rectangle<int>(0, kRuler + index * kLane, kPictureWidth, kLane);
  };
  const auto differ = [&](const juce::Image& a, const juce::Image& b, juce::Rectangle<int> area) {
    int count = 0;
    for (int y = area.getY(); y < area.getBottom(); ++y)
      for (int x = area.getX(); x < area.getRight(); ++x)
        count += a.getPixelAt(x, y) != b.getPixelAt(x, y) ? 1 : 0;
    return count;
  };
  picture.show(&scene.song, scene.snapshot);
  const juce::Image quiet = image();
  // There are notes in it.
  CHECK(countPixels(quiet, {kNames, kRuler, 320, kLane},
                    [](juce::Colour colour) { return colour.getBrightness() > 0.6f; }) > 50);

  live::FeedLine& change = scene.tell("edit", "Violas: 32 notes in bars 1-8");
  change.pid = 2;
  change.tracks = {"t1"};
  change.clips = {"c2"};
  picture.show(&scene.song, scene.snapshot);
  const juce::Image lit = image();
  CHECK(differ(quiet, lit, lane(0)) == 0);
  CHECK(differ(quiet, lit, lane(1)) > 1000);
  // An older change, and one of the human's own, does not.
  change.at = live::nowMs() - 60000;
  picture.show(&scene.song, scene.snapshot);
  CHECK(differ(quiet, image(), lane(1)) == 0);
  change.at = live::nowMs();
  change.human = true;
  picture.show(&scene.song, scene.snapshot);
  CHECK(differ(quiet, image(), lane(1)) == 0);

  live::Doing recording;
  recording.pid = 1;
  recording.recording = true;
  recording.startBeat = 0;
  recording.endBeat = 32;
  recording.beat = 16;
  scene.song.doing = {recording};
  picture.show(&scene.song, scene.snapshot);
  // The line glides to where the recording is: the end of bar 4.
  const auto lineAt = [&] {
    const juce::Image now = image();
    for (int x = kNames; x < kPictureWidth; ++x)
      if (countPixels(now, {x, kRuler + 2, 1, kLane - 4},
                      [](juce::Colour colour) { return colour == theme::record; }) > kLane / 2)
        return x;
    return -1;
  };
  WindowFixture::waitFor([&] { return lineAt() >= kNames + 4 * 40 - 3; });
  CHECK(lineAt() <= kNames + 4 * 40 + 1);
  CHECK(differ(quiet, image(), lane(1)) == 0);
  // It goes on from there when the host says where it is now.
  scene.song.doing[0].beat = 24;
  picture.show(&scene.song, scene.snapshot);
  CHECK(lineAt() >= kNames + 4 * 40 - 3);
  scene.song.doing.clear();
  picture.show(&scene.song, scene.snapshot);
  CHECK(lineAt() == -1);
}

// --- LiveFeed ----------------------------------------------------------------------------

TEST_CASE("the feed tells everything that happened, line by line", "[ui][live][feed]") {
  LiveUi f;
  LiveFeed feed;
  feed.setSize(400, 300);
  CHECK(feed.text().isEmpty());
  Scene scene;
  scene.tell("edit", "Violas: 48 notes in bars 1-8");
  scene.tell("sound", "Violas: cutoff").count = 5;
  scene.tell("edit", "Tempo 92 BPM", "Félix").human = true;
  feed.show(&scene.song);
  CHECK(feed.text() == utf8("Violas: 48 notes in bars 1-8\nViolas: cutoff  \xc3\x97"
                            "5\nYou: Tempo 92 BPM"));

  // With a second agent it matters which one it was.
  scene.tell("say", "Vou gravar o coro", "astra");
  feed.show(&scene.song);
  CHECK(feed.text().startsWith("opus: Violas: 48 notes in bars 1-8\n"));
  CHECK(feed.text().endsWith("\nastra: Vou gravar o coro"));

  live::Message message;
  message.id = "m1";
  message.at = live::nowMs();
  message.text = "Mais suave, por favor";
  message.about = "Violas, bars 5-8";
  message.stop = true;
  scene.song.messages = {message};
  live::FeedLine& line = scene.tell("message", message.text, "Félix");
  line.human = true;
  line.message = "m1";
  scene.tell("reply", "Certo, já regravo", "opus").message = "m1";
  feed.show(&scene.song);
  CHECK(
      feed.text().endsWith(utf8("\nViolas, bars 5-8 \xe2\x80\x94 STOP: Mais suave, por favor [the "
                                "agent stops at its next command]\nopus: Certo, já regravo")));
  // One agent to the others: not what the human said.
  live::Message among;
  among.id = "m2";
  among.by = "astra";
  among.byKind = "agent";
  among.text = "Preciso do baixo antes";
  scene.song.messages.push_back(among);
  scene.tell("message", among.text, "astra").message = "m2";
  feed.show(&scene.song);
  CHECK(feed.text().contains("\nastra: Preciso do baixo antes [sent;"));
  // What becomes of a message shows there.
  scene.song.messages[0].delivered = live::nowMs();
  feed.show(&scene.song);
  CHECK(feed.text().contains("[delivered, not read yet]"));

  f.live.speak("pt");
  feed.show(&scene.song);
  CHECK(feed.text().contains(utf8("Você: Tempo 92 BPM")));
  CHECK(feed.text().contains(utf8("PARE: Mais suave, por favor [entregue, ainda não lida]")));
  feed.show(nullptr);
  CHECK(feed.text().isEmpty());
}

TEST_CASE("a message says how far it has come", "[ui][live][feed]") {
  LiveUi f;
  const std::int64_t at = live::nowMs() - 1000;
  const juce::String clock = ui::clockText(at);
  CHECK(clock.length() == 5);
  live::Message message;
  CHECK(LiveFeed::fate(message) == "sent; it arrives with the agent's next command");
  message.stop = true;
  CHECK(LiveFeed::fate(message) == "the agent stops at its next command");
  message.delivered = at;
  CHECK(LiveFeed::fate(message) == "delivered, not read yet");
  message.read = at;
  CHECK(LiveFeed::fate(message) == "read " + clock);
  message.readBy = "opus";
  CHECK(LiveFeed::fate(message) == "read by opus " + clock);
  f.live.speak("pt");
  CHECK(LiveFeed::fate(message) == "lida por opus " + clock);
  message.readers = {{"opus", at}, {"mixer", at + 5}};
  CHECK(LiveFeed::fate(message) == "lida por opus e mixer " + clock);
  message.hold = true;
  CHECK(LiveFeed::fate(message).endsWith(utf8("\xc2\xb7 o trabalho espera você")));
  message.replies.push_back({at, "opus", "Certo"});
  CHECK(LiveFeed::fate(message) == utf8("respondida \xc2\xb7 o trabalho espera você"));
  message.released = at;
  CHECK(LiveFeed::fate(message) == "respondida");
  message.replies.clear();
  message.read = 0;
  message.goOn = true;  // before the agent had seen it
  CHECK(LiveFeed::fate(message) == "encerrada; o agente pode continuar");
  message = {};
  CHECK(LiveFeed::fate(message) == utf8("enviada; chega com o próximo comando do agente"));
  message.stop = true;
  CHECK(LiveFeed::fate(message) == utf8("o agente para no próximo comando"));

  const juce::Time before(2024, 11, 25, 14, 32);
  CHECK(ui::clockText(before.toMilliseconds()) == "25/12 14:32");
}

TEST_CASE("a line with something to listen to plays it", "[ui][live][feed]") {
  LiveUi f;
  LiveFeed feed;
  std::vector<std::string> played;
  feed.onPlay = [&](const std::string& take) { played.push_back(take); };
  Scene scene;
  scene.tell("edit", "Violas: 48 notes in bars 1-8");
  scene.tell("recording", "Violas: recorded 0:24").take = "r1";
  scene.tell("measure", "Measured the sound");
  scene.tell("say", "Violas: ready").take = "s1";
  feed.setSize(400, 300);
  feed.show(&scene.song);
  juce::Component& rows = *WindowFixture::find<juce::Viewport>(feed)->getViewedComponent();
  const auto lines = hands(rows, {200, 0}, {200, rows.getHeight()});
  REQUIRE(lines.size() == 2);
  clickAt(rows, lines[0]);
  clickAt(rows, lines[1]);
  CHECK(played == std::vector<std::string>{"r1", "s1"});
  clickAt(rows, {200, 8});
  drag(rows, lines[0], lines[0].translated(60, 0));  // that was no click
  CHECK(played.size() == 2);

  // The one that plays has a mark of its own.
  const auto image = [&] { return imageOf(rows); };
  const auto marks = [&] {
    return countPixels(image(), rows.getLocalBounds().withLeft(rows.getWidth() - 40),
                       [](juce::Colour colour) { return colour == theme::meterLow; });
  };
  CHECK(marks() == 0);
  feed.setPlaying("r1");
  CHECK(marks() > 10);
  feed.setPlaying({});
  CHECK(marks() == 0);
}

TEST_CASE("the feed follows the newest line unless the human reads further up",
          "[ui][live][feed]") {
  LiveUi f;
  LiveFeed feed;
  feed.setSize(400, 200);
  Scene scene;
  for (int i = 0; i < 40; ++i)
    scene.tell("edit", "Violas: " + std::to_string(i) + " notes");
  feed.show(&scene.song);
  juce::Viewport& view = *WindowFixture::find<juce::Viewport>(feed);
  const auto atEnd = [&] {
    return view.getViewPositionY() + view.getViewHeight() >= view.getViewedComponent()->getHeight();
  };
  REQUIRE(view.getViewedComponent()->getHeight() > 400);
  CHECK(atEnd());
  scene.tell("edit", "one more");
  feed.show(&scene.song);
  CHECK(atEnd());

  view.setViewPosition(0, 100);
  scene.tell("edit", "and another");
  feed.show(&scene.song);
  CHECK(view.getViewPositionY() == 100);
  view.setViewPosition(0, 100000);
  scene.tell("edit", "the last");
  feed.show(&scene.song);
  CHECK(atEnd());
}

TEST_CASE("the feed stays at its newest line when it gets less room", "[ui][live][feed]") {
  LiveUi f;
  LiveFeed feed;
  feed.setSize(400, 300);
  Scene scene;
  for (int i = 0; i < 40; ++i)
    scene.tell("edit", "Violas: " + std::to_string(i) + " notes");
  feed.show(&scene.song);
  juce::Viewport& view = *WindowFixture::find<juce::Viewport>(feed);
  const auto atEnd = [&] {
    return view.getViewPositionY() + view.getViewHeight() >= view.getViewedComponent()->getHeight();
  };
  REQUIRE(atEnd());
  // A question comes up above the message box, or the human makes the window smaller.
  feed.setSize(400, 240);
  CHECK(atEnd());
  feed.setSize(300, 240);
  CHECK(atEnd());
  feed.setSize(500, 500);
  CHECK(atEnd());
  // Whoever reads further up stays there.
  view.setViewPosition(0, 50);
  feed.setSize(500, 400);
  CHECK(view.getViewPositionY() == 50);
}

TEST_CASE("the feed of another song begins at its newest line", "[ui][live][feed]") {
  LiveUi f;
  LiveFeed feed;
  feed.setSize(400, 200);
  Scene first;
  Scene second;
  first.song.keys = {"name:samuel"};
  second.song.keys = {"name:refrao"};
  for (int i = 0; i < 40; ++i) {
    first.tell("edit", "Violas: " + std::to_string(i) + " notes");
    second.tell("edit", "Baixo: " + std::to_string(i) + " notes");
  }
  feed.show(&first.song);
  juce::Viewport& view = *WindowFixture::find<juce::Viewport>(feed);
  view.setViewPosition(0, 100);  // the human reads something there
  feed.show(&second.song);
  CHECK(view.getViewPositionY() + view.getViewHeight() >= view.getViewedComponent()->getHeight());
}

// --- the widgets -------------------------------------------------------------------------

TEST_CASE("the panel says in large letters what is being done", "[ui][live][widgets]") {
  LiveUi f;
  NowPanel panel;
  panel.setSize(500, 140);
  Scene scene;
  const auto show = [&] {
    panel.show(&scene.song, scene.snapshot);
    imageOf(panel);
  };
  panel.show(nullptr, scene.snapshot);
  CHECK(panel.headline() == "No agent is at work");
  const int alone = panel.heightNeeded();

  scene.song.lastWork = live::nowMs() - 60000;
  show();
  CHECK(panel.headline() == "Between two recordings");  // it puts files together, or thinks
  scene.song.lastWork = live::nowMs() - 3600000;
  show();
  CHECK(panel.headline() == "Nothing is running");
  CHECK(panel.detail().contains(ui::clockText(scene.song.lastWork)));
  scene.add(1, "Violas", oneTrack("k", "k", 32));
  show();
  CHECK(panel.headline() == "The agent is thinking");
  CHECK(panel.heightNeeded() == alone);

  live::Doing recording;
  recording.pid = 1;
  recording.text = "recording";
  recording.what = "Violas";
  recording.by = "opus";
  recording.recording = true;
  recording.fraction = 0.504;
  recording.endBeat = 32;
  scene.song.doing = {recording};
  show();
  CHECK(panel.headline() == "Recording Violas");
  CHECK(panel.detail() == utf8("bars 1-8  \xc2\xb7  50%  \xc2\xb7  opus"));

  live::Doing loading;
  loading.text = "loading Kontakt 8";
  scene.song.doing.push_back(loading);
  show();
  const int withOne = panel.heightNeeded();
  CHECK(withOne > alone);
  // With a dozen side by side there is still room for the song.
  for (int i = 0; i < 10; ++i)
    scene.song.doing.push_back(loading);
  show();
  CHECK(panel.heightNeeded() <= alone + 3 * (withOne - alone));
  scene.song.doing = {loading};
  show();
  CHECK(panel.headline() == "Loading Kontakt 8");
  CHECK(panel.detail().isEmpty());

  scene.song.saidText = "Vou gravar as cordas";
  scene.song.step = 3;
  scene.song.of = 8;
  show();
  CHECK(panel.heightNeeded() > alone);

  f.live.speak("pt");
  scene.song.doing = {recording};
  scene.song.doing[0].text = "gravando";
  show();
  CHECK(panel.headline() == "Gravando Violas");
  CHECK(panel.detail() == utf8("compassos 1-8  \xc2\xb7  50%  \xc2\xb7  opus"));
  scene.song.doing.clear();
  show();
  CHECK(panel.headline() == utf8("O agente está pensando"));
}

TEST_CASE("chips wrap around and are chosen with a click", "[ui][live][widgets]") {
  LiveUi f;
  ChipRow row(true);
  std::vector<std::string> chosen;
  row.onChoose = [&](const std::string& id) { chosen.push_back(id); };
  CHECK(row.isEmpty());
  CHECK(row.heightFor(500) == 0);
  row.show("Finished parts:", {{"a", "Violinos", false, false},
                               {"b", "Violas", true, false},
                               {"c", "Contrabaixos", false, true}});
  CHECK_FALSE(row.isEmpty());
  const int oneLine = row.heightFor(600);
  CHECK(row.heightFor(200) > oneLine);
  row.setSize(600, oneLine);
  imageOf(row);
  auto chips = chipsIn(row);
  REQUIRE(chips.size() == 3);
  for (const auto& chip : chips)
    clickAt(row, chip);
  CHECK(chosen == std::vector<std::string>{"a", "b", "c"});
  clickAt(row, {4, 12});  // the caption
  CHECK(chosen.size() == 3);
  clickAgainAt(row, chips[0]);
  CHECK(chosen.size() == 3);
  drag(row, chips[0], chips[1]);  // let go elsewhere
  CHECK(chosen.size() == 3);

  // What was pressed is meant, though the row changes before the button is let go.
  const auto change = [&](std::vector<ChipRow::Chip> to) {
    row.mouseDown(mouseAt(row, chips[0], chips[0]));
    row.show("Finished parts:", std::move(to));
    row.mouseUp(mouseAt(row, chips[0], chips[0]));
    row.show("Finished parts:", {{"a", "Violinos", false, false},
                                 {"b", "Violas", true, false},
                                 {"c", "Contrabaixos", false, true}});
  };
  change({{"d", "Violoncelos", false, false}, {"a", "Violinos", false, false}});
  CHECK(chosen == std::vector<std::string>{"a", "b", "c", "a"});
  change({{"d", "Violoncelos", false, false}});
  CHECK(chosen.size() == 4);

  // Choosing may change the row itself.
  row.onChoose = [&](const std::string& id) {
    row.show("Finished parts:", {});
    chosen.push_back(id);
  };
  clickAt(row, chips[2]);
  CHECK(chosen.back() == "c");
  CHECK(row.isEmpty());
  // One name that is wider than the row stays in it.
  row.show("Finished parts:",
           {{"a", "Primeiros violinos em divisi com surdina e tremolo", false, false}});
  row.setSize(150, row.heightFor(150));
  for (int y = 0; y < row.getHeight(); y += 4)
    CHECK(hands(row, {0, y}, {row.getWidth(), y}).size() <= 1);
  CHECK(hands(row, {20, 0}, {20, row.getHeight()}).size() == 1);
}

TEST_CASE("chips for which there is no room are behind a last one", "[ui][live][widgets]") {
  LiveUi f;
  ChipRow row(false);
  std::vector<std::string> chosen;
  row.onChoose = [&](const std::string& id) { chosen.push_back(id); };
  std::vector<ChipRow::Chip> songs;
  for (const char* name : {"Neblina", "Samuel", "Canção do mar", "Valsa em Lá menor", "Campos"})
    songs.push_back({name, utf8(name), false, false});
  row.show("Others:", songs);
  for (int rows = 1; rows <= 3; ++rows)
    for (int width = 90; width <= 700; width += 10) {
      row.setSize(width, ChipRow::heightOfRows(rows));
      chosen.clear();
      std::size_t boxes = 0;
      for (int line = 0; line < rows; ++line) {
        const int y = ChipRow::heightOfRows(line) + (line > 0 ? 5 : 0) + 12;
        const auto found = hands(row, {0, y}, {width - 1, y});
        boxes += found.size();
        for (const auto& at : found)
          if (at != found.back() || line < rows - 1 || row.heightFor(width) <= row.getHeight())
            clickAt(row, at);
      }
      INFO(rows << " rows, " << width << " wide, " << boxes << " boxes");
      if (row.heightFor(width) <= row.getHeight()) {
        CHECK(boxes == songs.size());
        CHECK(chosen.size() == songs.size());
      } else {
        CHECK(boxes == chosen.size() + 1);
        CHECK(chosen.size() < songs.size());
      }
      for (std::size_t i = 0; i < chosen.size(); ++i)
        CHECK(chosen[i] == songs[i].id);
    }
}

TEST_CASE("work on a song for which there is no chip shows at the last one", "[ui][live][widgets]") {
  LiveUi f;
  ChipRow row(false);
  const auto lit = [&](std::size_t working) {
    std::vector<ChipRow::Chip> songs;
    for (const char* name : {"Neblina", "Samuel", "Valsa", "Campos", "Cinzas"})
      songs.push_back({name, utf8(name), false, songs.size() == working});
    row.show({}, songs);
    row.setSize(170, ChipRow::heightOfRows(1));
    return countPixels(imageOf(row), row.getLocalBounds(),
                       [](juce::Colour colour) { return colour == theme::solo; });
  };
  CHECK(lit(99) == 0);
  CHECK(lit(0) > 10);
  CHECK(lit(4) > 10);
  // It is in the row, whose height has not changed.
  REQUIRE(row.heightFor(170) > row.getHeight());
  CHECK_FALSE(chipsIn(row).empty());
}

TEST_CASE("a click in the play bar goes to that place", "[ui][live][widgets]") {
  LiveUi f;
  PlayBar bar;
  bar.setSize(200, 34);
  std::vector<double> places;
  bar.onSeek = [&](double seconds) { places.push_back(seconds); };
  const auto draw = [&] { return imageOf(bar); };
  draw();
  clickAt(bar, {100, 10});
  CHECK(places.empty());  // nothing plays

  TakePlayer::State state;
  state.id = "mix";
  state.label = "Mix of 14:32";
  state.asked = true;
  bar.show(state);  // it is being opened
  draw();
  clickAt(bar, {100, 10});
  CHECK(places.empty());
  state.length = 80;
  state.position = 20;
  bar.show(state);
  const juce::Image quarter = draw();
  CHECK(quarter.getPixelAt(46, 3) != quarter.getPixelAt(54, 3));
  clickAt(bar, {100, 10});
  clickAt(bar, {0, 10});
  bar.mouseDown(mouseAt(bar, {900, 10}, {900, 10}));
  CHECK(places == std::vector<double>{40, 0, 80});

  state = {};
  state.error = "No sound device can be opened";
  bar.show(state);
  const juce::Image error = draw();
  CHECK(countPixels(error, error.getBounds(), [](juce::Colour colour) {
          return colour.getRed() > 200 && colour.getGreen() < 140;
        }) > 20);
  clickAt(bar, {100, 10});
  CHECK(places.size() == 3);
}

TEST_CASE("a notice asks with up to two buttons and is gone without a text",
          "[ui][live][widgets]") {
  LiveUi f;
  MaxDawLookAndFeel look;
  NoticeBar notice;
  notice.setLookAndFeel(&look);
  const juce::ScopeGuard over{[&] { notice.setLookAndFeel(nullptr); }};
  CHECK(notice.heightFor(400) == 0);
  int yes = 0;
  int no = 0;
  notice.show("question", "Shall it be rendered?",
              {{"Render it", [&] { ++yes; }}, {"Not now", [&] { ++no; }}});
  CHECK(notice.key() == "question");
  notice.setSize(500, notice.heightFor(500));
  imageOf(notice);
  auto& first = WindowFixture::button(notice, "Render it");
  auto& second = WindowFixture::button(notice, "Not now");
  CHECK(first.isVisible());
  CHECK(second.isVisible());
  CHECK_FALSE(first.getBounds().intersects(second.getBounds()));
  CHECK(notice.getLocalBounds().contains(first.getBounds().getUnion(second.getBounds())));
  first.triggerClick();
  second.triggerClick();
  WindowFixture::waitFor([&] { return yes == 1 && no == 1; });
  notice.press(0);
  notice.press(7);  // there is none
  CHECK(yes == 2);

  // Longer texts, and progress with one button.
  const juce::String text =
      "There is no mix yet. A copy of the project can be rendered: its instruments are loaded a "
      "second time.";
  notice.show("question", text, {{"Render it", [&] { ++yes; }}});
  CHECK(notice.heightFor(300) > notice.heightFor(900));
  CHECK_FALSE(second.isVisible());
  notice.show("now", "Rendering 40%", {{"Cancel", [&] { ++no; }}}, 0.4);
  CHECK(notice.text() == "Rendering 40%");
  notice.press(0);
  CHECK(no == 2);
  // Where the buttons would leave the text no room they are below it.
  notice.show("question", text, {{"Render it", {}}, {"Not now", {}}});
  for (const int width : {340, 420, 900}) {
    notice.setSize(width, notice.heightFor(width));
    imageOf(notice);
    CHECK(notice.getLocalBounds().contains(first.getBounds().getUnion(second.getBounds())));
    CHECK_FALSE(first.getBounds().intersects(second.getBounds()));
    CHECK((first.getY() > 40) == (width == 340));
  }
  // An answer may be the next question.
  notice.show("one", "One?", {{"Yes", [&] { notice.show("two", "Two?", {{"No", {}}}); }}});
  notice.press(0);
  CHECK(notice.key() == "two");
  notice.press(0);
  notice.hide();
  CHECK(notice.key().empty());
  CHECK(notice.heightFor(400) == 0);
  CHECK_FALSE(first.isVisible());
}

TEST_CASE("the button for the recordings says whether they are heard", "[ui][live][widgets]") {
  LiveUi f;
  SoundButton button;
  button.setSize(118, 34);
  const auto draw = [&] { return imageOf(button); };
  button.setOn(false);
  CHECK_FALSE(button.isOn());
  CHECK(button.getTitle() == "Recordings: muted");
  const juce::String muted = button.getTooltip();
  const juce::Image off = draw();
  button.setOn(true);
  CHECK(button.isOn());
  CHECK(button.getTitle() == "Recordings: on");
  CHECK(button.getTooltip() != muted);
  CHECK(draw().getPixelAt(100, 4) != off.getPixelAt(100, 4));

  f.live.speak("pt");
  SoundButton human;
  human.setOn(false);
  CHECK(human.getButtonText() == utf8("Gravações"));
  CHECK(human.getTitle() == utf8("Gravações: mudas"));
}

// --- NowRenderer -------------------------------------------------------------------------

TEST_CASE("only instruments and effects of other makers need care before they are loaded twice",
          "[ui][live][now]") {
  LiveUi f;
  const auto slot = [](const std::string& plugin) {
    PluginSlot out;
    out.id = "p9";
    out.plugin = plugin;
    return out;
  };
  Project project = oneTrack("Refrão", "Violas", 16);
  CHECK_FALSE(NowRenderer::usesPlugins(project));
  project.tracks[0].instrument = slot("builtin:synth");
  project.tracks[0].fx = {slot("builtin:reverb")};
  project.master.fx = {slot("builtin:compressor")};
  CHECK_FALSE(NowRenderer::usesPlugins(project));
  live::HostSeen host;
  host.pid = currentProcessId();
  CHECK(NowRenderer::memoryProblem(host, project).isEmpty());

  Project instrument = project;
  instrument.tracks[0].instrument = slot("vst3:Kontakt 8");
  CHECK(NowRenderer::usesPlugins(instrument));
  Project effect = project;
  effect.tracks[0].fx.push_back(slot("vst2:Reverb"));
  CHECK(NowRenderer::usesPlugins(effect));
  Project master = project;
  master.master.fx.push_back(slot("vst3:Limiter"));
  CHECK(NowRenderer::usesPlugins(master));

#if JUCE_WINDOWS
  // How much is free is up to the computer: what is said has to fit it.
  MEMORYSTATUSEX memory{};
  memory.dwLength = sizeof(memory);
  REQUIRE(GlobalMemoryStatusEx(&memory) != 0);
  const double free = static_cast<double>(memory.ullAvailPhys) / (1024.0 * 1024.0 * 1024.0);
  f.live.speak("pt");
  const juce::String problem = NowRenderer::memoryProblem(host, instrument);
  INFO(free << " GB: " << problem);
  if (free < 3)
    CHECK(problem.startsWith(utf8("Falta memória para carregar os instrumentos outra vez: ")));
  if (free > 6) CHECK(problem.isEmpty());
#endif
}

// --- LiveComponent: what it shows --------------------------------------------------------

TEST_CASE("the live window shows the song an agent works on", "[ui][live][window]") {
  LiveWindowFixture f;
  LiveComponent& window = f.open();
  f.waitUntilRead();
  CHECK(window.song() == nullptr);
  CHECK(window.now().headline() == "No agent is at work");
  CHECK_FALSE(f.button("Send").isEnabled());
  CHECK_FALSE(f.button("Stop and send").isEnabled());

  HostFiles violinos(11, f.violinos, oneTrack("k", "k", 32));
  violinos.did("edit", "Violinos: 32 notes in bars 1-8").write();
  f.waitForSong("Samuel");
  CHECK(f.title == "Samuel");
  CHECK(window.now().headline() == "Between two recordings");
  CHECK(namesOf(window.picture()) == std::vector<std::string>{"Violinos"});
  CHECK(window.feed().text() == "Violinos: 32 notes in bars 1-8");
  CHECK(f.partChips().isEmpty());
  CHECK(f.button("Send").isEnabled());

  // The next instrument comes from another host, which is still at it.
  HostFiles violas(12, f.violas, oneTrack("k", "k", 16));
  violas.running()
      .did("edit", "Violas: 16 notes in bars 1-4")
      .does("loading Kontakt 8", 0.25)
      .write();
  f.waitFor([&] { return window.picture().lanes().size() == 2; });
  CHECK(namesOf(window.picture()) == std::vector<std::string>{"Violinos", "Violas"});
  CHECK(window.now().headline() == "Loading Kontakt 8 Violas");
  CHECK(window.now().detail().startsWith("25%"));
  handOver(f.violinos, "Violinos",
           writeSound(f.live.outside() / "v.wav", 0.5, steady(0.2f), 1, 8000));
  f.waitFor([&] { return !f.partChips().isEmpty(); });
  CHECK(chipsIn(f.partChips()).size() == 1);
  CHECK(window.feed().text().endsWith("\nViolinos: ready"));
  CHECK(window.picture().lanes()[0].take == window.song()->parts.at(0).id);

  // Clicking the part plays it, and clicking it again stops it.
  clickAt(f.partChips(), chipsIn(f.partChips()).at(0));
  f.waitFor([&] { return f.playing() == window.song()->parts.at(0).id; });
  CHECK(window.player().state().label == "Violinos");
}

TEST_CASE("the live window goes with the agent from one song to the next", "[ui][live][window]") {
  LiveWindowFixture f;
  const std::int64_t now = live::nowMs();
  HostFiles(11, f.violinos, oneTrack("k", "k", 32), now - 3600000).write();
  LiveComponent& window = f.openWith("Samuel");
  HostFiles other(12, f.refrao, oneTrack("Refrão", "Baixo", 32), now);
  other.write();
  f.waitForSong("Refrão");
  CHECK(f.title == utf8("Refrão"));
  f.waitFor([&] { return namesOf(window.picture()) == std::vector<std::string>{"Baixo"}; });
  CHECK(chipsIn(f.songChips()).size() == 1);  // the one before

  // Two agents side by side do not make it jump to and fro.
  HostFiles(11, f.violinos, oneTrack("k", "k", 32), now + 20000).write();
  f.waitUntilRead();
  CHECK(f.shownSong() == "Refrão");
  HostFiles(11, f.violinos, oneTrack("k", "k", 32), now + 90000).write();
  f.waitForSong("Samuel");
}

TEST_CASE("when a song is over the live window goes on with the next at once",
          "[ui][live][window]") {
  LiveWindowFixture f;
  const std::int64_t now = live::nowMs();
  HostFiles(11, f.violinos, oneTrack("k", "k", 32), now).write();
  f.openWith("Samuel");
  HostFiles next(12, f.refrao, oneTrack("Refrão", "Baixo", 32), now + 1000);
  next.write();
  f.waitUntilRead();
  CHECK(f.shownSong() == "Samuel");  // it may well go on
  next.running().does("gravando", 0.4).write();
  f.waitForSong("Refrão");
}

TEST_CASE("the live window stays with the song the human writes about", "[ui][live][window]") {
  LiveWindowFixture f;
  const std::int64_t now = live::nowMs();
  HostFiles(11, f.violinos, oneTrack("k", "k", 32), now - 3600000).write();
  LiveComponent& window = f.openWith("Samuel");
  f.type("Os violinos ");
  HostFiles other(12, f.refrao, oneTrack("Refrão", "Baixo", 32), now);
  other.write();
  f.waitUntilRead();
  CHECK(f.shownSong() == "Samuel");
  CHECK(window.messageField().getText() == "Os violinos ");
  f.type("mais suaves");
  window.send(false);
  REQUIRE(live::messages().size() == 1);
  CHECK(live::messages(f.violinos.keys).size() == 1);

  // The same while something is selected to talk about.
  other.works(now - 7200000).write();
  f.waitForSong("Samuel");
  clickAt(window.picture(), onName(window.picture(), 0));
  REQUIRE(window.picture().about() == "Violinos");
  other.works(now).write();
  f.waitUntilRead();
  CHECK(f.shownSong() == "Samuel");
  window.picture().clearSelection();
  // They wait for an answer there.
  other.works(now + 1).write();
  f.waitUntilRead();
  CHECK(f.shownSong() == "Samuel");
  live::answer("m1", "opus", "Certo");
  f.waitForSong("Refrão");
}

TEST_CASE("the live window stays when a sentence turns out to be about another song",
          "[ui][live][window]") {
  LiveWindowFixture f;
  const std::int64_t now = live::nowMs();
  live::Identity mar;
  mar.instance = "default";
  mar.keys = {"project:d:/mar"};
  mar.title = "Mar";
  live::Identity neblina = mar;
  neblina.keys = {"project:d:/neblina"};
  neblina.title = "Neblina";
  const auto host = [&](const live::Identity& who) {
    HostFiles files(11, who, oneTrack(who.title, "Baixo", 32));
    files.status["instances"] = files::toUtf8(instancesDirectory());
    return files;
  };
  HostFiles first = host(mar);
  first.status["worked"] = {now - 1000, now - 1000};
  first.write();
  record(mar, "Baixo", 1, false, now - 500);
  live::Said said;
  said.by = "opus";
  said.keys = {"song:neblina"};
  said.beside = mar.keys;
  said.instance = "default";
  said.title = "Neblina";
  said.text = "Vou começar a Neblina";
  live::tell(said, {});
  LiveComponent& window = f.openWith("Mar");
  f.waitFor([&] { return window.song()->saidText == said.text; });
  f.type("O baixo do Mar mais grave");

  HostFiles second = host(neblina);
  second.status["worked"] = {live::nowMs() + 1000, live::nowMs() + 1000};
  second.status["before"] = json::array({{{"keys", mar.keys}, {"title", "Mar"}, {"worked", {now - 1000, now - 1000}}}});
  second.works(live::nowMs() + 1000).write();
  f.waitUntilRead();
  REQUIRE(f.shownSong() == "Mar");
  CHECK(window.song()->saidText.empty());
  window.send(false);
  REQUIRE(live::messages().size() == 1);
  CHECK(live::messages(mar.keys).size() == 1);
  CHECK(live::messages(neblina.keys).empty());
}

TEST_CASE("the live window stays with the song the human listens to", "[ui][live][window]") {
  LiveWindowFixture f;
  const std::int64_t now = live::nowMs();
  HostFiles(11, f.violinos, oneTrack("k", "k", 32), now - 3600000).write();
  const std::string mix = record(f.violinos, "Samuel", 60, true, now - 3600000);
  LiveComponent& window = f.openWith("Samuel");
  f.waitFor([&] { return window.song()->mixes.size() == 1; });
  window.listen();
  f.waitFor([&] { return f.playing() == mix; });
  HostFiles other(12, f.refrao, oneTrack("Refrão", "Baixo", 32), now);
  other.write();
  f.waitUntilRead();
  CHECK(f.shownSong() == "Samuel");
  CHECK_FALSE(f.only<PlayBar>().label().startsWith("Samuel: "));

  // Who goes elsewhere meanwhile sees whose sound that is.
  clickAt(f.songChips(), chipsIn(f.songChips()).at(0));
  REQUIRE(f.shownSong() == "Refrão");
  f.waitFor([&] { return f.only<PlayBar>().label().startsWith("Samuel: Mix of "); });
  clickAt(f.songChips(), chipsIn(f.songChips()).at(0));
  REQUIRE(f.shownSong() == "Samuel");
  window.listen();
  f.waitFor([&] { return f.playing().empty(); });
}

TEST_CASE("the song that the human chooses is shown and stays", "[ui][live][window]") {
  LiveWindowFixture f;
  const std::int64_t now = live::nowMs();
  // Made an hour ago; an agent works on another one now.
  HostFiles(11, f.violinos, oneTrack("k", "k", 32), now - 3600000).write();
  HostFiles other(12, f.refrao, oneTrack("Refrão", "Baixo", 32), now);
  other.write();
  LiveComponent& window = f.openWith("Refrão");
  REQUIRE(chipsIn(f.songChips()).size() == 1);
  clickAt(f.songChips(), chipsIn(f.songChips()).at(0));
  CHECK(f.shownSong() == "Samuel");
  other.works(now + 1).write();
  f.waitUntilRead();
  CHECK(f.shownSong() == "Samuel");
  CHECK(soon([&] { return namesOf(window.picture()) == std::vector<std::string>{"Violinos"}; }));
}

TEST_CASE("the chips of the songs keep their places while the agents take turns", "[ui][live][window]") {
  LiveWindowFixture f;
  const std::int64_t now = live::nowMs();
  HostFiles(11, f.violinos, oneTrack("k", "k", 32), now).write();
  HostFiles refrao(12, f.refrao, oneTrack("Refrão", "Baixo", 32), now - 10000);
  refrao.write();
  HostFiles cinzas(13, live::identityFromNames("default", "Cinzas"), oneTrack("Cinzas", "Baixo", 32), now - 20000);
  cinzas.write();
  f.openWith("Samuel");
  f.waitUntilRead();
  REQUIRE(chipsIn(f.songChips()).size() == 2);
  cinzas.works(now - 5000).write();
  f.waitUntilRead();
  REQUIRE(f.window->song()->title == "Samuel");
  clickAt(f.songChips(), chipsIn(f.songChips()).at(0));
  CHECK(f.shownSong() == "Refrão");
}

TEST_CASE("the rows of songs and parts keep their captions when something new comes in",
          "[ui][live][window]") {
  LiveWindowFixture f;
  HostFiles(11, f.violinos, oneTrack("k", "k", 32)).write();
  HostFiles(12, f.refrao, oneTrack("Refrão", "Baixo", 32)).write();
  handOver(f.violinos, "Violinos",
           writeSound(f.live.outside() / "v.wav", 0.5, steady(0.2f), 1, 8000));
  LiveComponent& window = f.openWith("Samuel");
  window.update();
  // "Others:" and "Finished parts:" are in front of the names.
  const auto front = [](ChipRow& row) {
    for (int x = 0; x < row.getWidth(); ++x) {
      row.mouseMove(mouseAt(row, {x, 12}, {x, 12}));
      if (row.getMouseCursor() == juce::MouseCursor::PointingHandCursor) return x;
    }
    return -1;
  };
  CHECK(front(f.songChips()) > 20);
  CHECK(front(f.partChips()) > 40);
}

TEST_CASE("the lanes of the picture keep their places while hosts take turns",
          "[ui][live][window]") {
  LiveWindowFixture f;
  const std::int64_t now = live::nowMs();
  HostFiles violinos(11, f.violinos, oneTrack("k", "k", 32), now - 3000);
  HostFiles violas(12, f.violas, oneTrack("k", "k", 32), now - 2000);
  violinos.status["startedAt"] = 1000;
  violas.status["startedAt"] = 2000;
  violinos.write();
  violas.write();
  LiveComponent& window = f.openWith("Samuel");
  REQUIRE(namesOf(window.picture()) == std::vector<std::string>{"Violinos", "Violas"});
  drag(window.picture(), inBar(window.picture(), 3, 0), inBar(window.picture(), 4, 0));
  REQUIRE(window.picture().about() == "Violinos, bars 3-4");

  violinos.works(now - 1000).write();
  f.waitUntilRead();
  CHECK(namesOf(window.picture()) == std::vector<std::string>{"Violinos", "Violas"});
  CHECK(window.picture().about() == "Violinos, bars 3-4");
}

TEST_CASE("a host that begins again with an instrument does not make it disappear",
          "[ui][live][window]") {
  LiveWindowFixture f;
  const std::int64_t now = live::nowMs();
  HostFiles first(11, f.violinos, oneTrack("k", "k", 32), now - 3000);
  first.write();
  LiveComponent& window = f.openWith("Samuel");
  f.waitFor([&] { return window.picture().lanes().size() == 1; });
  drag(window.picture(), inBar(window.picture(), 3, 0), inBar(window.picture(), 4, 0));
  // The next attempt is another host, with an empty project at first.
  Project empty = smallProject("k");
  empty.tracks.clear();
  HostFiles(12, f.violinos, empty, now).write();
  f.waitUntilRead();
  REQUIRE(window.picture().lanes().size() == 1);
  CHECK(window.picture().lanes()[0].pid == 11);
  CHECK(window.picture().about() == "Violinos, bars 3-4");
  HostFiles(12, f.violinos, oneTrack("k", "k", 32), now + 1).write();
  f.waitFor([&] { return window.picture().lanes()[0].pid == 12; });
  CHECK(window.picture().about() == "Violinos, bars 3-4");
}

TEST_CASE("what the human points at is still that when another instrument joins",
          "[ui][live][window]") {
  LiveWindowFixture f;
  const std::int64_t now = live::nowMs();
  HostFiles(11, f.violinos, oneTrack("k", "k", 32), now - 3000).write();
  LiveComponent& window = f.openWith("Samuel");
  drag(window.picture(), inBar(window.picture(), 3, 0), inBar(window.picture(), 4, 0));
  REQUIRE(window.picture().about() == "Violinos, bars 3-4");
  f.type("Mais suave aqui");
  HostFiles(12, f.violas, oneTrack("k", "k", 32), now).write();
  f.waitFor([&] { return window.picture().lanes().size() == 2; });
  window.send(false);
  REQUIRE(live::messages().size() == 1);
  CHECK(live::messages()[0].about == "Violinos, bars 3-4");
}

TEST_CASE("a drag along one track stays in it in a narrow window", "[ui][live][window]") {
  LiveWindowFixture f;
  Project project = oneTrack("Refrão", "Piano", 32);
  for (const char* name : {"Baixo", "Violas", "Cellos", "Trompas", "Coro", "Flauta"})
    addNotes(project, addTrack(project, name), 0, 32, 32);
  HostFiles(11, f.refrao, project).write();
  LiveComponent& window = f.openWith("Refrão");
  window.setSize(620, 560);
  LivePicture& picture = window.picture();
  f.waitFor([&] { return picture.lanes().size() == 7; });
  const int height = picture.getHeight();
  // Along the lower edge of the fourth track.
  const int lane = (laneMiddle(picture, 1) - laneMiddle(picture, 0));
  const juce::Point<int> from{inBar(picture, 3, 3).x, kRuler + 4 * lane - 2};
  const juce::Point<int> to{inBar(picture, 4, 3).x, from.y};
  picture.mouseDown(mouseAt(picture, from, from));
  for (int step = 1; step <= 4; ++step) {
    picture.mouseDrag(mouseAt(picture, from + (to - from) * step / 4, from));
    CHECK(picture.getHeight() == height);
    window.update();
    CHECK(picture.getHeight() == height);
  }
  picture.mouseUp(mouseAt(picture, to, from));
  CHECK(picture.about() == "Cellos, bars 3-4");
  // The line that says so is there now.
  CHECK(WindowFixture::saysSomewhere(window, "Cellos, bars 3-4"));
  juce::Label& line = f.only<juce::Label>(
      [](juce::Label& label) { return label.getText().startsWith("About: "); });
  CHECK(line.isVisible());
  picture.clearSelection();
  CHECK_FALSE(line.isVisible());
}

TEST_CASE("the project can be opened when its host has a window to show", "[ui][live][window]") {
  LiveWindowFixture f;
  const fs::path folder = f.live.outside() / files::fromUtf8("Refrão");
  files::createDirectories(folder);
  HostFiles host(0, f.refrao, oneTrack("Refrão", "Baixo", 32));
  host.running().status["dir"] = files::toUtf8(folder);
  host.status["sound"] = true;
  host.write();
  f.openWith("Refrão");
  auto& open = f.button("Open in MaxDaw");
  CHECK_FALSE(open.isVisible());  // the folder has no launcher
  std::ofstream(folder / kLauncherFileName) << "x";
  host.works(live::nowMs() + 1).write();
  f.waitFor([&] { return open.isVisible(); });
  host.status["window"] = true;  // it is on the screen already
  host.write();
  f.waitFor([&] { return !open.isVisible(); });
}

// --- LiveComponent: talking --------------------------------------------------------------

TEST_CASE("a message goes to the agents of the song with what it points at", "[ui][live][talk]") {
  LiveWindowFixture f;
  HostFiles(11, f.violinos, oneTrack("k", "k", 32)).write();
  LiveComponent& window = f.openWith("Samuel");
  drag(window.picture(), inBar(window.picture(), 5, 0), inBar(window.picture(), 8, 0));
  CHECK(WindowFixture::saysSomewhere(window, "About: Violinos, bars 5-8"));
  f.type("  Está agressivo demais, quero mais suave \n");
  f.press("Send");
  f.waitFor([] { return live::messages().size() == 1; });
  const live::Message message = live::messages()[0];
  CHECK(message.text == "Está agressivo demais, quero mais suave");
  CHECK(message.about == "Violinos, bars 5-8");
  CHECK(message.by == "Félix");
  CHECK(message.byKind == "human");
  CHECK(message.title == "Samuel");
  CHECK_FALSE(message.stop);
  CHECK(message.delivered == 0);
  // Every host of the song gets it, those of other songs do not.
  CHECK(live::messages(f.violas.keys).size() == 1);
  CHECK(live::messages(f.refrao.keys).empty());

  CHECK(window.messageField().isEmpty());
  CHECK(window.picture().about().isEmpty());
  CHECK_FALSE(WindowFixture::saysSomewhere(window, "About:"));
  f.waitFor([&] {
    return window.feed().text().contains("[sent; it arrives with the agent's next command]");
  });
  CHECK(
      window.feed().text().contains(utf8("Violinos, bars 5-8 \xe2\x80\x94 Está agressivo demais")));
  live::answer(message.id, "opus", "Certo, regravo com surdina");
  f.waitFor([&] { return window.feed().text().contains("[answered]"); });
  CHECK(window.feed().text().endsWith("\nopus: Certo, regravo com surdina"));
}

TEST_CASE("stop and send keeps the agents from going on, with or without words",
          "[ui][live][talk]") {
  LiveWindowFixture f;
  HostFiles(11, f.violinos, oneTrack("k", "k", 32)).write();
  LiveComponent& window = f.openWith("Samuel");
  window.send(false);  // there is nothing to say
  CHECK(live::messages().empty());
  f.type("Pare: o tom está errado");
  f.press("Stop and send");
  f.waitFor([] { return live::messages().size() == 1; });
  CHECK(live::messages()[0].stop);
  CHECK(live::messages()[0].text == "Pare: o tom está errado");
  CHECK(window.messageField().isEmpty());

  // Twice in one place is once: without words the agents would wait for more of them.
  window.send(true);
  CHECK(live::messages().size() == 1);
  std::this_thread::sleep_for(std::chrono::milliseconds(1600));
  window.send(true);
  REQUIRE(live::messages().size() == 2);
  CHECK(live::messages()[1].stop);
  CHECK(live::messages()[1].text == "Stop here and wait for me: I want to say something.");
  f.live.speak("pt");
  std::this_thread::sleep_for(std::chrono::milliseconds(1600));
  window.send(true);
  REQUIRE(live::messages().size() == 3);
  CHECK(live::messages()[2].text == "Pare aqui e espere: quero falar uma coisa.");
  CHECK(live::unread(live::messages(f.violinos.keys), "opus").size() == 3);
}

TEST_CASE("stop without words lets nobody go on before the human says so", "[ui][live][talk]") {
  LiveWindowFixture f;
  HostFiles(11, f.violinos, oneTrack("k", "k", 32)).write();
  LiveComponent& window = f.openWith("Samuel");
  drag(window.picture(), inBar(window.picture(), 3, 0), inBar(window.picture(), 4, 0));
  window.send(true);
  REQUIRE(live::messages().size() == 1);
  CHECK(live::messages()[0].holds());
  CHECK(window.picture().about() == "Violinos, bars 3-4");  // for what they are about to write
  f.waitFor([&] { return window.notice().key() == "hold:m1"; });
  live::answer("m1", "opus", "Parei");
  f.waitUntilRead();
  CHECK(f.only<NowPanel>().headline() == "The agent waits for you");
  CHECK(window.notice().key() == "hold:m1");
  SECTION("with a button") { f.press("Go on"); }
  SECTION("or with what they wanted to say") {
    f.type("Mais suave");
    window.send(false);
    CHECK(live::messages().back().about == "Violinos, bars 3-4");
  }
  f.waitFor([&] { return window.notice().key().empty(); });
  REQUIRE(live::messages().size() == 2);
  CHECK_FALSE(live::messages()[0].holds());
  CHECK_FALSE(live::messages()[1].stop);
}

TEST_CASE("with Go on there is nothing left that stops an agent", "[ui][live][talk]") {
  LiveWindowFixture f;
  HostFiles(11, f.violinos, oneTrack("k", "k", 32)).write();
  LiveComponent& window = f.openWith("Samuel");
  window.send(true);
  f.waitFor([&] { return window.notice().key() == "hold:m1"; });
  f.press("Go on");
  f.waitFor([&] { return window.notice().key().empty(); });
  const std::vector<live::Message> unread = live::unread(live::messages(), "opus");
  REQUIRE(unread.size() == 1);
  CHECK(unread[0].text == "Go on.");
  CHECK_FALSE(unread[0].stop);
}

TEST_CASE("what waits for the human is not hidden behind an answer to them",
          "[ui][live][talk]") {
  LiveWindowFixture f;
  const std::int64_t now = live::nowMs();
  HostFiles(11, f.violinos, oneTrack("k", "k", 32), now).write();
  HostFiles(12, f.refrao, oneTrack("Refrão", "Baixo", 32), now - 3600000).write();
  LiveComponent& window = f.openWith("Samuel");
  f.waitUntilRead();
  window.listen();
  REQUIRE(window.notice().key() == "nothing");
  SECTION("that the work has stopped") {
    window.send(true);
    f.waitFor([&] { return window.notice().key() == "hold:m1"; });
    // But what went wrong is said first.
    fs::rename(live::directory() / "messages", live::directory() / "elsewhere");
    std::ofstream(live::directory() / "messages") << "x";
    f.type("Mais suave");
    window.send(false);
    CHECK(window.notice().key() == "error");
  }
  SECTION("and what they ask for after it is answered") {
    window.send(true);
    f.waitFor([&] { return window.notice().key() == "hold:m1"; });
    window.listen();
    CHECK(window.notice().key() == "nothing");
    f.press("Close");
    f.waitFor([&] { return window.notice().key() == "hold:m1"; });
    f.press("Go on");
    f.waitFor([&] { return window.notice().key().empty(); });  // nor does the old one come back
  }
  SECTION("and is about the song that is shown") {
    clickAt(f.songChips(), chipsIn(f.songChips()).at(0));
    REQUIRE(f.shownSong() == "Refrão");
    CHECK(window.notice().key().empty());
  }
}

TEST_CASE("the keyboard is enough", "[ui][live][talk]") {
  LiveWindowFixture f;
  HostFiles(11, f.violinos, oneTrack("k", "k", 32)).write();
  const std::string mix = record(f.violinos, "Samuel", 20, true, live::nowMs() - 600000);
  LiveComponent& window = f.openWith("Samuel");
  f.waitFor([&] { return window.song()->mixes.size() == 1; });
  const auto press = [&](const juce::KeyPress& key) {
    // From the message box, where the keyboard mostly is, it goes on to the window.
    juce::Component& field = window.messageField();
    REQUIRE_FALSE(field.keyPressed(key));
    CHECK(window.keyPressed(key));
  };
  const juce::KeyPress listen(juce::KeyPress::spaceKey, juce::ModifierKeys::ctrlModifier, ' ');
  const juce::KeyPress recordings('M', juce::ModifierKeys::ctrlModifier, 13);
  press(listen);
  f.waitFor([&] { return f.playing() == mix; });
  press(listen);
  f.waitFor([&] { return f.playing().empty(); });
  press(recordings);
  CHECK(live::settings().sound);
  press(recordings);
  CHECK_FALSE(live::settings().sound);
  CHECK(window.messageField().isEmpty());
  CHECK_FALSE(window.keyPressed(juce::KeyPress('x')));
  f.waitForButton("Hear the song");
  for (const char* name : {"Hear the song", "Send", "Stop and send", "Options", "Recordings"})
    CHECK(f.button(name).getWantsKeyboardFocus());
}

TEST_CASE("Enter sends and Shift+Enter begins a new line", "[ui][live][talk]") {
  LiveWindowFixture f;
  HostFiles(11, f.violinos, oneTrack("k", "k", 32)).write();
  LiveComponent& window = f.openWith("Samuel");
  juce::Component& field = window.messageField();
  f.type("Mais suave");
  CHECK(field.keyPressed(
      juce::KeyPress(juce::KeyPress::returnKey, juce::ModifierKeys::shiftModifier, 0)));
  f.type("e mais lento");
  CHECK(live::messages().empty());
  CHECK(window.messageField().getText() == "Mais suave\ne mais lento");
  CHECK(field.keyPressed(juce::KeyPress(juce::KeyPress::returnKey)));
  REQUIRE(live::messages().size() == 1);
  CHECK(live::messages()[0].text == "Mais suave\ne mais lento");
  CHECK_FALSE(live::messages()[0].stop);
  field.keyPressed(juce::KeyPress(juce::KeyPress::returnKey));
  CHECK(live::messages().size() == 1);
}

TEST_CASE("Escape drops what the human points at, also from the message box", "[ui][live][talk]") {
  LiveWindowFixture f;
  HostFiles(11, f.violinos, oneTrack("k", "k", 32)).write();
  LiveComponent& window = f.openWith("Samuel");
  const auto select = [&] {
    drag(window.picture(), inBar(window.picture(), 5, 0), inBar(window.picture(), 8, 0));
    REQUIRE(window.picture().about().isNotEmpty());
  };
  select();
  window.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
  CHECK(window.picture().about().isEmpty());
  // The keyboard goes to the message box as soon as something is selected. What the box does
  // not use goes on to the window.
  select();
  juce::Component& field = window.messageField();
  if (!field.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)))
    window.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
  CHECK(soon([&] { return window.picture().about().isEmpty(); }));
}

TEST_CASE("the window offers to stop an agent that does not read what it was told",
          "[ui][live][talk]") {
  LiveWindowFixture f;
  const std::int64_t now = live::nowMs();
  HostFiles host(11, f.violinos, oneTrack("k", "k", 32), now);
  host.write();
  const auto tell = [&](const std::string& text, std::int64_t delivered, bool stop = false) {
    live::Message message;
    message.by = "Félix";
    message.keys = f.violinos.keys;
    message.text = text;
    message.stop = stop;
    message = live::send(message);
    message.delivered = delivered;
    live::writeObject(live::directory() / "messages" / (message.id + ".json"), message.toJson());
    return message.id;
  };
  tell("Just told", now - 30000);
  tell("Not there yet", 0);
  tell("It stops anyway", now - 180000, true);
  LiveComponent& window = f.openWith("Samuel");
  f.waitUntilRead();
  CHECK(window.notice().key().empty());
  const std::string late = tell("Mais suave", now - 180000);
  f.waitFor([&] { return window.notice().key() == "unread:" + late; });
  CHECK(window.notice().text().contains("Mais suave"));
  CHECK(window.notice().isVisible());
  f.press("Stop the agent");
  f.waitFor([&] { return window.notice().key().empty(); });
  CHECK_FALSE(window.notice().isVisible());
  CHECK(live::messages()[3].stop);

  // The human can also wait, and is not asked again.
  const std::string another = tell("Mais lento", now - 180000);
  f.waitFor([&] { return window.notice().key() == "unread:" + another; });
  f.press("Wait");
  f.waitFor([&] { return window.notice().key().empty(); });
  f.waitUntilRead();
  CHECK(window.notice().key().empty());
  CHECK_FALSE(live::messages()[4].stop);

  // Of a long one the beginning is quoted, and that it goes on can be seen.
  const std::string text =
      "Os violinos estão agressivos demais, quero algo mais suave e com menos ataque no começo de "
      "cada nota";
  const std::string longer = tell(text, now - 180000);
  f.waitFor([&] { return window.notice().key() == "unread:" + longer; });
  CHECK((window.notice().text().contains(toJuce(text)) ||
         window.notice().text().contains(utf8("\xe2\x80\xa6")) ||
         window.notice().text().contains("...")));
  // An agent that reads it after all: nothing to ask any more.
  live::markRead({longer}, "opus");
  f.waitFor([&] { return window.notice().key().empty(); });
  // An agent that has done nothing since had no chance to read it.
  host.works(now - 600000).write();
  f.waitUntilRead();
  tell("Mais uma", now - 180000);
  f.waitUntilRead();
  CHECK(window.notice().key().empty());
}

// --- LiveComponent: hearing --------------------------------------------------------------

TEST_CASE("the agent's recordings are heard only when the human wants to", "[ui][live][hear]") {
  LiveWindowFixture f;
  HostFiles(11, f.violinos, oneTrack("k", "k", 32)).write();
  record(f.violinos, "Violinos", 5, false, live::nowMs() - 3600000);
  LiveComponent& window = f.openWith("Samuel");
  auto& button = f.only<SoundButton>();
  CHECK_FALSE(button.isOn());
  const std::string first = record(f.violinos, "Violinos", 20);
  f.waitFor([&] { return window.song()->recordings.size() == 2; });
  CHECK(window.player().state().id.empty());
  CHECK(window.player().state().next.isEmpty());

  // The last one right away, the next ones when they are made.
  button.triggerClick();
  f.waitFor([&] { return f.playing() == first; });
  CHECK(button.isOn());
  CHECK(live::settings().sound);
  CHECK(window.player().state().label == "Recording: Violinos");
  CHECK_FALSE(window.player().state().asked);
  f.waitForButton("Hear the song");  // not "Stop": the human has not asked for this one
  record(f.violas, "Violas", 5);
  const std::string third = record(f.violas, "Violas", 20);
  f.waitFor([&] { return window.player().state().next == "Recording: Violas"; });
  f.waitFor([&] { return f.button("Next").isEnabled(); });
  f.waitFor([&] { return window.song()->recordings.size() == 4; });
  f.press("Next");
  f.waitFor([&] { return f.playing() == third; });

  button.triggerClick();
  f.waitFor([&] { return f.playing().empty(); });
  CHECK_FALSE(button.isOn());
  CHECK_FALSE(live::settings().sound);
  record(f.violas, "Violas", 5);
  f.waitFor([&] { return window.song()->recordings.size() == 5; });
  CHECK(window.player().state().id.empty());
  CHECK(window.player().state().next.isEmpty());
}

TEST_CASE("turning the recordings off leaves what the human asked for alone", "[ui][live][hear]") {
  LiveWindowFixture f;
  live::changeSettings([](live::Settings& settings) { settings.sound = true; });
  HostFiles(11, f.violinos, oneTrack("k", "k", 32)).write();
  const std::string mix = record(f.violinos, "Samuel", 30, true, live::nowMs() - 7200000);
  LiveComponent& window = f.openWith("Samuel");
  CHECK(f.only<SoundButton>().isOn());
  f.waitUntilRead();
  CHECK(window.player().state().id.empty());  // it was made before anybody looked
  window.listen();
  f.waitFor([&] { return f.playing() == mix; });
  record(f.violinos, "Violinos", 5);
  f.waitFor([&] { return window.player().state().next == "Recording: Violinos"; });
  CHECK(f.playing() == mix);
  window.setRecordingsHeard(false);
  CHECK(window.player().state().next.isEmpty());
  const double at = window.player().state().position;
  f.waitFor([&] { return window.player().state().position > at + 0.1; });
  CHECK(f.playing() == mix);
  CHECK(window.player().state().asked);
}

TEST_CASE("a take is heard once, and only while it is new", "[ui][live][hear]") {
  LiveWindowFixture f;
  live::changeSettings([](live::Settings& settings) { settings.sound = true; });
  const std::int64_t now = live::nowMs();
  LiveComponent& window = f.open();
  SECTION("not its copy after the agent's own file") {
    HostFiles host(11, f.violinos, oneTrack("k", "k", 32));
    const fs::path own = writeSound(f.live.outside() / "take.wav", 20, steady(0.2f), 1, 8000);
    host.did("recording", "Violinos: recorded 0:20", live::nowMs());
    host.status["log"]["events"].back()["file"] = files::toUtf8(own);
    host.write();
    f.waitForSong("Samuel");
    f.waitFor([&] { return !f.playing().empty(); });
    const std::string first = f.playing();
    const std::string copy = record(f.violinos, "Violinos", 20);
    const fs::path about = live::recordingsDirectory() / (copy + ".json");
    json content = live::readObject(about);
    content["source"] = files::toUtf8(own);
    live::writeObject(about, content);
    f.waitFor([&] {
      return window.song()->recordings.size() == 1 && window.song()->recordings[0].source == files::toUtf8(own) &&
             window.song()->recordings[0].id == copy;
    });
    f.waitUntilRead();
    CHECK(f.playing() == first);
    // Between the two files the copy can be seen without its source for a moment, but not here.
    CHECK(window.player().state().next.isEmpty());
  }
  SECTION("not when the human comes to the song long after") {
    HostFiles(11, f.violinos, oneTrack("k", "k", 32), now).write();
    HostFiles(12, f.refrao, oneTrack("Refrão", "Baixo", 32), now - 3600000).write();
    f.waitForSong("Samuel");
    // It was made after this window was opened, as far as it knows.
    f.waitUntilRead();
    record(f.refrao, "Baixo", 20, false, now - 6 * 60 * 1000);
    f.waitUntilRead();
    clickAt(f.songChips(), chipsIn(f.songChips()).at(0));
    REQUIRE(f.shownSong() == "Refrão");
    f.waitUntilRead();
    CHECK(f.playing().empty());
  }
}

TEST_CASE("nothing plays by itself while something else fills the screen", "[ui][live][hear]") {
  LiveWindowFixture f;
  live::changeSettings([](live::Settings& settings) { settings.sound = true; });
  HostFiles(11, f.violinos, oneTrack("k", "k", 32)).write();
  LiveComponent& window = f.openWith("Samuel");
  f.quiet = true;
  record(f.violinos, "Violinos", 5);
  f.waitFor([&] { return window.song()->recordings.size() == 1; });
  CHECK(window.player().state().id.empty());
  CHECK(window.player().state().next.isEmpty());
  // A finished part or mix that the agent hands over is there to be asked for.
  f.quiet = false;
  handOver(f.violinos, "Violinos",
           writeSound(f.live.outside() / "v.wav", 5, steady(0.2f), 1, 8000));
  f.waitFor([&] { return window.song()->parts.size() == 1; });
  CHECK(window.player().state().id.empty());
  CHECK(window.player().state().next.isEmpty());
}

TEST_CASE("hearing the song plays the mix, else all parts together, else the last recording",
          "[ui][live][hear]") {
  LiveWindowFixture f;
  HostFiles(11, f.violinos, oneTrack("k", "k", 32)).write();
  LiveComponent& window = f.openWith("Samuel");
  f.waitForButton("Hear the song");
  f.press("Hear the song");
  f.waitFor([&] { return window.notice().key() == "nothing"; });
  CHECK(window.notice().isVisible());
  CHECK(window.player().state().id.empty());
  f.press("Close");
  f.waitFor([&] { return !window.notice().isVisible(); });

  const std::string recording = record(f.violinos, "Violinos", 20);
  f.waitFor([&] { return window.song()->recordings.size() == 1; });
  window.listen();
  f.waitFor([&] { return f.playing() == recording; });
  CHECK(window.player().state().label == "Last recording: Violinos");
  CHECK(window.player().state().asked);
  // The button stops it then.
  f.waitForButton("Stop");
  f.press("Stop");
  f.waitFor([&] { return f.playing().empty(); });

  const fs::path audio = writeSound(f.live.outside() / "v.wav", 20, steady(0.2f), 1, 8000);
  handOver(f.violinos, "Violinos", audio);
  handOver(f.violas, "Violas", audio);
  f.waitFor([&] { return window.song()->parts.size() == 2; });
  window.listen();
  f.waitFor([&] { return f.playing() == "parts"; });
  CHECK(window.player().state().label == "2 parts together");
  window.listen();
  f.waitFor([&] { return f.playing().empty(); });

  const std::string mix = handOver(f.violas, {}, audio);
  f.waitFor([&] { return window.song()->mixes.size() == 1; });
  window.listen();
  f.waitFor([&] { return f.playing() == mix; });
  CHECK(window.player().state().label.startsWith("Mix of "));
  CHECK(window.notice().key().empty());
}

TEST_CASE("what the hosts recorded of each instrument is heard together, also after a mix",
          "[ui][live][hear]") {
  LiveWindowFixture f;
  const std::int64_t now = live::nowMs();
  HostFiles(11, f.violinos, oneTrack("k", "k", 32)).write();
  record(f.violinos, "Violinos", 20, false, now - 60000, /*wholePart=*/true);
  record(f.violas, "Violas", 20, false, now - 50000, /*wholePart=*/true);
  LiveComponent& window = f.openWith("Samuel");
  f.waitFor([&] { return window.song()->recordings.size() == 2; });
  window.listen();
  f.waitFor([&] { return f.playing() == "parts"; });
  CHECK(window.player().state().label == "2 parts together");
  CHECK(window.notice().key().empty());
  window.listen();
  f.waitFor([&] { return f.playing().empty(); });

  const std::string mix = record(f.violinos, "Samuel", 20, true, now - 40000);
  f.waitFor([&] { return window.song()->mixes.size() == 1; });
  window.listen();
  f.waitFor([&] { return f.playing() == mix; });
  CHECK(window.notice().key().empty());
  window.listen();
  f.waitFor([&] { return f.playing().empty(); });

  // The violas have been recorded again since.
  record(f.violas, "Violas", 20, false, now - 30000, /*wholePart=*/true);
  f.waitFor([&] { return window.song()->recordings.size() == 3; });
  window.listen();
  f.waitFor([&] { return f.playing() == mix; });
  CHECK(window.notice().key() == "newer");
  f.press("Hear the parts together");
  f.waitFor([&] { return f.playing() == "parts"; });
  CHECK(window.notice().key().empty());
}

TEST_CASE("the window does not wait for a host that is busy", "[ui][live][hear]") {
  LiveUi f;
  const fs::path instances = f.live.outside() / "instances";
  std::atomic<bool> asked = false;
  std::atomic<bool> over = false;
  const std::string token = RpcServer::generateToken();
  // It loads an instrument and answers when that is done.
  RpcServer server(token, [&](const std::string&, const json&) {
    asked = true;
    while (!over)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return json::object();
  });
  server.start();
  InstanceInfo info;
  info.name = "ni-samuel-violinos";
  info.pid = currentProcessId();
  info.port = server.port();
  info.token = token;
  info.version = kVersion;
  writeInstanceFile(info, instances);
  live::HostSeen host;
  host.pid = info.pid;
  host.instance = info.name;
  host.instances = instances;
  host.data = f.live.outside();
  auto renderer = std::make_unique<NowRenderer>(juce::File());
  renderer->start(host, "Version of now");
  WindowFixture::waitFor([&] { return asked.load(); });
  const auto began = std::chrono::steady_clock::now();
  renderer->start(host, "Version of now");  // pressed again: it is at work
  CHECK(renderer->status().running);
  renderer->cancel();
  renderer->start(host, "Version of now");  // and once more
  CHECK(renderer->status().running);
  renderer.reset();
  CHECK(std::chrono::steady_clock::now() - began < std::chrono::seconds(3));
  over = true;
  server.stop();
}

TEST_CASE("a project without plugins is heard as it is now, not as its last mix",
          "[ui][live][hear]") {
  LiveWindowFixture f;
  const std::int64_t now = live::nowMs();
  HostFiles host(0, f.refrao, oneTrack("Refrão", "Baixo", 32));
  host.running().did("edit", "Baixo: 32 notes in bars 1-8", now - 600000).write();
  const std::string mix = record(f.refrao, "Refrão", 20, true, now - 300000);
  LiveComponent& window = f.openWith("Refrão");
  f.waitFor([&] { return window.song()->mixes.size() == 1; });
  // Nothing has changed since that mix.
  window.listen();
  f.waitFor([&] { return f.playing() == mix; });
  window.listen();
  f.waitFor([&] { return f.playing().empty(); });

  host.did("edit", "Baixo: 40 notes in bars 1-8", now).write();
  f.waitFor([&] { return window.song()->feed.size() == 2; });
  window.listen();
  // There is no real host behind these files, and that is said.
  f.waitFor([&] { return window.notice().key() == "error"; });
  CHECK(window.notice().text().contains("does not answer"));
  CHECK(window.player().state().id.empty());
  f.press("Close");
  f.waitFor([&] { return !window.notice().isVisible(); });
}

TEST_CASE("the project of one instrument of a song is not heard as the song", "[ui][live][hear]") {
  LiveWindowFixture f;
  const std::int64_t now = live::nowMs();
  const bool song = GENERATE(false, true);
  HostFiles host(0, f.refrao, oneTrack(song ? "refrão" : "Violinos", "Violinos", 32));
  host.running().did("edit", "Violinos: 32 notes in bars 1-8", now).write();
  const std::string mix = record(f.refrao, "Refrão", 20, true, now - 300000);
  LiveComponent& window = f.openWith("Refrão");
  f.waitFor([&] { return window.song()->mixes.size() == 1 && window.picture().lanes().size() == 1; });
  window.listen();
  if (song)
    f.waitFor([&] { return window.notice().key() == "error"; });  // no real host is behind it
  else
    f.waitFor([&] { return f.playing() == mix; });
}

TEST_CASE("the human is asked before instruments are loaded a second time", "[ui][live][hear]") {
  LiveWindowFixture f;
  const std::int64_t now = live::nowMs();
  Project project = oneTrack("Refrão", "Baixo", 32);
  PluginSlot kontakt;
  kontakt.id = project.allocId(idPrefix::pluginSlot);
  kontakt.plugin = "vst3:Kontakt 8";
  project.tracks[0].instrument = kontakt;
  HostFiles host(0, f.refrao, project);
  host.running().did("edit", "Baixo: 32 notes in bars 1-8", now).write();
  LiveComponent& window = f.openWith("Refrão");
  f.waitFor([&] { return window.picture().lanes().size() == 1; });
  window.listen();
  CHECK(window.notice().key() == "plugins");
  CHECK(window.player().state().id.empty());
  f.press("Not now");
  f.waitFor([&] { return !window.notice().isVisible(); });

  // With an older mix that one plays, and the new one is offered.
  const std::string mix = record(f.refrao, "Refrão", 20, true, now - 60000);
  f.waitFor([&] { return window.song()->mixes.size() == 1; });
  window.listen();
  CHECK(window.notice().key() == "newer");
  f.waitFor([&] { return f.playing() == mix; });
  f.press("Render the version of now");
  // Too little memory for it, or no host behind these files.
  f.waitFor([&] { return window.notice().key() == "memory" || window.notice().key() == "error"; });
  CHECK(f.playing() == mix);
}

TEST_CASE("the window does what is asked of it from outside", "[ui][live][requests]") {
  LiveWindowFixture f;
  HostFiles(11, f.violinos, oneTrack("k", "k", 32)).write();
  const std::string mix = record(f.violinos, "Samuel", 20, true, live::nowMs() - 5000);
  const std::string recording = record(f.violinos, "Violinos", 20, false, live::nowMs() - 4000);
  LiveComponent& window = f.openWith("Samuel");
  CHECK(f.shown == 0);
  f.waitUntilRead();
  CHECK(f.shown == 1);
  live::request({{"do", "listen"}, {"what", "song"}, {"keys", f.violinos.keys}});
  f.waitFor([&] { return f.playing() == mix; });
  live::request({{"do", "listen"}, {"what", "recording"}, {"keys", f.violinos.keys}});
  f.waitFor([&] { return f.playing() == recording; });
  live::request({{"do", "stop"}});
  f.waitFor([&] { return f.playing().empty(); });
  live::request({{"do", "listen"}, {"what", "now"}, {"keys", f.violinos.keys}});
  f.waitFor([&] { return window.notice().key() == "nothing"; });  // no host has it open
  live::request({{"do", "something else"}});
  live::request({{"what", 7}});
  f.waitUntilRead();
  CHECK(f.playing().empty());
}

TEST_CASE("settings that are changed from outside show in the window", "[ui][live][requests]") {
  LiveWindowFixture f;
  HostFiles(11, f.violinos, oneTrack("k", "k", 32)).write();
  LiveComponent& window = f.openWith("Samuel");
  CHECK(f.only<juce::Slider>().getValue() == Approx(0.8));
  window.setRecordingsHeard(true);
  const std::string recording = record(f.violinos, "Violinos", 20);
  f.waitFor([&] { return f.playing() == recording; });
  f.onTop.clear();
  live::changeSettings([](live::Settings& settings) {
    settings.sound = false;
    settings.volume = 0.3;
    settings.onTop = true;
  });
  f.waitFor([&] { return !f.only<SoundButton>().isOn(); });
  CHECK(f.only<juce::Slider>().getValue() == Approx(0.3));
  CHECK(f.onTop == std::vector<bool>{true});
  f.waitFor([&] { return f.playing().empty(); });
}

TEST_CASE("asked to play the song again, the window begins anew instead of stopping",
          "[ui][live][requests]") {
  LiveWindowFixture f;
  HostFiles(11, f.violinos, oneTrack("k", "k", 32)).write();
  const std::string mix = record(f.violinos, "Samuel", 30, true);
  LiveComponent& window = f.openWith("Samuel");
  f.waitFor([&] { return window.song()->mixes.size() == 1; });
  window.listen();
  f.waitFor([&] { return f.playing() == mix; });
  window.player().seek(20);
  f.waitFor([&] { return window.player().state().position >= 20; });
  live::request({{"do", "listen"}, {"what", "song"}, {"keys", f.violinos.keys}});
  CHECK(soon([&] {
    return f.playing() == mix && window.player().state().length > 0 &&
           window.player().state().position < 10;
  }));
}

TEST_CASE("asked to play an older song, the window plays that one", "[ui][live][requests]") {
  LiveWindowFixture f;
  const std::int64_t now = live::nowMs();
  HostFiles(11, f.violinos, oneTrack("k", "k", 32), now - 3600000).write();
  const std::string mix = record(f.violinos, "Samuel", 20, true, now - 3600000);
  HostFiles(12, f.refrao, oneTrack("Refrão", "Baixo", 32), now).write();
  f.openWith("Refrão");
  live::request({{"do", "listen"}, {"what", "song"}, {"keys", f.violinos.keys}});
  CHECK(soon([&] { return f.playing() == mix; }));
  CHECK(f.shownSong() == "Samuel");
}

TEST_CASE("while the human writes to one song another one is offered, not put in its place",
          "[ui][live][requests]") {
  LiveWindowFixture f;
  const std::int64_t now = live::nowMs();
  HostFiles(11, f.violinos, oneTrack("k", "k", 32), now - 3600000).write();
  const std::string mix = record(f.violinos, "Samuel", 20, true, now - 3600000);
  HostFiles(12, f.refrao, oneTrack("Refrão", "Baixo", 32), now).write();
  LiveComponent& window = f.openWith("Refrão");
  f.waitUntilRead();
  SECTION("words") { f.type("Mais sua"); }
  SECTION("or a place") {
    drag(window.picture(), inBar(window.picture(), 3, 0), inBar(window.picture(), 4, 0));
    REQUIRE(window.picture().about().isNotEmpty());
  }
  live::request({{"do", "listen"}, {"what", "song"}, {"keys", f.violinos.keys}});
  f.waitFor([&] { return window.notice().key() == "listen"; });
  CHECK(window.notice().text() == "Samuel: there is something to hear.");
  CHECK(f.shownSong() == "Refrão");
  CHECK(f.playing().empty());
  f.press("Hear it");
  f.waitForSong("Samuel");
  f.waitFor([&] { return f.playing() == mix; });
  CHECK(window.notice().key().empty());
}

TEST_CASE("asked for the version of now of another song, the window reads its project first",
          "[ui][live][requests]") {
  LiveWindowFixture f;
  const std::int64_t now = live::nowMs();
  HostFiles(11, f.violinos, oneTrack("k", "k", 32), now).write();
  HostFiles host(0, f.refrao, oneTrack("Refrão", "Baixo", 32), now - 3600000);
  host.running().write();
  LiveComponent& window = f.open();
  f.waitUntilRead();
  if (f.shownSong() != "Samuel") {
    clickAt(f.songChips(), chipsIn(f.songChips()).at(0));
    f.waitUntilRead();
  }
  REQUIRE(f.shownSong() == "Samuel");
  const char* what = GENERATE("now", "song");
  live::request({{"do", "listen"}, {"what", what}, {"keys", f.refrao.keys}});
  // There is no real host behind these files, and that is said. That none has the song open, or
  // that there is nothing to hear, would be wrong.
  f.waitFor([&] { return !window.notice().key().empty() && window.notice().key() != "now"; });
  CHECK(window.notice().key() == "error");
  CHECK(f.shownSong() == "Refrão");
}

namespace {

// A MaxDaw that is asked for a copy of its project and takes its time.
struct SlowHost {
  std::string token = RpcServer::generateToken();
  std::atomic<bool> asked = false;
  std::atomic<bool> over = false;
  RpcServer server{token, [this](const std::string&, const json&) {
                     asked = true;
                     while (!over)
                       std::this_thread::sleep_for(std::chrono::milliseconds(5));
                     return json::object();
                   }};

  SlowHost(HostFiles& host, const fs::path& instances) {
    server.start();
    InstanceInfo info;
    info.name = host.status["instance"];
    info.pid = currentProcessId();
    info.port = server.port();
    info.token = token;
    info.version = kVersion;
    writeInstanceFile(info, instances);
    host.status["instances"] = files::toUtf8(instances);
  }
  ~SlowHost() {
    over = true;
    server.stop();
  }
};

}  // namespace

TEST_CASE("while one song is rendered the window says which, also over another",
          "[ui][live][hear]") {
  LiveWindowFixture f;
  const std::int64_t now = live::nowMs();
  HostFiles host(0, f.refrao, oneTrack("Refrão", "Baixo", 32), now);
  const SlowHost slow(host, f.live.outside() / "instances");
  host.running().write();
  LiveComponent& window = f.openWith("Refrão");
  f.waitFor([&] { return window.picture().lanes().size() == 1; });
  window.listen();
  f.waitFor([&] { return slow.asked.load(); });
  CHECK(window.notice().key() == "now");
  CHECK_FALSE(window.notice().text().contains(utf8("Refrão")));
  // It is waited for: another agent's work does not take the window away.
  HostFiles(11, f.violinos, oneTrack("k", "k", 32), now + 90000).write();
  f.waitUntilRead();
  CHECK(f.shownSong() == "Refrão");
  clickAt(f.songChips(), chipsIn(f.songChips()).at(0));
  REQUIRE(f.shownSong() == "Samuel");
  CHECK(window.notice().text().startsWith(utf8("Refrão: ")));
  // That the agents wait is said as well, with a way to end either.
  window.send(true);
  f.waitFor([&] { return window.notice().key() == "hold:m1"; });
  CHECK(window.notice().text().startsWith(utf8("The work waits for you. Refrão: ")));
  CHECK_NOTHROW(f.button("Go on"));
  f.press("Cancel");
  f.waitFor([&] { return !window.notice().text().contains(utf8("Refrão")); });
  CHECK(window.notice().key() == "hold:m1");
}

TEST_CASE("a version of now that is ready does not cut off what the human listens to",
          "[ui][live][hear]") {
  LiveWindowFixture f;
  const std::int64_t now = live::nowMs();
  HostFiles(11, f.violinos, oneTrack("k", "k", 32), now).write();
  HostFiles(12, f.refrao, oneTrack("Refrão", "Baixo", 32), now - 3600000).write();
  const std::string mix = record(f.violinos, "Samuel", 60, true, now - 5000);
  LiveComponent& window = f.openWith("Samuel");
  f.waitFor([&] { return window.song()->mixes.size() == 1; });
  const live::Take take =
      takeOf("now", writeSound(f.live.outside() / "now.wav", 30, steady(0.2f), 1, 8000));

  SECTION("of the song that is shown, with nothing playing: it is heard") {
    window.rendered(take, f.violinos.keys);
    f.waitFor([&] { return f.playing() == "now"; });
    CHECK(window.notice().key().empty());
    return;
  }
  SECTION("of the song they listen to") {
    window.listen();
    f.waitFor([&] { return f.playing() == mix; });
    window.rendered(take, f.violinos.keys);
    CHECK(window.notice().text() == "The version of now is ready.");
  }
  SECTION("of another one") {
    window.rendered(take, f.refrao.keys);
    CHECK(window.notice().text() == utf8("Refrão: the version of now is ready."));
    f.waitUntilRead();
    CHECK(f.playing().empty());
  }
  CHECK(window.notice().key() == "ready");
  f.press("Hear it");
  f.waitFor([&] { return f.playing() == "now"; });
  CHECK(window.notice().key().empty());
}

TEST_CASE("a live folder that cannot be written does not end the window", "[ui][live][window]") {
  LiveWindowFixture f;
  HostFiles(11, f.violinos, oneTrack("k", "k", 32)).write();
  LiveComponent& window = f.openWith("Samuel");
  live::changeSettings([](live::Settings& settings) { settings.volume = 0.5; });
  {
    // Somebody reads it at this very moment.
    std::ifstream reader(live::directory() / "settings.json");
    REQUIRE(reader.is_open());
    CHECK_NOTHROW(window.setRecordingsHeard(true));
    CHECK(f.only<SoundButton>().isOn());
    CHECK(window.notice().key() == "error");
    f.press("Close");
    f.waitFor([&] { return !window.notice().isVisible(); });
  }
  // What they chose stays, and is written down as soon as that can be done.
  f.waitFor([] { return live::settings().sound; });
  CHECK(f.only<SoundButton>().isOn());
  CHECK(live::settings().volume == Approx(0.5));
  std::ofstream(live::directory() / "messages") << "x";  // where a folder should be
  f.type("Mais suave");
  CHECK_NOTHROW(window.send(false));
  CHECK(window.notice().key() == "error");
  CHECK(window.messageField().getText() == "Mais suave");  // to be sent again
}

// --- layouts -----------------------------------------------------------------------------

namespace {

// What is wrong with the way the window is laid out, one line each.
std::vector<std::string> layoutProblems(LiveComponent& window) {
  std::vector<std::string> problems;
  std::vector<std::pair<std::string, juce::Component*>> shown;
  const auto nameOf = [](juce::Component& component) {
    const auto* button = dynamic_cast<juce::Button*>(&component);
    return button != nullptr ? "'" + toStd(button->getButtonText()) + "'"
                             : std::string(typeid(component).name());
  };
  for (juce::Component* child : window.getChildren()) {
    if (!child->isVisible()) continue;
    if (auto* chips = dynamic_cast<ChipRow*>(child); chips != nullptr && chips->isEmpty()) continue;
    shown.emplace_back(nameOf(*child), child);
  }
  const auto say = [&](const std::string& what) {
    problems.push_back(std::to_string(window.getWidth()) + "x" +
                       std::to_string(window.getHeight()) + ": " + what);
  };
  for (std::size_t i = 0; i < shown.size(); ++i) {
    const auto& [name, component] = shown[i];
    const auto bounds = component->getBounds();
    if (bounds.isEmpty()) say(name + " has no room: " + toStd(bounds.toString()));
    if (!window.getLocalBounds().contains(bounds))
      say(name + " is outside: " + toStd(bounds.toString()));
    for (std::size_t j = i + 1; j < shown.size(); ++j)
      if (bounds.intersects(shown[j].second->getBounds()))
        say(name + " lies over " + shown[j].first);
    if (auto* button = dynamic_cast<juce::TextButton*>(component)) {
      const int width = juce::GlyphArrangement::getStringWidthInt(
          button->getLookAndFeel().getTextButtonFont(*button, button->getHeight()),
          button->getButtonText());
      if (width + 8 > button->getWidth())
        say(name + " is cut: " + std::to_string(width) + " in " +
            std::to_string(button->getWidth()));
    }
  }
  return problems;
}

constexpr std::array<std::pair<int, int>, 9> kSizes = {{{560, 480},
                                                        {640, 480},
                                                        {700, 900},
                                                        {879, 600},
                                                        {880, 600},
                                                        {960, 540},
                                                        {1080, 720},
                                                        {1280, 800},
                                                        {1600, 1000}}};

// A song with everything: many tracks, a dozen parts, several things at once, other songs.
struct BusyFixture : LiveWindowFixture {
  LiveComponent& openBusy() {
    const std::int64_t now = live::nowMs();
    Project project = oneTrack("Refrão da chuva", "Piano elétrico", 128);
    for (const char* name :
         {"Contrabaixo acústico", "Violinos I", "Violinos II", "Violas", "Violoncelos",
          "Trompas em Fá", "Flauta transversal", "Bateria", "Coro"})
      addNotes(project, addTrack(project, name), 0, 64, 64);
    PluginSlot kontakt;
    kontakt.id = project.allocId(idPrefix::pluginSlot);
    kontakt.plugin = "vst3:Kontakt 8";
    project.tracks[0].instrument = kontakt;
    refrao = live::identityFromNames("default", "Refrão da chuva");
    const fs::path folder = live.outside() / "song";
    files::createDirectories(folder);
    std::ofstream(folder / kLauncherFileName) << "x";
    HostFiles host(0, refrao, project, now);
    host.running().status["dir"] = files::toUtf8(folder);
    host.status["sound"] = true;
    for (int i = 0; i < 30; ++i)
      host.did("edit", "Violinos I: 48 notas nos compassos 1-8", now - 30000 + i * 1000);
    host.does("gravando", 0.4)
        .does("medindo o som", 0.3)
        .does("carregando Kontakt 8")
        .does("salvando a versão")
        .write();
    int pid = 20;
    for (const char* other : {"Neblina", "Samuel", "Canção do mar", "Valsa em Lá menor"})
      HostFiles(++pid, live::identityFromNames("default", other), oneTrack(other, "Piano", 32),
                now - 100000 * pid)
          .write();
    return openWith("Refrão da chuva");
  }
  void handOverParts() {
    const fs::path audio = writeSound(live.outside() / "v.wav", 0.1, steady(0.2f), 1, 8000);
    for (const char* part : {"Piano elétrico", "Contrabaixo acústico", "Violinos I", "Violinos II",
                             "Violas", "Violoncelos", "Trompas em Fá", "Flauta transversal"})
      handOver(refrao, part, audio);
    waitFor([&] { return window->song()->parts.size() == 8; });
  }
};

}  // namespace

TEST_CASE("the live window is laid out well at every size", "[ui][live][layout]") {
  for (const char* language : {"en", "pt"}) {
    LiveWindowFixture f;
    f.live.speak(language);
    LiveComponent& window = f.open();
    f.waitUntilRead();
    const auto check = [&] {
      for (const auto& [width, height] : kSizes) {
        window.setSize(width, height);
        for (const std::string& problem : layoutProblems(window))
          FAIL_CHECK(language << " " << problem);
        const auto hint = window.messageField().getTextToShowWhenEmpty();
        INFO(language << " " << width << "x" << height << ": " << hint);
        CHECK(juce::GlyphArrangement::getStringWidthInt(theme::font(13.5f), hint) + 8 <=
              window.messageField().getWidth());
      }
    };
    check();
    HostFiles(11, f.violinos, oneTrack("k", "k", 32)).did("edit", "Violinos: 32 notas").write();
    HostFiles(12, f.violas, oneTrack("k", "k", 32)).did("edit", "Violas: 32 notas").write();
    handOver(f.violinos, "Violinos",
             writeSound(f.live.outside() / "v.wav", 0.1, steady(0.2f), 1, 8000));
    f.waitFor([&] { return window.picture().lanes().size() == 2; });
    check();
  }
}

TEST_CASE("the live window has room for the song also when everything happens at once",
          "[ui][live][layout]") {
  for (const char* language : {"en", "pt"}) {
    BusyFixture f;
    f.live.speak(language);
    LiveComponent& window = f.openBusy();
    f.handOverParts();
    f.waitFor([&] { return window.picture().lanes().size() == 10; });
    const auto check = [&](const std::string& with) {
      for (const auto& [width, height] : kSizes) {
        window.setSize(width, height);
        for (const std::string& problem : layoutProblems(window))
          FAIL_CHECK(language << " with " << with << " " << problem);
        INFO(language << " with " << with << " " << width << "x" << height);
        // One track of the song can be seen, and of the feed a line.
        CHECK(window.picture().getParentComponent()->getHeight() >= 42);
        CHECK(f.only<LiveFeed>().getHeight() >= 40);
        if (window.notice().isVisible())
          CHECK(window.notice().getHeight() ==
                window.notice().heightFor(window.notice().getWidth()));
      }
    };
    check("much to do");
    drag(window.picture(), inBar(window.picture(), 3, 0), inBar(window.picture(), 6, 1));
    REQUIRE(window.picture().about().isNotEmpty());
    window.listen();
    REQUIRE(window.notice().isVisible());
    check(window.notice().key());
  }
}
