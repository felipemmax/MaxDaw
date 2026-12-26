// End-to-end: an agent opens the window's dialogs and looks at them, on a host whose window
// nobody has opened. What is in the dialogs is tested in tests/ui.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "Sandbox.h"

using namespace maxdaw;
using namespace maxdaw::test;
using Catch::Matchers::ContainsSubstring;

TEST_CASE("an agent opens the Versions and Media dialogs and takes their picture", "[e2e][dialogs]") {
  const Sandbox sandbox;
  setEnvironment("MAXDAW_AUDIO", "off");
  setEnvironment("GIT_CONFIG_NOSYSTEM", "1");
  files::writeTextAtomic(sandbox.root() / "gitconfig", "");
  setEnvironment("GIT_CONFIG_GLOBAL", files::toUtf8(sandbox.root() / "gitconfig"));
  sandbox.ok({"project.new", "--name", "Refrão", "--dir", files::toUtf8(sandbox.root() / files::fromUtf8("Canção"))});
  sandbox.ok({"media.set", "--root", files::toUtf8(sandbox.root() / files::fromUtf8("Mídia"))});

  const std::string picture = files::toUtf8(sandbox.root() / "dialog.png");
  CHECK_THAT(sandbox.run({"ui.screenshot", "--target", "dialog", "--file", picture}, true).output, ContainsSubstring("ui.showDialog"));
  for (const char* dialog : {"versions", "media"}) {
    INFO(dialog);
    // Without Git the Versions dialog says so; it opens all the same.
    CHECK(sandbox.ok({"ui.showDialog", "--dialog", dialog}) == json{{"dialog", dialog}, {"windowVisible", false}});
    const json shot = sandbox.ok({"ui.screenshot", "--target", "dialog", "--file", picture});
    CHECK(shot.at("windowVisible") == false);
    CHECK(shot.at("width").get<int>() > 400);
    CHECK(std::filesystem::file_size(files::fromUtf8(picture)) > 5000);
    std::filesystem::remove(files::fromUtf8(picture));
  }
  CHECK(sandbox.ok({"ui.showDialog", "--dialog", "media", "--close"}).at("closed") == true);
  CHECK(sandbox.run({"ui.showDialog", "--dialog", "nonsense"}).exitCode != 0);
}
