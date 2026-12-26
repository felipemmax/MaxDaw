#include <algorithm>
#include <map>
#include <optional>
#include <stdexcept>

#include <catch2/matchers/catch_matchers_string.hpp>

#include "TestSupport.h"
#include "core/model/ProjectJson.h"

using namespace maxdaw;
using namespace maxdaw::test;
using Catch::Matchers::ContainsSubstring;

namespace {

struct RecordingListener : Session::Listener {
  std::vector<ChangeSet> changes;
  std::vector<std::size_t> tracksBefore;
  void projectChanged(const ChangeSet& change, const Project& before) override {
    changes.push_back(change);
    tracksBefore.push_back(before.tracks.size());
  }
};

void addTrack(Project& project, const std::string& name) {
  Track track;
  track.id = project.allocId(idPrefix::track);
  track.name = name;
  project.tracks.push_back(track);
}

bool contains(const std::vector<std::string>& list, const std::string& value) {
  return std::find(list.begin(), list.end(), value) != list.end();
}

}  // namespace

TEST_CASE("a transaction is one undo step", "[session]") {
  Session session;
  CHECK_FALSE(session.canUndo());
  CHECK_FALSE(session.isDirty());

  session.transact("add two", [](Project& p) {
    addTrack(p, "A");
    addTrack(p, "B");
  });
  CHECK(session.project().tracks.size() == 2);
  CHECK(session.isDirty());
  CHECK(session.undoLabels() == std::vector<std::string>{"add two"});

  REQUIRE(session.undo());
  CHECK(session.project().tracks.empty());
  CHECK(session.redoLabels() == std::vector<std::string>{"add two"});
  CHECK_FALSE(session.undo());

  REQUIRE(session.redo());
  CHECK(session.project().tracks.size() == 2);
  CHECK(session.project().nextId == 3);
  CHECK_FALSE(session.redo());

  SECTION("a new edit clears the redo stack") {
    session.undo();
    session.transact("other", [](Project& p) { addTrack(p, "C"); });
    CHECK_FALSE(session.canRedo());
    CHECK(session.undoLabels() == std::vector<std::string>{"other"});
  }
  SECTION("a transaction that changes nothing leaves no step") {
    session.transact("noop", [](Project&) {});
    CHECK(session.undoLabels().size() == 1);
  }
}

TEST_CASE("transactions roll back on failure", "[session]") {
  Session session;
  session.transact("setup", [](Project& p) { addTrack(p, "A"); });
  const Project before = session.project();

  SECTION("exception from the edit") {
    CHECK_THROWS_AS(session.transact("boom", [](Project& p) {
                      addTrack(p, "B");
                      throw std::runtime_error("boom");
                    }),
                    std::runtime_error);
  }
  SECTION("edit leaves the project invalid") {
    const auto error = expectError([&] { session.transact("bad", [](Project& p) { p.tracks[0].pan = 7; }); });
    CHECK(error.code == errc::invalid);
    CHECK_THAT(error.what(), ContainsSubstring("pan 7 is outside"));
  }
  CHECK(sameContent(session.project(), before));
  CHECK(session.project().nextId >= before.nextId);
  CHECK(session.undoLabels() == std::vector<std::string>{"setup"});
  CHECK_FALSE(session.inTransaction());
}

TEST_CASE("nested transactions join the outer step and have their own savepoint", "[session]") {
  Session session;
  session.transact("outer", [&](Project& p) {
    addTrack(p, "A");
    CHECK(session.inTransaction());
    session.transact("inner ok", [](Project& q) { addTrack(q, "B"); });
    // A failing nested call undoes only itself; the caller may carry on.
    CHECK_THROWS(session.transact("inner bad", [](Project& q) {
      addTrack(q, "C");
      throw CommandError(errc::invalid, "nope");
    }));
    CHECK(p.tracks.size() == 2);
    CHECK_THROWS(session.transact("inner invalid", [](Project& q) { q.tracks[0].pan = -9; }));
    CHECK(p.tracks[0].pan == 0);
    addTrack(p, "D");
  });
  CHECK(session.project().tracks.size() == 3);
  CHECK(session.undoLabels() == std::vector<std::string>{"outer"});
  session.undo();
  CHECK(session.project().tracks.empty());
}

TEST_CASE("edit() and history calls respect transaction state", "[session]") {
  Session session;
  CHECK(expectError([&] { session.edit(); }).code == errc::internal);
  session.transact("t", [&](Project& p) {
    CHECK(&session.edit() == &p);
    addTrack(p, "A");
    CHECK(expectError([&] { session.undo(); }).code == errc::state);
    CHECK(expectError([&] { session.newProject(); }).code == errc::state);
    CHECK(expectError([&] { session.save(); }).code == errc::state);
  });
  CHECK(session.project().tracks.size() == 1);
}

TEST_CASE("a project gets its name without an undo step", "[session]") {
  TempDir temp;
  Session session;
  const std::string untitled = session.project().name;
  session.transact("add A", [](Project& p) { addTrack(p, "A"); });
  session.transact("add B", [](Project& p) { addTrack(p, "B"); });
  session.transact("rename", [](Project& p) { p.name = "By hand"; });
  session.undo();
  session.undo();
  REQUIRE(session.project().name == untitled);
  session.save(temp.path() / "Song");

  RecordingListener listener;
  session.addListener(&listener);
  session.nameProject("Song");
  CHECK(session.project().name == "Song");
  CHECK(session.isDirty());
  REQUIRE(listener.changes.size() == 1);
  CHECK(listener.changes[0].settings);
  CHECK(listener.changes[0].tracks.empty());
  session.nameProject("Song");
  CHECK(listener.changes.size() == 1);
  session.removeListener(&listener);

  // Every step is there, takes back what it did, and leaves the name alone.
  CHECK(session.undoLabels() == std::vector<std::string>{"add A"});
  CHECK(session.redoLabels() == std::vector<std::string>{"add B", "rename"});
  REQUIRE(session.undo());
  CHECK(session.project().tracks.empty());
  CHECK(session.project().name == "Song");
  CHECK(session.isDirty());  // what was saved has no name yet, at any step
  REQUIRE(session.redo());
  CHECK(session.isDirty());
  REQUIRE(session.redo());
  CHECK(session.project().tracks.size() == 2);
  CHECK(session.project().name == "Song");
  // One that is about the name is what it was.
  REQUIRE(session.redo());
  CHECK(session.project().name == "By hand");
  REQUIRE(session.undo());
  CHECK(session.project().name == "Song");

  session.save();
  CHECK_FALSE(session.isDirty());
  CHECK(parseProject(files::readText(temp.path() / "Song" / "project.json")).name == "Song");
  session.transact("t", [&](Project&) { CHECK(expectError([&] { session.nameProject("X"); }).code == errc::state); });
}

TEST_CASE("undo history is capped", "[session]") {
  Session session;
  session.setUndoLimit(3);
  for (int i = 0; i < 10; ++i) session.transact("step " + std::to_string(i), [&](Project& p) { addTrack(p, "T"); });
  CHECK(session.undoLabels() == std::vector<std::string>{"step 9", "step 8", "step 7"});
  CHECK(session.undo());
  CHECK(session.undo());
  CHECK(session.undo());
  CHECK_FALSE(session.undo());
  CHECK(session.project().tracks.size() == 7);
}

TEST_CASE("listeners receive a change set describing the edit", "[session]") {
  Session session;
  RecordingListener listener;
  session.addListener(&listener);

  session.transact("add", [](Project& p) {
    addTrack(p, "A");
    addTrack(p, "B");
  });
  REQUIRE(listener.changes.size() == 1);
  CHECK(listener.changes[0].structure);
  CHECK(contains(listener.changes[0].tracks, "t1"));
  CHECK_FALSE(listener.changes[0].reset);

  session.transact("mix", [](Project& p) { p.tracks[1].volumeDb = -3; });
  CHECK_FALSE(listener.changes[1].structure);
  CHECK(listener.changes[1].tracks == std::vector<std::string>{"t2"});
  CHECK(listener.changes[1].clips.empty());

  session.transact("clip", [](Project& p) {
    Clip clip;
    clip.id = p.allocId(idPrefix::clip);
    p.tracks[0].clips.push_back(clip);
  });
  CHECK(listener.changes[2].clips == std::vector<std::string>{"c3"});
  CHECK(listener.changes[2].tracks.empty());
  CHECK_FALSE(listener.changes[2].structure);

  session.transact("notes", [](Project& p) { p.tracks[0].clips[0].notes.push_back({0, 1, 60, 100}); });
  CHECK(listener.changes[3].clips == std::vector<std::string>{"c3"});

  session.transact("route", [](Project& p) { p.tracks[0].output = "t2"; });
  CHECK(listener.changes[4].structure);

  session.transact("tempo", [](Project& p) { p.tempo[0].bpm = 90; });
  CHECK(listener.changes[5].tempo);
  CHECK_FALSE(listener.changes[5].transportOnly());

  session.transact("loop", [](Project& p) { p.loop.enabled = true; });
  CHECK(listener.changes[6].transportOnly());

  session.transact("name", [](Project& p) { p.name = "Renamed"; });
  CHECK(listener.changes[7].settings);

  session.transact("remove clip", [](Project& p) { p.tracks[0].clips.clear(); });
  CHECK(listener.changes[8].clips == std::vector<std::string>{"c3"});

  session.undo();
  CHECK(listener.changes[9].clips == std::vector<std::string>{"c3"});

  session.newProject();
  CHECK(listener.changes[10].reset);

  // Listeners get the project as it was, so they can diff without keeping a copy.
  CHECK(listener.tracksBefore[0] == 0);
  CHECK(listener.tracksBefore[1] == 2);
  CHECK(listener.tracksBefore[10] == 2);

  session.removeListener(&listener);
  session.transact("silent", [](Project& p) { addTrack(p, "X"); });
  CHECK(listener.changes.size() == 11);
}

TEST_CASE("save creates the project directory layout and load restores it", "[session][io]") {
  TempDir temp;
  const auto dir = temp.path() / "My Söng";

  Session session;
  CHECK(expectError([&] { session.save(); }).code == errc::state);
  session.newProject(makeRichProject());
  session.transact("edit", [](Project& p) { p.name = "Saved"; });
  session.save(dir);

  CHECK_FALSE(session.isDirty());
  CHECK(session.hasDirectory());
  CHECK(std::filesystem::is_regular_file(dir / "project.json"));
  CHECK(std::filesystem::is_directory(dir / "plugin-state"));
  CHECK(std::filesystem::is_directory(dir / "audio"));
  CHECK(std::filesystem::is_directory(dir / "renders"));
  CHECK_FALSE(std::filesystem::exists(dir / "project.json.tmp"));
  CHECK(session.resolvePath("audio/vox.wav") == (session.directory() / "audio" / "vox.wav"));

  Session other;
  other.transact("junk", [](Project& p) { addTrack(p, "junk"); });
  other.load(dir);
  CHECK(other.project() == session.project());
  CHECK_FALSE(other.isDirty());
  CHECK_FALSE(other.canUndo());
  CHECK(other.directory() == session.directory());

  SECTION("the json file itself is accepted as the path") {
    Session third;
    third.load(dir / "project.json");
    CHECK(third.project().name == "Saved");
  }
  SECTION("save in place after an edit") {
    other.transact("rename", [](Project& p) { p.name = "Again"; });
    CHECK(other.isDirty());
    other.save();
    CHECK(parseProject(files::readText(dir / "project.json")).name == "Again");
  }
  SECTION("saving elsewhere copies referenced audio and plugin state") {
    files::writeTextAtomic(dir / "audio" / "vox.wav", "RIFFdata");
    files::writeTextAtomic(dir / "plugin-state" / "p4.bin", "state");
    const auto copy = temp.path() / "copy";
    other.save(copy);
    CHECK(files::readText(copy / "audio" / "vox.wav") == "RIFFdata");
    CHECK(other.readPluginState(*other.project().tracks[1].instrument) == std::vector<std::uint8_t>{'s', 't', 'a', 't', 'e'});
    CHECK(other.directory() == std::filesystem::absolute(copy).lexically_normal());
  }
  SECTION("a broken file does not disturb the open project") {
    const Project before = other.project();
    files::writeTextAtomic(dir / "project.json", "{ not json");
    CHECK(expectError([&] { other.load(dir); }).code == errc::invalid);
    files::writeTextAtomic(dir / "project.json", R"({"format": "maxdaw-project", "sampleRate": 3})");
    CHECK(expectError([&] { other.load(dir); }).code == errc::invalid);
    CHECK(other.project() == before);
  }
  SECTION("missing project") {
    const auto error = expectError([&] { other.load(temp.path() / "nowhere"); });
    CHECK(error.code == errc::notFound);
    CHECK_FALSE(error.hint.empty());
  }
}

TEST_CASE("plugin state travels through the PluginStateStore hooks", "[session][io]") {
  struct FakeStore : PluginStateStore {
    std::map<std::string, std::vector<std::uint8_t>> live;
    std::map<std::string, std::vector<std::uint8_t>> restored;
    std::optional<std::vector<std::uint8_t>> captureState(const PluginSlot& slot) override {
      const auto it = live.find(slot.id);
      return it == live.end() ? std::nullopt : std::optional(it->second);
    }
    void restoreState(const PluginSlot& slot, const std::vector<std::uint8_t>& state) override { restored[slot.id] = state; }
  };

  TempDir temp;
  Session session;
  session.newProject(makeRichProject());
  const std::string busFx = session.project().tracks[0].fx[0].id;        // no state yet
  const std::string master = session.project().master.fx[0].id;          // no live instance

  FakeStore store;
  store.live[busFx] = {1, 2, 3, 0, 255};
  session.setPluginStateStore(&store);
  session.save(temp.path());

  // The slot now references its state file, and the blob is on disk untouched.
  const auto slot = session.project().findSlot(busFx);
  CHECK(slot.slot->state == "plugin-state/" + busFx + ".bin");
  CHECK(files::readBytes(temp.path() / "plugin-state" / (busFx + ".bin")) == std::vector<std::uint8_t>{1, 2, 3, 0, 255});
  CHECK(session.project().findSlot(master).slot->state.empty());
  CHECK(session.readPluginState(*slot.slot) == std::vector<std::uint8_t>{1, 2, 3, 0, 255});
  CHECK_FALSE(session.readPluginState(*session.project().findSlot(master).slot));

  FakeStore loader;
  Session other;
  other.setPluginStateStore(&loader);
  other.load(temp.path());
  REQUIRE(loader.restored.size() == 1);
  CHECK(loader.restored[busFx] == std::vector<std::uint8_t>{1, 2, 3, 0, 255});
}

TEST_CASE("callOnMainThread uses the installed dispatcher", "[session]") {
  Session session;
  int inlineCalls = 0;
  session.callOnMainThread([&] { ++inlineCalls; });
  CHECK(inlineCalls == 1);

  int dispatched = 0;
  session.setMainThreadDispatcher([&](const std::function<void()>& job) {
    ++dispatched;
    job();
  });
  session.callOnMainThread([&] { ++inlineCalls; });
  CHECK(dispatched == 1);
  CHECK(inlineCalls == 2);
}

TEST_CASE("ids are never reused, whatever happens to the history", "[session][ids]") {
  Session session;
  const auto add = [&] {
    std::string id;
    session.transact("add", [&](Project& p) {
      addTrack(p, "T");
      id = p.tracks.back().id;
    });
    return id;
  };

  CHECK(add() == "t1");
  SECTION("after undo") {
    session.undo();
    CHECK(session.project().tracks.empty());
    CHECK(session.project().nextId == 2);
    CHECK(add() == "t2");  // not t1 again: a stale "t1" must not come to mean another track
  }
  SECTION("after undo and redo") {
    session.undo();
    session.redo();
    CHECK(session.project().tracks.front().id == "t1");
    CHECK(add() == "t2");
    session.undo();
    session.undo();
    CHECK(add() == "t3");
  }
  SECTION("after a rolled-back transaction") {
    CHECK_THROWS(session.transact("fails", [](Project& p) {
      addTrack(p, "ghost");  // t2, never seen by anyone, still not handed out twice
      throw std::runtime_error("no");
    }));
    CHECK(add() == "t3");
    // The burnt id alone is not an edit: nothing new to undo, and not dirty-making.
    CHECK(session.undoLabels().size() == 2);
  }
  SECTION("after a rolled-back nested transaction") {
    session.transact("outer", [&](Project&) {
      CHECK_THROWS(session.transact("inner", [](Project& q) {
        addTrack(q, "ghost");
        throw std::runtime_error("no");
      }));
    });
    CHECK(session.undoLabels().size() == 1);  // the outer step changed nothing
    CHECK(add() == "t3");
  }
  SECTION("after reloading an older file") {
    TempDir temp;
    session.save(temp.path());  // the file says nextId 2
    CHECK(add() == "t2");
    CHECK(session.reloadFromDisk());
    CHECK(session.project().tracks.size() == 1);
    CHECK(add() == "t3");
  }
}

TEST_CASE("dirty follows the saved state, not the number of edits", "[session][io]") {
  TempDir temp;
  Session session;
  session.transact("add", [](Project& p) { addTrack(p, "A"); });
  CHECK(session.isDirty());
  session.save(temp.path());
  CHECK_FALSE(session.isDirty());

  session.transact("extra", [](Project& p) { addTrack(p, "Extra"); });
  CHECK(session.isDirty());
  session.undo();
  CHECK_FALSE(session.isDirty());  // back to exactly what is on disk
  session.redo();
  CHECK(session.isDirty());
  session.undo();
  session.undo();
  CHECK(session.isDirty());  // before the saved state is also "different from disk"
  session.redo();
  CHECK_FALSE(session.isDirty());

  SECTION("a failed edit does not make the project dirty") {
    CHECK_THROWS(session.transact("bad", [](Project& p) { p.tracks[0].pan = 7; }));
    CHECK_FALSE(session.isDirty());
  }
  SECTION("reloading makes the model equal to the file again") {
    session.transact("local", [](Project& p) { p.name = "Local"; });
    Project edited = parseProject(files::readText(temp.path() / "project.json"));
    edited.name = "Edited by hand";
    files::writeTextAtomic(temp.path() / "project.json", serializeProject(edited));

    CHECK(session.reloadFromDisk());
    CHECK(session.project().name == "Edited by hand");
    CHECK_FALSE(session.isDirty());
    CHECK(session.undoLabels().front() == "project.reload");
    CHECK_FALSE(session.reloadFromDisk());  // nothing new on disk
    CHECK_FALSE(session.isDirty());
    session.undo();
    CHECK(session.project().name == "Local");
    CHECK(session.isDirty());
  }
  SECTION("a new project starts clean") {
    session.transact("x", [](Project& p) { p.name = "X"; });
    session.newProject();
    CHECK_FALSE(session.isDirty());
  }
}

TEST_CASE("transactions sharing a merge key are one undo step", "[session][gesture]") {
  Session session;
  RecordingListener listener;
  session.transact("add", [](Project& p) { addTrack(p, "A"); });
  session.addListener(&listener);
  const auto setVolume = [&](double db) { session.transact("track.set", [db](Project& p) { p.tracks[0].volumeDb = db; }); };

  {
    const Session::MergeScope drag(session, "fader-1");
    setVolume(-1);
  }
  for (const double db : {-2.0, -3.0, -4.0}) {
    const Session::MergeScope drag(session, "fader-1");
    setVolume(db);
  }
  CHECK(listener.changes.size() == 4);  // every move is still broadcast
  CHECK(session.undoLabels() == std::vector<std::string>{"track.set", "add"});

  SECTION("one undo reverts the whole gesture, one redo replays it") {
    session.undo();
    CHECK(session.project().tracks[0].volumeDb == 0);
    session.redo();
    CHECK(session.project().tracks[0].volumeDb == -4);
  }
  SECTION("a different key starts a new step") {
    const Session::MergeScope drag(session, "fader-2");
    setVolume(-9);
    CHECK(session.undoLabels().size() == 3);
    session.undo();
    CHECK(session.project().tracks[0].volumeDb == -4);
  }
  SECTION("an edit without a key ends the run") {
    setVolume(-5);
    CHECK(session.undoLabels().size() == 3);
    const Session::MergeScope drag(session, "fader-1");
    setVolume(-6);
    CHECK(session.undoLabels().size() == 4);
  }
  SECTION("undo ends the run, so the same key cannot fold into an older step") {
    session.undo();
    const Session::MergeScope drag(session, "fader-1");
    setVolume(-7);
    CHECK(session.undoLabels() == std::vector<std::string>{"track.set", "add"});
    session.undo();
    CHECK(session.project().tracks[0].volumeDb == 0);
  }
  SECTION("merged steps keep the history cap meaningful") {
    session.setUndoLimit(3);
    for (int i = 0; i < 50; ++i) {
      const Session::MergeScope drag(session, "pan-drag");
      session.transact("track.set", [i](Project& p) { p.tracks[0].pan = i / 100.0; });
    }
    CHECK(session.undoLabels().size() == 3);
    CHECK(session.undoLabels().back() == "add");
  }
}

TEST_CASE("a throwing listener cannot undo or hide a committed edit", "[session]") {
  struct Throwing : Session::Listener {
    void projectChanged(const ChangeSet&, const Project&) override { throw CommandError(errc::plugin, "engine hiccup"); }
  };
  Session session;
  Throwing bad;
  RecordingListener good;
  session.addListener(&bad);
  session.addListener(&good);

  CHECK_NOTHROW(session.transact("add", [](Project& p) { addTrack(p, "A"); }));
  CHECK(session.project().tracks.size() == 1);
  CHECK(good.changes.size() == 1);  // the listener after the failing one was still told
  CHECK_NOTHROW(session.undo());
  CHECK(good.changes.size() == 2);
}

TEST_CASE("change sets name the plugin slots that changed", "[session]") {
  Session session;
  session.newProject(makeRichProject());
  RecordingListener listener;
  session.addListener(&listener);
  const std::string busFx = session.project().tracks[0].fx[0].id;
  const std::string instrument = session.project().tracks[1].instrument->id;

  session.transact("bypass", [](Project& p) { p.tracks[0].fx[0].bypass = false; });
  CHECK(listener.changes[0].slots == std::vector<std::string>{busFx});
  CHECK(listener.changes[0].structure);

  std::string added;
  session.transact("add fx", [&](Project& p) {
    added = p.allocId(idPrefix::pluginSlot);
    p.tracks[1].fx.push_back({added, "builtin:delay", false, "", "", json::object()});
  });
  CHECK(listener.changes[1].slots == std::vector<std::string>{added});

  session.transact("remove track", [](Project& p) {
    p.tracks[1].output = kMasterId;
    p.tracks[1].sends.clear();
    p.tracks.erase(p.tracks.begin());
  });
  CHECK(listener.changes[2].slots == std::vector<std::string>{busFx});

  session.transact("mix only", [](Project& p) { p.tracks[0].volumeDb = -1; });
  CHECK(listener.changes[3].slots.empty());

  session.transact("drop instrument", [](Project& p) { p.tracks[0].instrument.reset(); });
  CHECK(listener.changes[4].slots == std::vector<std::string>{instrument});
}

TEST_CASE("workers read the project through a snapshot", "[session]") {
  Session session;
  session.transact("add", [](Project& p) { addTrack(p, "A"); });
  int dispatched = 0;
  session.setMainThreadDispatcher([&](const std::function<void()>& job) {
    ++dispatched;
    job();
  });
  const std::shared_ptr<const Project> snapshot = session.snapshotOnMainThread();
  CHECK(dispatched == 1);
  session.transact("more", [](Project& p) { addTrack(p, "B"); });
  CHECK(snapshot->tracks.size() == 1);  // unaffected by later edits
}

TEST_CASE("nested transactions can run without savepoints for all-or-nothing callers", "[session]") {
  Session session;
  session.transact("setup", [](Project& p) { addTrack(p, "A"); });
  CHECK_THROWS(session.transact("atomic", [&](Project&) {
    const Session::NoSavepointScope scope(session);
    session.transact("one", [](Project& q) { addTrack(q, "B"); });
    session.transact("two", [](Project& q) { q.tracks[0].pan = 5; });  // invalid: rethrown by the caller
  }));
  CHECK(session.project().tracks.size() == 1);
  CHECK(session.project().tracks[0].pan == 0);
  CHECK(session.undoLabels().size() == 1);
}
