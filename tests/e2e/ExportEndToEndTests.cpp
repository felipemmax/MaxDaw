// End-to-end: an audio export as the people around it see it. One client exports, the
// others find the project locked and the window covered by the export's card, and any of
// them can stop it. The window stays hidden: ui.screenshot says what it shows.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "Sandbox.h"

using namespace maxdaw;
using namespace maxdaw::test;
using Catch::Matchers::ContainsSubstring;

namespace {

namespace fs = std::filesystem;

class Export {
 public:
  Export() {
    setEnvironment("MAXDAW_AUDIO", "off");
    run({"project.new", "--name", "Refrão", "--dir", files::toUtf8(song())});
    track_ = run({"track.add", "--name", "Pad"}).at("id").get<std::string>();
    run({"track.setInstrument", "--track", track_, "--instrument", "Warm Pad"});
    clip_ = run({"clip.write", "--track", track_, "--notes", "[D3 F3 A3]:w"})
                .at("clip")
                .get<std::string>();
  }

  json run(const std::vector<std::string>& args) const { return sandbox.ok(args); }

  // The card over the window, "" without one.
  std::string card() const {
    return run({"ui.screenshot", "--file", files::toUtf8(sandbox.root() / "window.png")})
        .value("exportCard", "");
  }

  fs::path song() const { return sandbox.root() / "song"; }
  fs::path mix() const { return song() / "renders" / files::fromUtf8("Refrão.wav"); }
  const std::string& track() const { return track_; }
  const std::string& clip() const { return clip_; }

  Sandbox sandbox;

 private:
  std::string track_, clip_;
};

}  // namespace

TEST_CASE("an export shows in the window, locks the project and is stopped by any client") {
  Export world;
  // About an hour of music: it does not end by itself while this test looks at it.
  world.run({"clip.duplicate", "--clip", world.clip(), "--count", "999"});
  world.run({"clip.duplicate", "--clip", world.clip(), "--start", "4000", "--count", "900"});
  CHECK(world.card().empty());

  const auto exporting = world.sandbox.launch({"--as", "human", "--author", "Ana", "render"});
  REQUIRE(waitUntil([&] { return world.run({"render.status"}).at("active").get<bool>(); }));
  CHECK(world.card() == "running");
  const json status = world.run({"render.status"});
  CHECK(status.at("by") == "Ana");
  CHECK(files::fromUtf8(status.at("file").get<std::string>()).filename() == world.mix().filename());

  const CliResult edit =
      world.sandbox.run({"track.set", "--track", world.track(), "--mute", "true"}, true);
  CHECK(edit.exitCode == 1);
  CHECK_THAT(edit.output, ContainsSubstring("E_STATE") && ContainsSubstring("render.cancel") &&
                              ContainsSubstring("Ana"));

  world.run({"render.cancel"});
  CHECK(exporting->waitForProcessToFinish(30000));
  CHECK(exporting->getExitCode() == 1);
  CHECK(world.run({"render.status"}).at("outcome") == "cancelled");
  CHECK(world.card().empty());
  CHECK(fs::is_empty(world.mix().parent_path()));
  world.run({"track.set", "--track", world.track(), "--mute", "true"});
}

TEST_CASE("the result of a human's export waits in the window, an agent's does not") {
  const Export world;
  CHECK(world.card().empty());  // the window exists from here on

  world.run({"render"});
  CHECK(fs::exists(world.mix()));
  // It may stay a moment, so that it can be read at all.
  CHECK(waitUntil([&] { return world.card().empty(); }));

  world.run({"--as", "human", "render", "--keepPrevious"});
  CHECK(world.card() == "finished");
  CHECK_FALSE(fs::is_empty(world.song() / "history"));

  // An agent's in between does not take the human's result away.
  world.run({"render"});
  CHECK(waitUntil([&] { return world.card() == "finished"; }));

  const CliResult failed =
      world.sandbox.run({"--as", "human", "render", "--file",
                         files::toUtf8(world.song() / "project.json" / "mix.wav")},
                        true);
  CHECK(failed.exitCode == 1);
  CHECK(world.card() == "failed");
}

TEST_CASE("an agent does not end the host while the human's export waits", "[e2e]") {
  const Export world;
  world.run({"clip.duplicate", "--clip", world.clip(), "--count", "200"});
  world.run({"project.save"});
  // Measuring does not lock the project, but an export has to wait for it.
  const auto analysis = world.sandbox.launch({"analyze", "--track", world.track()});
  std::unique_ptr<juce::ChildProcess> exporting;
  const auto isWaiting = [&] { return world.run({"render.status"}).contains("waiting"); };
  for (int attempt = 0; attempt < 20 && exporting == nullptr; ++attempt) {
    exporting = world.sandbox.launch({"--as", "human", "--author", "Ana", "render"});
    REQUIRE(waitUntil([&] { return isWaiting() || !world.run({"render.status"}).value("file", "").empty(); }));
    if (isWaiting()) break;
    world.run({"render.cancel"});  // it was there before the analysis
    exporting.reset();
  }
  REQUIRE(exporting != nullptr);

  const CliResult stop = world.sandbox.run({"host", "stop"}, true);
  CHECK(stop.exitCode == 1);
  CHECK_THAT(stop.output, ContainsSubstring("E_STATE") && ContainsSubstring("Ana") && ContainsSubstring("render.status"));
  CHECK(isWaiting());
  CHECK(exporting->isRunning());
  world.run({"--as", "human", "--author", "Ana", "render.cancel"});
  CHECK(exporting->waitForProcessToFinish(30000));
  CHECK(analysis->waitForProcessToFinish(60000));
  CHECK(world.run({"host", "stop"}).at("stopped") == true);
}
