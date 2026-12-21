#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "PluginTestSupport.h"
#include "engine/plugins/InstrumentLibrary.h"

using namespace maxdaw;
using namespace maxdaw::test;
using Catch::Approx;

namespace {

std::vector<std::string> namesIn(const json& list) {
  std::vector<std::string> names;
  for (const auto& item : list) names.push_back(item.at("name").get<std::string>());
  return names;
}

bool contains(const std::vector<std::string>& names, const std::string& name) {
  return std::find(names.begin(), names.end(), name) != names.end();
}

}  // namespace

TEST_CASE("the instrument library ships the built-in sounds", "[instruments]") {
  EngineFixture f;
  const json all = f.run("instrument.list")["instruments"];
  const auto names = namesIn(all);
  for (const char* name : {"Keys", "Warm Pad", "Sub Bass", "Saw Bass", "Lead", "Pluck", "Strings", "Organ", "Brass",
                           "Standard Kit", "Tight Kit", "Deep 808"}) {
    INFO(name);
    CHECK(contains(names, name));
  }
  for (const auto& item : all) {
    INFO(item.dump());
    CHECK(item["builtIn"] == true);
    CHECK(item["plugin"].get<std::string>().rfind("builtin:", 0) == 0);
    CHECK_FALSE(item["description"].get<std::string>().empty());
    CHECK_FALSE(item["tags"].empty());
    CHECK(item["range"].contains("low"));
  }

  // Searching by tag and by words.
  const auto basses = namesIn(f.run("instrument.list", {{"tag", "bass"}})["instruments"]);
  CHECK(basses == std::vector<std::string>{"Saw Bass", "Sub Bass"});
  CHECK(namesIn(f.run("instrument.list", {{"tag", "drums"}})["instruments"]).size() == 3);
  CHECK(namesIn(f.run("instrument.list", {{"query", "detuned-saw pad"}})["instruments"]) == std::vector<std::string>{"Warm Pad"});
  CHECK(f.run("instrument.list", {{"query", "zither"}})["instruments"].empty());

  // Full entry: a drum kit explains its notes.
  const json kit = f.run("instrument.get", {{"name", "standard kit"}});
  CHECK(kit["plugin"] == "builtin:drums");
  CHECK(kit["drumMap"]["36"] == "Kick");
  CHECK(kit["drumMap"]["42"] == "Hi-hat closed");
  CHECK_FALSE(kit.contains("state"));
  const CommandError missing = expectError([&] { f.run("instrument.get", {{"name", "Warm"}}); });
  CHECK(missing.code == errc::notFound);
  CHECK(missing.hint.find("Warm Pad") != std::string::npos);
  CHECK(expectError([&] { f.run("instrument.remove", {{"name", "Warm Pad"}}); }).code == errc::state);
}

TEST_CASE("track.setInstrument assigns a library instrument by name", "[instruments]") {
  EngineFixture f;
  const std::string track = f.run("track.add")["id"];
  const json set = f.run("track.setInstrument", {{"track", track}, {"instrument", "warm pad"}});
  CHECK(set["plugin"] == "builtin:synth");
  CHECK(set["instrument"] == "Warm Pad");
  const std::string slot = set["slot"];
  CHECK(f.project().tracks[0].instrument->preset == "Warm Pad");
  auto& processor = f.host().requireProcessor(slot);
  CHECK(processor.getCurrentProgram() == 1);
  CHECK(realValue(processor, "attack") == Approx(0.6f).margin(0.01));

  const std::string drumTrack = f.run("track.add")["id"];
  const std::string drums = f.run("track.setInstrument", {{"track", drumTrack}, {"instrument", "Deep 808"}})["slot"];
  CHECK(f.host().requireProcessor(drums).getCurrentProgram() == 2);
  CHECK(expectError([&] { f.run("track.setInstrument", {{"track", track}, {"instrument", "Theremin"}}); }).code == errc::notFound);

  // Undo/redo of the assignment keeps the sound.
  REQUIRE(f.session.undo());
  REQUIRE(f.session.redo());
  CHECK(f.host().requireProcessor(drums).getCurrentProgram() == 2);
}

TEST_CASE("instrument.save captures a slot's sound with metadata for whoever picks it", "[instruments]") {
  EngineFixture f;
  const std::string track = f.run("track.add")["id"];
  const std::string slot = f.run("track.setInstrument", {{"track", track}, {"plugin", "builtin:synth"}})["slot"];
  f.run("plugin.setProgram", {{"slot", slot}, {"program", "Lead"}});
  f.run("plugin.setParam", {{"slot", slot}, {"param", "cutoff"}, {"valueText", "1234"}});

  const json articulations =
      json::array({{{"name", "Sustain"}, {"keyswitch", "C0"}}, {{"name", "Staccato"}, {"keyswitch", "D0"}, {"notes", "short"}}});
  const json saved = f.run("instrument.save", {{"slot", slot},
                                               {"name", "My Solo Lead"},
                                               {"category", "synth"},
                                               {"tags", {"lead", "solo", "bright"}},
                                               {"description", "Bright solo lead for hooks"},
                                               {"range", {{"low", "C3"}, {"high", "C6"}}},
                                               {"articulations", articulations},
                                               {"notes", "CC1 opens the filter"}});
  CHECK(saved["saved"] == "My Solo Lead");
  CHECK(saved["plugin"] == "builtin:synth");
  CHECK(std::filesystem::exists(f.data.path() / "instruments" / "my-solo-lead.json"));
  CHECK(std::filesystem::exists(f.data.path() / "instruments" / "my-solo-lead.bin"));

  const json listed = f.run("instrument.list", {{"tag", "solo"}})["instruments"];
  REQUIRE(listed.size() == 1);
  CHECK(listed[0]["name"] == "My Solo Lead");
  CHECK(listed[0]["articulations"] == json::array({"Sustain", "Staccato"}));
  CHECK_FALSE(listed[0].contains("builtIn"));
  const json full = f.run("instrument.get", {{"name", "My Solo Lead"}});
  CHECK(full["articulations"] == articulations);
  CHECK(full["range"]["high"] == "C6");
  CHECK(full["notes"] == "CC1 opens the filter");

  // Assigning it to another track recreates the sound exactly.
  const std::string other = f.run("track.add")["id"];
  const std::string copy = f.run("track.setInstrument", {{"track", other}, {"instrument", "My Solo Lead"}})["slot"];
  CHECK(realValue(f.host().requireProcessor(copy), "cutoff") == Approx(1234.0f).margin(0.5));
  CHECK(f.host().requireProcessor(copy).getCurrentProgram() == 4);

  // Names are unique unless overwrite; a saved entry may shadow a built-in one.
  CHECK(expectError([&] { f.run("instrument.save", {{"slot", slot}, {"name", "my solo lead"}}); }).code == errc::state);
  f.run("plugin.setParam", {{"slot", slot}, {"param", "cutoff"}, {"valueText", "4321"}});
  f.run("instrument.save", {{"slot", slot}, {"name", "My Solo Lead"}, {"overwrite", true}});
  const std::string again = f.run("track.setInstrument", {{"track", other}, {"instrument", "My Solo Lead"}})["slot"];
  CHECK(realValue(f.host().requireProcessor(again), "cutoff") == Approx(4321.0f).margin(0.5));
  f.run("instrument.save", {{"slot", slot}, {"name", "Warm Pad"}});
  CHECK_FALSE(f.run("instrument.get", {{"name", "Warm Pad"}}).contains("builtIn"));

  // The library is on disk: another host sees it.
  InstrumentLibrary elsewhere(f.data.path() / "instruments", {});
  CHECK(elsewhere.names() == std::vector<std::string>{"My Solo Lead", "Warm Pad"});

  CHECK(f.run("instrument.remove", {{"name", "My Solo Lead"}})["removed"] == "My Solo Lead");
  CHECK(expectError([&] { f.run("instrument.get", {{"name", "My Solo Lead"}}); }).code == errc::notFound);
  f.run("instrument.remove", {{"name", "Warm Pad"}});
  CHECK(f.run("instrument.get", {{"name", "Warm Pad"}})["builtIn"] == true);  // the shipped one is visible again
  CHECK(f.host().requireProcessor(again).getCurrentProgram() == 4);           // tracks keep their sound

  // An instrument whose plugin is not on this machine says so.
  files::writeTextAtomic(f.data.path() / "instruments" / "ghost.json",
                         json{{"name", "Ghost Strings"}, {"plugin", "vst3:Not Installed"}, {"state", "ghost.bin"}}.dump());
  files::writeBytesAtomic(f.data.path() / "instruments" / "ghost.bin", {1, 2, 3});
  const CommandError ghost = expectError([&] { f.run("track.setInstrument", {{"track", track}, {"instrument", "Ghost Strings"}}); });
  CHECK(ghost.code == errc::plugin);
  CHECK(std::string(ghost.what()).find("vst3:Not Installed") != std::string::npos);
  // A damaged file hides one entry, not the library.
  files::writeTextAtomic(f.data.path() / "instruments" / "broken.json", "{ nope");
  CHECK(f.run("instrument.list")["instruments"].size() >= 13);
}

TEST_CASE("settle times: the slot's library entry, the plugin's entries, a table, the default", "[instruments][settle]") {
  EngineFixture f;
  // Built-in devices play at once.
  const std::string track = f.run("track.add")["id"];
  const std::string slot = f.run("track.setInstrument", {{"track", track}, {"plugin", "builtin:synth"}})["slot"];
  const auto ready = f.host().readiness(slot);
  REQUIRE(ready.has_value());
  CHECK(ready->settleSec == 0.0);
  CHECK(ready->loadedSec >= 0.0);
  CHECK(ready->loadedSec < 30.0);
  CHECK_FALSE(f.host().readiness("p999").has_value());

  // instrument.save keeps a settleSec with the sound.
  f.run("instrument.save", {{"slot", slot}, {"name", "Slow Pad"}, {"settleSec", 3}});
  CHECK(f.run("instrument.get", {{"name", "Slow Pad"}})["settleSec"] == 3);

  InstrumentLibrary library(f.data.path() / "other-library", {});
  const std::vector<std::uint8_t> state{1, 2, 3};
  library.save({{"name", "BBC Strings"}, {"plugin", "vst3:BBC Symphony Orchestra"}, {"settleSec", 20}}, state, false);
  library.save({{"name", "BBC Brass"}, {"plugin", "vst3:BBC Symphony Orchestra"}, {"settleSec", 25}}, state, false);
  library.save({{"name", "Grand"}, {"plugin", "vst3:Kontakt 8"}}, state, false);
  CHECK(library.settleSec("BBC Strings", "vst3:BBC Symphony Orchestra") == 20.0);
  CHECK(library.settleSec("bbc strings", "") == 20.0);
  CHECK(library.settleSec("", "vst3:bbc symphony orchestra") == 25.0);  // the most any entry asks
  CHECK_FALSE(library.settleSec("Grand", "vst3:Kontakt 8").has_value());
  CHECK_FALSE(library.settleSec("Nope", "vst3:Other").has_value());

  CHECK(knownSettleSec("vst3:BBC Symphony Orchestra") == 15.0);
  CHECK(knownSettleSec("vst3:Kontakt 8") == 12.0);
  CHECK(knownSettleSec("vst2:Some Synth") == 12.0);
  CHECK(knownSettleSec("builtin:drums") == 0.0);
}
