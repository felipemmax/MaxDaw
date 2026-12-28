#pragma once

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>

#include <catch2/catch_test_macros.hpp>

#include "core/commands/CoreCommands.h"
#include "core/util/AppPaths.h"
#include "core/util/Files.h"

namespace maxdaw::test {

// Session + registry with the core commands, no engine.
struct CoreFixture {
  Session session;
  CommandRegistry registry;
  CommandContext context{session, registry};

  CoreFixture() { registerCoreCommands(registry); }

  json run(const std::string& name, const json& params = json::object()) { return registry.run(context, name, params); }
  const Project& project() const { return session.project(); }
};

// Runs `fn`, which must throw CommandError, and returns the error for inspection.
inline CommandError expectError(const std::function<void()>& fn) {
  std::optional<CommandError> caught;
  try {
    fn();
  } catch (const CommandError& e) {
    caught = e;
  }
  REQUIRE(caught.has_value());  // a CommandError must have been thrown
  return *caught;
}

// Equal apart from the id counter, which never goes back (not even on a rollback).
inline bool sameContent(Project a, const Project& b) {
  a.nextId = b.nextId;
  return a == b;
}

// A fresh directory under the system temp dir, removed on destruction.
class TempDir {
 public:
  TempDir() {
    static std::atomic<int> counter{0};
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    path_ = std::filesystem::temp_directory_path() /
            ("maxdaw-test-" + std::to_string(stamp) + "-" + std::to_string(counter++));
    std::filesystem::create_directories(path_);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
  }
  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;

  const std::filesystem::path& path() const { return path_; }
  std::string utf8() const { return files::toUtf8(path_); }

 private:
  std::filesystem::path path_;
};

// Sets an environment variable of this process and puts back what was there. On Windows an
// empty value is the same as none.
class ScopedVariable {
 public:
  ScopedVariable(std::string name, const std::string& value) : name_(std::move(name)), before_(environmentVariable(name_)) { set(value); }
  ~ScopedVariable() { set(before_); }
  ScopedVariable(const ScopedVariable&) = delete;
  ScopedVariable& operator=(const ScopedVariable&) = delete;

  void set(const std::string& value) {
#if defined(_WIN32)
    _wputenv_s(files::fromUtf8(name_).c_str(), files::fromUtf8(value).c_str());
#else
    value.empty() ? unsetenv(name_.c_str()) : setenv(name_.c_str(), value.c_str(), 1);
#endif
  }

 private:
  std::string name_;
  std::string before_;
};

// A second path to the folder `target`.
inline bool makeJunction(const std::filesystem::path& link, const std::filesystem::path& target) {
#if defined(_WIN32)
  const std::wstring command = L"cmd /c mklink /J \"" + std::filesystem::path(link).make_preferred().wstring() + L"\" \"" +
                               std::filesystem::path(target).make_preferred().wstring() + L"\" >nul";
  return _wsystem(command.c_str()) == 0;
#else
  std::error_code ec;
  std::filesystem::create_directory_symlink(target, link, ec);
  return !ec;
#endif
}

// A project exercising every part of the model.
inline Project makeRichProject() {
  Project p;
  p.name = "Rich \"Song\" ção";
  p.sampleRate = 44100;
  p.key = "D minor";
  p.tempo = {{0, 120}, {16, 90.5}};
  p.timeSig = {{0, 4, 4}, {16, 3, 4}};
  p.loop = {4, 12, true};
  p.markers.push_back({p.allocId(idPrefix::marker), 0, "Intro", 16, json::object()});

  Track bus;
  bus.id = p.allocId(idPrefix::track);
  bus.name = "Bus";
  bus.color = "#112233";
  bus.fx.push_back({p.allocId(idPrefix::pluginSlot), "builtin:reverb", true, "", "", json::object()});

  Track piano;
  piano.id = p.allocId(idPrefix::track);
  piano.name = "Piano";
  piano.color = "#4F9DDE";
  piano.volumeDb = -6.5;
  piano.pan = 0.25;
  piano.mute = true;
  piano.arm = true;
  piano.output = bus.id;
  piano.instrument = PluginSlot{p.allocId(idPrefix::pluginSlot), "builtin:synth", false, "plugin-state/p4.bin", "Warm Pad", json::object()};
  piano.sends.push_back({p.allocId(idPrefix::send), bus.id, -6, true, json::object()});
  piano.automation.push_back({p.allocId(idPrefix::automation), "volume", {{0, -6}, {16, 0}}, json::object()});

  Clip midi;
  midi.id = p.allocId(idPrefix::clip);
  midi.name = "Verse";
  midi.start = 0;
  midi.length = 16;
  midi.notes = {{0, 1, 60, 96}, {1, 0.5, 64, 90}, {1.5, 0.25, 67, 127}};
  midi.cc = {{0, 64, 127}};
  midi.bend = {{0.5, -8192}, {1, 8191}};
  piano.clips.push_back(midi);

  Clip audio;
  audio.id = p.allocId(idPrefix::clip);
  audio.type = ClipType::Audio;
  audio.name = "Vox";
  audio.start = 16;
  audio.length = 8;
  audio.file = "audio/vox.wav";
  audio.offsetSec = 1.25;
  audio.gainDb = -3;
  audio.fadeIn = 0.5;
  audio.fadeOut = 1;
  piano.clips.push_back(audio);

  p.tracks.push_back(bus);
  p.tracks.push_back(piano);
  p.master.volumeDb = -1;
  p.master.fx.push_back({p.allocId(idPrefix::pluginSlot), "builtin:compressor", false, "", "", json::object()});
  return p;
}

}  // namespace maxdaw::test
