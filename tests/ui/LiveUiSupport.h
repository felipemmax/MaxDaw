#pragma once

// What the tests of the live window share: a window on a live folder of its own, whose agents are
// files there, as their hosts write them (core/live/HostLink.cpp). Nothing is seen on a screen or
// heard.

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <functional>
#include <memory>
#include <source_location>
#include <string>
#include <thread>
#include <vector>

#include <juce_audio_formats/juce_audio_formats.h>

#include "UiTestSupport.h"
#include "core/LiveTestSupport.h"
#include "core/live/LiveShortcut.h"
#include "core/live/LiveView.h"
#include "core/live/Messages.h"
#include "core/live/Said.h"
#include "core/model/ProjectJson.h"
#include "ui/live/LiveComponent.h"
#include "ui/util/UiSettings.h"

namespace maxdaw::test {

namespace fs = std::filesystem;
using namespace maxdaw::ui;

using Kind = live::Take::Kind;

struct LiveUi {
  WindowFixture::OwnDesktop ownDesktop;
  juce::ScopedJuceInitialiser_GUI gui;
  LiveScope live;
};

inline juce::String utf8(const char* text) {
  return juce::String::fromUTF8(text);
}

// --- sound ---

using Wave = std::function<float(double seconds, int channel)>;

inline Wave steady(float level) {
  return [level](double, int) { return level; };
}

inline fs::path writeSound(const fs::path& file, double seconds, const Wave& wave, int channels = 1,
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

inline live::Take takeOf(const std::string& id, const fs::path& file, Kind kind = Kind::Mix) {
  live::Take take;
  take.kind = kind;
  take.id = id;
  take.what = id;
  take.at = live::nowMs();
  take.file = file;
  return take;
}

inline TakePlayer::Item itemOf(const live::Take& take) {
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

inline juce::MouseEvent mouseAt(juce::Component& target, juce::Point<int> at, juce::Point<int> pressed) {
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

inline void clickAt(juce::Component& target, juce::Point<int> at) {
  target.mouseDown(mouseAt(target, at, at));
  target.mouseUp(mouseAt(target, at, at));
}

// The second half of a double click, wherever the first one was.
inline void clickAgainAt(juce::Component& target, juce::Point<int> at) {
  const juce::MouseEvent one = mouseAt(target, at, at);
  const juce::MouseEvent two{one.source,        one.position,    one.mods,           one.pressure,
                             one.orientation,   one.rotation,    one.tiltX,          one.tiltY,
                             one.eventComponent, one.originalComponent, one.eventTime, one.mouseDownPosition,
                             one.mouseDownTime, 2,               false};
  target.mouseDown(two);
  target.mouseUp(two);
}

inline void drag(juce::Component& target, juce::Point<int> from, juce::Point<int> to) {
  target.mouseDown(mouseAt(target, from, from));
  target.mouseDrag(mouseAt(target, to, from));
  target.mouseUp(mouseAt(target, to, from));
}

// Where the mouse becomes a hand, along the line `from`..`to`: the middle of each such place.
inline std::vector<juce::Point<int>> hands(juce::Component& target, juce::Point<int> from,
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

inline std::vector<juce::Point<int>> chipsIn(ChipRow& row) {
  return hands(row, {0, 12}, {row.getWidth(), 12});
}

// Like WindowFixture::waitFor, for what a test can go on without: false after three seconds.
inline bool soon(const std::function<bool()>& done) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  WindowFixture::waitFor([&] { return done() || std::chrono::steady_clock::now() > deadline; });
  return done();
}

// --- songs, as LiveReader makes them of the files ---

// One beat is one second: `beats` of music in a project with one track.
inline Project oneTrack(const std::string& project, const std::string& track, double beats) {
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

inline std::vector<std::string> namesOf(const LivePicture& picture) {
  std::vector<std::string> names;
  for (const auto& lane : picture.lanes())
    names.push_back(toStd(lane.name));
  return names;
}

// Where things are in a LivePicture of 32 seconds, eight bars of oneTrack().
constexpr int kNames = look::TimeScale::namesIn(0);
constexpr int kPictureWidth = kNames + 8 * 40 + look::TimeScale::kRest;
constexpr int kLane = 40;
inline int heightOf(int lanes) {
  return lanes * kLane;
}
inline int laneMiddle(const LivePicture& picture, int lane) {
  return picture.boundsOf(lane).getCentreY();
}
inline juce::Point<int> inBar(const LivePicture& picture, int bar, int lane) {
  const look::TimeScale scale = picture.scale();
  return {scale.names + static_cast<int>((bar - 0.5) * static_cast<double>(scale.room()) / 8), laneMiddle(picture, lane)};
}
inline juce::Point<int> onName(const LivePicture& picture, int lane) {
  return {40, laneMiddle(picture, lane)};
}
// Where the arrow of a lane is, or would be.
inline juce::Point<int> onArrow(const LivePicture& picture, int lane) {
  return {picture.scale().names - 15, laneMiddle(picture, lane)};
}

// What the component looks like. Drawn without the graphics card, which takes its time.
inline juce::Image imageOf(juce::Component& component) {
  juce::Image image(juce::Image::ARGB, component.getWidth(), component.getHeight(), true,
                    juce::SoftwareImageType());
  juce::Graphics g(image);
  component.paintEntireComponent(g, true);
  return image;
}

inline int countPixels(const juce::Image& image, juce::Rectangle<int> area,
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
inline std::string record(const live::Identity& who, const std::string& what, double seconds,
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
inline std::string handOver(const live::Identity& who, const std::string& part, const fs::path& audio) {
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
    options.shortcut = icon();
    options.opener = live::openerFile();
    options.quiet = [this] { return quiet; };
    window = std::make_unique<LiveComponent>(std::move(options));
    window->onTitle = [this](const juce::String& song) { title = song; };
    window->onShow = [this] { ++shown; };
    window->onAlwaysOnTop = [this](bool on) { onTop.push_back(on); };
    return *window;
  }
  // Where it takes the desktop to be.
  fs::path icon() const { return live.outside() / "MaxDaw Live.lnk"; }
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
  LampButton& liveLamp() {
    return only<LampButton>([](LampButton& each) { return each.getButtonText() == "Live"; });
  }
  LampButton& withSongLamp() {
    return only<LampButton>([](LampButton& each) { return each.getButtonText() == "With the song"; });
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

}  // namespace maxdaw::test
