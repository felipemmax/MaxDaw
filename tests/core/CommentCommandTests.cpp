// comment.* commands: anchoring, identity, undo/dirty semantics, anchors following
// clip edits, listing, context for agents, and the comments in overview/clip output.

#include <algorithm>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "TestSupport.h"
#include "core/model/Comments.h"

using namespace maxdaw;
using namespace maxdaw::test;
using Catch::Matchers::ContainsSubstring;

namespace {

const CallerInfo kFelipe{"human", "Felipe"};
const CallerInfo kClaude{"agent", "claude-code"};

// Runs a command as someone in particular (the fixture's own context is the default agent).
json runAs(CoreFixture& f, const CallerInfo& who, const std::string& name, const json& params = json::object()) {
  CommandContext context = f.context;
  context.setCaller(who);
  return f.registry.run(context, name, params);
}

std::string str(const json& value) { return value.get<std::string>(); }

const Comment& stored(const CoreFixture& f, const json& id) { return f.project().requireComment(id.get<std::string>()); }

// Drums t1 "Bateria" with clip "Groove" @0 len 16 (one C2 per beat) and clip "Fill" @16 len 8.
struct Song {
  CoreFixture f;
  std::string drums, groove, fill;
  Song() {
    drums = str(f.run("track.add", {{"name", "Bateria"}})["id"]);
    groove = str(f.run("clip.add", {{"track", drums}, {"length", 16}, {"name", "Groove"}, {"notes", "C2:q*16"}})["id"]);
    fill = str(f.run("clip.add", {{"track", drums}, {"start", 16}, {"length", 8}, {"name", "Fill"}, {"notes", "D2:e*16"}})["id"]);
  }
};

}  // namespace

TEST_CASE("comment.add anchors a comment, labels it and signs it with the caller", "[comments][commands]") {
  Song s;
  CoreFixture& f = s.f;

  const json added = runAs(f, kFelipe, "comment.add", {{"track", s.drums}, {"bars", "5-6"}, {"message", "fill mais agressivo"}});
  CHECK(added["label"] == "Bateria (t1) · bars 5-6");
  CHECK(added["assignee"] == "agent");  // a human's request is for an agent
  CHECK(added["beats"] == json::array({16.0, 24.0}));
  const Comment& request = stored(f, added["id"]);
  CHECK(request.author == "Felipe");
  CHECK(request.authorKind == "human");
  CHECK(request.status == "open");
  CHECK(request.text == "fill mais agressivo");
  CHECK_FALSE(request.createdAt.empty());

  // An agent's comment is for the human; tags are normalised.
  const json question = runAs(f, kClaude, "comment.add",
                              {{"message", "  Qual kit?  "}, {"tags", json::array({"Question", "question", " todo "})}});
  CHECK(question["assignee"] == "human");
  CHECK(question["label"] == "project");
  CHECK(stored(f, question["id"]).text == "Qual kit?");
  CHECK(stored(f, question["id"]).tags == std::vector<std::string>{"question", "todo"});
  CHECK(stored(f, question["id"]).author == "claude-code");

  // On a clip: positions are given in project bars and stored clip-relative.
  const json onClip = f.run("comment.add", {{"clip", s.fill}, {"at", "5.3"}, {"pitchLow", 36}, {"pitchHigh", 38}, {"message", "x"}});
  const Comment& clipComment = stored(f, onClip["id"]);
  CHECK(clipComment.anchor.clip == s.fill);
  CHECK(clipComment.anchor.track == s.drums);
  CHECK(clipComment.anchor.start == 2.0);
  CHECK_FALSE(clipComment.anchor.end.has_value());
  CHECK(onClip["label"] == "Bateria (t1) · clip Fill (c3) · bar 5.3 · notes C2-D2");
  CHECK(onClip["beats"] == json::array({18.0}));

  // Other position forms; an explicit author overrides the caller.
  CHECK(f.run("comment.add", {{"track", s.drums}, {"bar", 2}, {"message", "x"}})["beats"] == json::array({4.0, 8.0}));
  CHECK(f.run("comment.add", {{"track", s.drums}, {"start", 1.5}, {"end", 3}, {"message", "x"}})["label"] ==
        "Bateria (t1) · bars 1.2.50-1.4");
  CHECK(f.run("comment.add", {{"track", "master"}, {"message", "x"}})["label"] == "Master");
  const json signedAs = f.run("comment.add", {{"message", "x"}, {"author", "Ana"}, {"authorKind", "human"}, {"assignee", "any"}});
  CHECK(stored(f, signedAs["id"]).author == "Ana");
  CHECK(stored(f, signedAs["id"]).authorKind == "human");
  CHECK(stored(f, signedAs["id"]).assignee == "any");

  // Mistakes are refused with a hint.
  const auto code = [&](const json& params) { return expectError([&] { f.run("comment.add", params); }).code; };
  CHECK(code({{"track", "t99"}, {"message", "x"}}) == errc::notFound);
  CHECK(code({{"clip", "c99"}, {"message", "x"}}) == errc::notFound);
  CHECK(code({{"slot", "p99"}, {"message", "x"}}) == errc::notFound);
  CHECK(code({{"message", "   "}}) == errc::invalid);
  CHECK(code({{"bars", "5-6"}, {"at", "5.1"}, {"message", "x"}}) == errc::invalid);
  CHECK(code({{"start", 4}, {"end", 2}, {"message", "x"}}) == errc::invalid);
  CHECK(code({{"end", 2}, {"message", "x"}}) == errc::invalid);
  CHECK(code({{"bars", "0"}, {"message", "x"}}) == errc::invalid);
  CHECK(code({{"at", "1.5"}, {"message", "x"}}) == errc::invalid);
  CHECK(code({{"param", "cutoff"}, {"message", "x"}}) == errc::invalid);
  CHECK(code({{"pitchLow", 60}, {"pitchHigh", 50}, {"message", "x"}}) == errc::invalid);
  CHECK(code({{"message", "x"}, {"assignee", "bob"}}) == errc::invalid);
  const std::string other = str(f.run("track.add", {{"name", "Baixo"}})["id"]);
  const CommandError wrongTrack = expectError([&] { f.run("comment.add", {{"clip", s.fill}, {"track", other}, {"message", "x"}}); });
  CHECK(wrongTrack.code == errc::invalid);
  CHECK_FALSE(wrongTrack.hint.empty());
}

TEST_CASE("a clip comment must sit inside its clip; other edits never re-check the old place", "[comments][commands][clips]") {
  Song s;  // the Fill is beats 16-24, bars 5-6
  CoreFixture& f = s.f;

  // Bars are project bars even with a clip: "the Fill's first two bars" is --bars 5-6.
  const CommandError clipBars =
      expectError([&] { runAs(f, kFelipe, "comment.add", {{"clip", s.fill}, {"bars", "1-2"}, {"message", "primeiros compassos do fill"}}); });
  CHECK(clipBars.code == errc::invalid);
  CHECK_THAT(std::string(clipBars.what()), ContainsSubstring("outside clip c3"));
  CHECK_THAT(clipBars.hint, ContainsSubstring("--bars 5"));
  const auto code = [&](const json& params) { return expectError([&] { f.run("comment.add", params); }).code; };
  CHECK(code({{"clip", s.fill}, {"bar", 9}, {"message", "fora do clip"}}) == errc::invalid);
  CHECK(code({{"clip", s.fill}, {"bars", "6-7"}, {"message", "passa do fim"}}) == errc::invalid);
  CHECK(code({{"clip", s.fill}, {"start", 24}, {"message", "no fim exato"}}) == errc::invalid);
  CHECK(code({{"clip", s.fill}, {"start", 15}, {"end", 18}, {"message", "começa antes"}}) == errc::invalid);
  CHECK(f.project().comments.empty());

  const json inside = runAs(f, kFelipe, "comment.add", {{"clip", s.fill}, {"bars", "5-6"}, {"message", "o fill inteiro"}});
  CHECK(inside["beats"] == json::array({16.0, 24.0}));
  CHECK(stored(f, inside["id"]).anchor.start == 0.0);
  CHECK(f.run("comment.add", {{"clip", s.fill}, {"at", "6.4"}, {"message", "última batida"}})["beats"] == json::array({23.0}));

  // A comment stored somewhere odd (a file from an older version: before the clip, so
  // before beat 0 once the clip moved left) can still be edited and re-placed.
  const std::string id = str(inside["id"]);
  f.session.editComments([&](Project& project) { project.requireComment(id).anchor.start = -16.0; });
  CHECK(f.run("comment.set", {{"id", id}, {"message", "texto novo"}})["changed"] == json::array({"text"}));
  CHECK(f.run("comment.set", {{"id", id}, {"assignee", "any"}})["changed"] == json::array({"assignee"}));
  CHECK(f.run("comment.set", {{"id", id}, {"tags", {"timing"}}})["changed"] == json::array({"tags"}));
  CHECK(stored(f, id).anchor.start == -16.0);
  f.run("comment.set", {{"id", id}, {"bar", 6}});
  CHECK(f.run("comment.get", {{"id", id}, {"context", false}})["beats"] == json::array({20.0, 24.0}));

  // Moving the clip later moves the comment with it; editing it still works.
  f.run("clip.set", {{"clip", s.fill}, {"start", 8}});
  CHECK(f.run("comment.get", {{"id", id}, {"context", false}})["beats"] == json::array({12.0, 16.0}));
  CHECK(f.run("comment.set", {{"id", id}, {"message", "depois de mover"}})["label"] == "Bateria (t1) · clip Fill (c3) · bar 4");
}

TEST_CASE("a point and a whole bar read differently", "[comments][commands]") {
  Song s;
  CoreFixture& f = s.f;
  const json point = runAs(f, kFelipe, "comment.add", {{"track", s.drums}, {"at", "6.1"}, {"message", "no primeiro tempo"}});
  const json bar = runAs(f, kFelipe, "comment.add", {{"track", s.drums}, {"bar", 6}, {"message", "o compasso inteiro"}});
  CHECK(point["label"] == "Bateria (t1) · bar 6.1");
  CHECK(point["beats"] == json::array({20.0}));
  CHECK(bar["label"] == "Bateria (t1) · bar 6");
  CHECK(bar["beats"] == json::array({20.0, 24.0}));
  const std::string overview = str(f.run("project.overview")["text"]);
  CHECK_THAT(overview, ContainsSubstring("! n4 bar 6.1 → agent: no primeiro tempo"));
  CHECK_THAT(overview, ContainsSubstring("! n5 bar 6 → agent: o compasso inteiro"));
}

TEST_CASE("comment.get lists the notes still sounding from before the window", "[comments][commands]") {
  CoreFixture f;
  const std::string piano = str(f.run("track.add", {{"name", "Piano"}})["id"]);
  // Two chords of two bars each: C-E-G sounds through bars 1-2, F-A-C through bars 3-4.
  const std::string pad = str(
      f.run("clip.add", {{"track", piano}, {"name", "Pad"}, {"notes", "[C4 E4 G4]:w+w [F4 A4 C5]:w+w"}})["id"]);
  const json id = runAs(f, kFelipe, "comment.add", {{"clip", pad}, {"bars", "2"}, {"message", "acorde muito alto aqui"}})["id"];

  const json midi = f.run("comment.get", {{"id", id}})["context"]["midi"];
  REQUIRE(midi.size() == 1);
  CHECK(midi[0]["at"] == 4.0);
  CHECK(midi[0]["noteCount"] == 0);  // nothing starts in bar 2...
  REQUIRE(midi[0]["held"].size() == 3);  // ...but the chord from bar 1 still sounds
  CHECK(midi[0]["held"][0] == json{{"index", 0}, {"note", "C4"}, {"start", 0.0}, {"length", 8.0}, {"velocity", 100}});
  CHECK(midi[0]["held"][2]["note"] == "G4");

  // Bars 2-3: the held chord plus the one starting in bar 3, each listed once.
  f.run("comment.set", {{"id", id}, {"bars", "2-3"}});
  const json both = f.run("comment.get", {{"id", id}})["context"]["midi"][0];
  CHECK(both["held"].size() == 3);
  CHECK(both["noteCount"] == 3);
  CHECK(both["indices"] == json::array({3, 4, 5}));
  CHECK_THAT(str(both["notes"]), ContainsSubstring("F4"));
  CHECK_THAT(str(both["notes"]), !ContainsSubstring("E4"));

  // A pitch range applies to held notes too; a window starting on a note start has none.
  f.run("comment.set", {{"id", id}, {"bars", "2"}, {"pitchLow", 64}});
  CHECK(f.run("comment.get", {{"id", id}})["context"]["midi"][0]["held"] == json::array({json{
                                                                               {"index", 1}, {"note", "E4"}, {"start", 0.0}, {"length", 8.0}, {"velocity", 100}}}));
  f.run("comment.set", {{"id", id}, {"bars", "3"}, {"clear", {"pitch"}}});
  CHECK_FALSE(f.run("comment.get", {{"id", id}})["context"]["midi"][0].contains("held"));
}

TEST_CASE("undoing a split brings back a comment re-placed on the right part", "[comments][commands][undo]") {
  Song s;
  CoreFixture& f = s.f;
  const json n = runAs(f, kFelipe, "comment.add", {{"clip", s.groove}, {"at", "4.1"}, {"message", "acorde final mais suave"}})["id"];
  const json split = f.run("clip.split", {{"clip", s.groove}, {"at", 8}});
  const std::string right = str(split["ids"][1]);
  CHECK(split["movedComments"] == json::array({n}));

  // Re-placed on the right part since; comment edits are not history.
  f.run("comment.set", {{"id", n}, {"at", "4.3"}});
  CHECK(stored(f, n).anchor.clip == right);
  CHECK(stored(f, n).anchor.start == 6.0);

  // Undoing the split takes it back to the whole clip at the same time, not orphaned.
  f.run("project.undo");
  CHECK(stored(f, n).anchor.clip == s.groove);
  CHECK(stored(f, n).anchor.start == 14.0);
  CHECK_FALSE(stored(f, n).anchor.end.has_value());
  const json back = f.run("comment.get", {{"id", n}, {"context", false}});
  CHECK_FALSE(back.contains("orphaned"));
  CHECK(back["beats"] == json::array({14.0}));
  CHECK_THAT(str(f.run("project.overview")["text"]), !ContainsSubstring("orphaned comments"));

  // Redo splits again and the comment goes to the right part...
  f.run("project.redo");
  CHECK(stored(f, n).anchor.clip == right);
  CHECK(stored(f, n).anchor.start == 6.0);
  // ...unless it now sits before the cut, where the split leaves comments on the left.
  f.run("project.undo");
  f.run("comment.set", {{"id", n}, {"at", "1.3"}});
  f.run("project.redo");
  CHECK(stored(f, n).anchor.clip == s.groove);
  CHECK(stored(f, n).anchor.start == 2.0);

  // A comment moved to another clip on purpose stays there.
  f.run("project.undo");
  f.run("comment.set", {{"id", n}, {"clip", s.fill}, {"bar", 5}});
  f.run("project.redo");
  CHECK(stored(f, n).anchor.clip == s.fill);
}

TEST_CASE("comments are not undo steps; undo and redo keep them", "[comments][commands][undo]") {
  Song s;
  CoreFixture& f = s.f;
  f.run("track.set", {{"id", s.drums}, {"volumeDb", -6}});
  const std::size_t steps = f.session.undoLabels().size();

  const json id = runAs(f, kFelipe, "comment.add", {{"track", s.drums}, {"bars", "1"}, {"message", "mais alto"}})["id"];
  f.run("comment.reply", {{"id", id}, {"message", "ok"}});
  CHECK(f.session.undoLabels().size() == steps);  // no undo step for comment edits

  f.run("project.undo");  // undoes track.set, not the comment
  CHECK(f.project().requireTrack(s.drums).volumeDb == 0);
  REQUIRE(f.project().comments.size() == 1);
  CHECK(stored(f, id).replies.size() == 1);
  f.run("project.redo");
  CHECK(f.project().requireTrack(s.drums).volumeDb == -6);
  CHECK(f.project().comments.size() == 1);

  // Undoing the creation of its track orphans the comment; redo brings the target back.
  CoreFixture g;
  const std::string t = str(g.run("track.add")["id"]);
  const json n = g.run("comment.add", {{"track", t}, {"message", "x"}})["id"];
  g.run("project.undo");
  CHECK(g.project().comments.size() == 1);
  CHECK(g.run("comment.get", {{"id", n}, {"context", false}})["orphaned"] == true);
  g.run("project.redo");
  CHECK_FALSE(g.run("comment.get", {{"id", n}, {"context", false}}).contains("orphaned"));

  // A comment change notifies listeners with ChangeSet::comments only.
  struct Recorder : Session::Listener {
    std::vector<ChangeSet> changes;
    void projectChanged(const ChangeSet& change, const Project&) override { changes.push_back(change); }
  } recorder;
  f.session.addListener(&recorder);
  f.run("comment.resolve", {{"id", id}, {"resolution", "Volume -6 dB"}});
  f.session.removeListener(&recorder);
  REQUIRE(recorder.changes.size() == 1);
  CHECK(recorder.changes[0].comments);
  CHECK_FALSE(recorder.changes[0].audible());
  CHECK(recorder.changes[0].tracks.empty());
}

TEST_CASE("comment edits make the project dirty and are saved with it", "[comments][commands][files]") {
  TempDir dir;
  CoreFixture f;
  f.run("track.add", {{"name", "Piano"}});
  f.run("project.save", {{"dir", dir.utf8()}});
  CHECK_FALSE(f.session.isDirty());

  const json id = runAs(f, kFelipe, "comment.add", {{"track", "t1"}, {"message", "acordes mais abertos — ação"}})["id"];
  CHECK(f.session.isDirty());
  f.run("project.save");
  CHECK_FALSE(f.session.isDirty());
  f.run("comment.resolve", {{"id", id}, {"resolution", "Abri as vozes"}});
  CHECK(f.session.isDirty());
  f.run("project.save");

  CoreFixture g;
  g.run("project.open", {{"dir", dir.utf8()}});
  CHECK_FALSE(g.session.isDirty());
  REQUIRE(g.project().comments.size() == 1);
  CHECK(g.project().comments[0] == f.project().comments[0]);
  CHECK(g.project().comments[0].text == "acordes mais abertos — ação");
}

TEST_CASE("clip-anchored comments follow the clip", "[comments][commands][clips]") {
  Song s;
  CoreFixture& f = s.f;
  const json early = f.run("comment.add", {{"clip", s.groove}, {"bars", "1"}, {"message", "early"}})["id"];
  const json crossing = f.run("comment.add", {{"clip", s.groove}, {"start", 6}, {"end", 10}, {"message", "crossing"}})["id"];
  const json late = f.run("comment.add", {{"clip", s.groove}, {"bars", "3-4"}, {"message", "late"}})["id"];
  const json whole = f.run("comment.add", {{"clip", s.groove}, {"message", "whole clip"}})["id"];

  // Moving the clip moves the comments; the label follows.
  f.run("clip.set", {{"clip", s.groove}, {"start", 32}});
  CHECK(f.run("comment.get", {{"id", late}, {"context", false}})["beats"] == json::array({40.0, 48.0}));
  CHECK(str(f.run("comment.get", {{"id", late}, {"context", false}})["label"]) == "Bateria (t1) · clip Groove (c2) · bars 11-12");
  f.run("project.undo");

  // To another track: the comment's track follows.
  const std::string bass = str(f.run("track.add", {{"name", "Baixo"}})["id"]);
  f.run("clip.set", {{"clip", s.groove}, {"track", bass}});
  CHECK(stored(f, late).anchor.track == bass);
  f.run("project.undo");
  CHECK(stored(f, late).anchor.track == s.drums);

  // Splitting at beat 8: comments from the cut on move to the right part, rebased.
  const json split = f.run("clip.split", {{"clip", s.groove}, {"at", 8}});
  const std::string right = str(split["ids"][1]);
  CHECK(split["movedComments"] == json::array({late}));
  CHECK(stored(f, late).anchor.clip == right);
  CHECK(stored(f, late).anchor.start == 0.0);
  CHECK(stored(f, late).anchor.end == 8.0);
  CHECK(stored(f, crossing).anchor.clip == s.groove);  // starts before the cut
  CHECK(stored(f, early).anchor.clip == s.groove);
  CHECK(stored(f, whole).anchor.clip == s.groove);
  CHECK(f.run("comment.get", {{"id", late}, {"context", false}})["beats"] == json::array({8.0, 16.0}));
  // Undo puts it back on the left clip; redo moves it again.
  f.run("project.undo");
  CHECK(stored(f, late).anchor.clip == s.groove);
  CHECK(stored(f, late).anchor.start == 8.0);
  f.run("project.redo");
  CHECK(stored(f, late).anchor.clip == right);

  // A duplicate does not copy comments.
  const std::size_t count = f.project().comments.size();
  f.run("clip.duplicate", {{"clip", right}});
  CHECK(f.project().comments.size() == count);

  // Deleting the clip orphans its comments: kept, flagged, last label kept.
  const std::string label = stored(f, late).label;
  f.run("clip.remove", {{"clip", right}});
  CHECK(stored(f, late).label == label);
  const json row = f.run("comment.list", {{"orphaned", true}})["comments"];
  REQUIRE(row.size() == 1);
  CHECK(row[0]["id"] == late);
  CHECK(row[0]["orphaned"] == true);
  CHECK_FALSE(row[0].contains("beats"));
  CHECK_THAT(str(f.run("project.overview")["text"]), ContainsSubstring("orphaned comments"));
  // Removing the track orphans the rest.
  f.run("track.remove", {{"id", s.drums}});
  CHECK(f.run("comment.list", {{"orphaned", true}})["comments"].size() == 4);
}

TEST_CASE("comment.list filters and sorts by position", "[comments][commands]") {
  Song s;
  CoreFixture& f = s.f;
  const std::string bass = str(f.run("track.add", {{"name", "Baixo"}})["id"]);
  const json a = runAs(f, kFelipe, "comment.add", {{"track", bass}, {"bars", "5-6"}, {"message", "baixo no fill"}})["id"];
  const json b = runAs(f, kFelipe, "comment.add", {{"track", s.drums}, {"bars", "5"}, {"message", "fill"}, {"tags", {"timing"}}})["id"];
  const json c = runAs(f, kClaude, "comment.add", {{"message", "Qual andamento?"}, {"tags", {"question"}}})["id"];
  const json d = runAs(f, kFelipe, "comment.add", {{"clip", s.groove}, {"bars", "2"}, {"message", std::string(300, 'x')}})["id"];
  runAs(f, kClaude, "comment.resolve", {{"id", d}, {"resolution", "feito"}});

  const auto ids = [&](const json& params) {
    const json listed = f.run("comment.list", params);
    std::vector<json> out;
    for (const auto& row : listed["comments"]) out.push_back(row["id"]);
    return out;
  };
  // Open by default; no-time first, then by start, then track order.
  CHECK(ids(json::object()) == std::vector<json>{c, b, a});
  CHECK(ids({{"status", "all"}}) == std::vector<json>{c, d, b, a});
  CHECK(ids({{"status", "done"}}) == std::vector<json>{d});
  CHECK(ids({{"assignee", "agent"}}) == std::vector<json>{b, a});
  CHECK(ids({{"assignee", "human"}}) == std::vector<json>{c});
  CHECK(ids({{"track", bass}}) == std::vector<json>{a});
  CHECK(ids({{"bars", "6"}}) == std::vector<json>{c, a});  // no-time comments always match
  CHECK(ids({{"at", "5.4"}}) == std::vector<json>{c, b, a});
  CHECK(ids({{"at", "6"}}) == std::vector<json>{c, a});  // the start of bar 6 is past b's end
  CHECK(ids({{"tag", "Timing"}}) == std::vector<json>{b});
  CHECK(ids({{"author", "felipe"}}) == std::vector<json>{b, a});
  CHECK(ids({{"clip", s.groove}, {"status", "all"}}) == std::vector<json>{d});

  const json limited = f.run("comment.list", {{"limit", 2}});
  CHECK(limited["comments"].size() == 2);
  CHECK(limited["more"] == 1);

  const json row = f.run("comment.list", {{"status", "done"}})["comments"][0];
  CHECK(row["where"] == "Bateria (t1) · clip Groove (c2) · bar 2");
  CHECK(row["beats"] == json::array({4.0, 8.0}));
  CHECK(row["author"] == "Felipe");
  CHECK(row["authorKind"] == "human");  // who asked, without a comment.get
  CHECK(row["status"] == "done");
  CHECK(row["replies"] == 0);
  CHECK(str(row["text"]).size() == 160 + std::string("…").size());
}

TEST_CASE("comment.get gives the thread and the music at the anchor", "[comments][commands]") {
  CoreFixture f;
  f.run("timesig.set", {{"num", 3}, {"den", 4}, {"bar", 3}});  // bars 1-2 in 4/4, then 3/4
  f.run("marker.add", {{"beat", 8}, {"name", "Refrão"}});
  const std::string piano = str(f.run("track.add", {{"name", "Piano"}})["id"]);
  const std::string clip = str(f.run("clip.add", {{"track", piano}, {"start", 4}, {"length", 12}, {"name", "Acordes"},
                                                  {"notes", "C4:w E4:q G4 A4 B4 C5:h. D5"}})["id"]);
  // Bar 3 = beats 8-11 = clip beats 4-7: E4 G4 A4 (indices 1-3).
  const json id = runAs(f, kFelipe, "comment.add", {{"track", piano}, {"bars", "3"}, {"message", "inverter os acordes"}})["id"];
  f.run("comment.reply", {{"id", id}, {"message", "Qual inversão?"}});
  runAs(f, kFelipe, "comment.reply", {{"id", id}, {"message", "A primeira"}});

  const json got = f.run("comment.get", {{"id", id}});
  CHECK(got["text"] == "inverter os acordes");
  CHECK(got["author"] == "Felipe");
  REQUIRE(got["replies"].size() == 2);
  CHECK(got["replies"][0]["author"] == "agent");
  CHECK(got["replies"][1]["authorKind"] == "human");
  CHECK(got["beats"] == json::array({8.0, 11.0}));

  const json& context = got["context"];
  CHECK(context["tempo"]["timeSig"] == "3/4");
  CHECK(context["tempo"]["bpm"] == 120.0);
  CHECK(context["window"] == json::array({8.0, 11.0}));
  CHECK(context["track"]["name"] == "Piano");
  REQUIRE(context["markers"].size() == 1);
  CHECK(context["markers"][0]["name"] == "Refrão");
  REQUIRE(context["midi"].size() == 1);
  const json& midi = context["midi"][0];
  CHECK(midi["clip"] == clip);
  CHECK(midi["at"] == 4.0);
  CHECK(midi["indices"] == json::array({1, 2, 3}));
  CHECK(midi["noteCount"] == 3);
  const std::string notation = str(midi["notes"]);
  CHECK_THAT(notation, ContainsSubstring("E4"));
  CHECK_THAT(notation, ContainsSubstring("A4"));
  CHECK_THAT(notation, !ContainsSubstring("C4"));
  CHECK_THAT(notation, !ContainsSubstring("B4"));

  // Rewriting the passage: remove those notes, merge the notation back at 'at': same clip.
  const std::vector<Note> before = f.project().requireClip(clip).clip->notes;
  f.run("note.remove", {{"clip", clip}, {"indices", midi["indices"]}});
  CHECK(f.project().requireClip(clip).clip->notes.size() == 4);
  f.run("clip.write", {{"clip", clip}, {"notes", notation}, {"mode", "merge"}, {"at", midi["at"]}});
  std::vector<Note> after = f.project().requireClip(clip).clip->notes;
  std::sort(after.begin(), after.end(), [](const Note& a, const Note& b) { return a.start < b.start; });
  CHECK(after == before);

  // A point comment shows its bar; context can be left out.
  const json point = f.run("comment.add", {{"track", piano}, {"at", "3.2"}, {"pitchLow", 67}, {"message", "só o G"}})["id"];
  const json pointContext = f.run("comment.get", {{"id", point}})["context"];
  CHECK(pointContext["window"] == json::array({8.0, 11.0}));
  CHECK(pointContext["midi"][0]["indices"] == json::array({2}));  // only the pitch asked about
  CHECK_FALSE(f.run("comment.get", {{"id", point}, {"context", false}}).contains("context"));
  CHECK(expectError([&] { f.run("comment.get", {{"id", "n999"}}); }).code == errc::notFound);
}

TEST_CASE("resolve, reopen, set and remove", "[comments][commands]") {
  Song s;
  CoreFixture& f = s.f;
  const json id = runAs(f, kFelipe, "comment.add", {{"track", s.drums}, {"bars", "5-6"}, {"message", "fill"}})["id"];

  CHECK(expectError([&] { f.run("comment.resolve", {{"id", id}}); }).code == errc::invalid);  // resolution required
  CHECK(runAs(f, kClaude, "comment.resolve", {{"id", id}, {"resolution", "Tons em semicolcheias"}}) ==
        json{{"id", id}, {"status", "done"}});
  CHECK(stored(f, id).resolvedBy == "claude-code");
  const CommandError again = expectError([&] { f.run("comment.resolve", {{"id", id}, {"resolution", "x"}}); });
  CHECK(again.code == errc::state);
  CHECK_THAT(again.hint, ContainsSubstring("comment.reopen"));

  CHECK(runAs(f, kFelipe, "comment.reopen", {{"id", id}, {"message", "Ainda tímido no 6.3"}})["replies"] == 2);
  const Comment& reopened = stored(f, id);
  CHECK(reopened.isOpen());
  CHECK(reopened.resolution.empty());
  CHECK(reopened.replies[0].text == "Done: Tons em semicolcheias");
  CHECK(reopened.replies[0].author == "claude-code");
  CHECK(reopened.replies[0].authorKind == "agent");
  CHECK(reopened.replies[1].author == "Felipe");
  CHECK(expectError([&] { f.run("comment.reopen", {{"id", id}}); }).code == errc::state);
  f.run("comment.resolve", {{"id", id}, {"resolution", "Não cabe no arranjo"}, {"status", "wontdo"}});
  CHECK(stored(f, id).status == "wontdo");
  f.run("comment.reopen", {{"id", id}});

  // set: only what is passed changes.
  CHECK(f.run("comment.set", {{"id", id}, {"bars", "7-8"}})["changed"] == json::array({"anchor"}));
  CHECK(f.run("comment.get", {{"id", id}, {"context", false}})["beats"] == json::array({24.0, 32.0}));
  CHECK(f.run("comment.set", {{"id", id}, {"message", "novo texto"}, {"assignee", "human"}})["changed"] ==
        json::array({"text", "assignee"}));
  CHECK(stored(f, id).text == "novo texto");
  // Attaching to a clip keeps the time (now clip-relative), which must be inside the clip:
  // bars 7-8 are not in the Fill (bars 5-6).
  const CommandError outside = expectError([&] { f.run("comment.set", {{"id", id}, {"clip", s.fill}}); });
  CHECK(outside.code == errc::invalid);
  CHECK_THAT(outside.hint, ContainsSubstring("--bars 5"));
  CHECK(stored(f, id).anchor.clip.empty());
  f.run("comment.set", {{"id", id}, {"bar", 6}});
  f.run("comment.set", {{"id", id}, {"clip", s.fill}});
  CHECK(stored(f, id).anchor.start == 4.0);
  CHECK(f.run("comment.get", {{"id", id}, {"context", false}})["beats"] == json::array({20.0, 24.0}));
  // Clearing the clip makes it absolute again.
  f.run("comment.set", {{"id", id}, {"clear", {"clip"}}});
  CHECK(stored(f, id).anchor.start == 20.0);
  CHECK(stored(f, id).anchor.track == s.drums);
  f.run("comment.set", {{"id", id}, {"clear", {"range", "track"}}});
  CHECK(stored(f, id).label == "project");
  CHECK(expectError([&] { f.run("comment.set", {{"id", id}}); }).code == errc::invalid);

  CHECK(f.run("comment.remove", {{"id", id}}) == json{{"removed", id}});
  CHECK(f.project().comments.empty());
  CHECK(expectError([&] { f.run("comment.remove", {{"id", id}}); }).code == errc::notFound);
}

TEST_CASE("an atomic batch that fails takes its comment changes back", "[comments][commands][batch]") {
  Song s;
  CoreFixture& f = s.f;
  const std::uint64_t revision = f.session.commentFeed().revision();
  expectError([&] {
    f.run("batch", {{"commands", json::array({{{"cmd", "comment.add"}, {"params", {{"message", "x"}}}},
                                              {{"cmd", "track.remove"}, {"params", {{"id", "t99"}}}}})}});
  });
  CHECK(f.project().comments.empty());
  CHECK(f.session.commentFeed().revision() == revision);  // nothing was announced

  // A batch that works: one undo step for the edits, the comment outside undo.
  f.run("batch", {{"commands", json::array({{{"cmd", "track.set"}, {"params", {{"id", s.drums}, {"mute", true}}}},
                                            {{"cmd", "comment.add"}, {"params", {{"track", s.drums}, {"message", "mutei"}}}}})}});
  CHECK(f.project().comments.size() == 1);
  CHECK(f.session.commentFeed().revision() == revision + 1);
  f.run("project.undo");
  CHECK_FALSE(f.project().requireTrack(s.drums).mute);
  CHECK(f.project().comments.size() == 1);
}

TEST_CASE("open comments show in project.overview, clip.get and clip.show", "[comments][commands]") {
  Song s;
  CoreFixture& f = s.f;
  runAs(f, kFelipe, "comment.add", {{"track", s.drums}, {"bars", "5-6"}, {"message", "fill mais agressivo"}});
  const json q = runAs(f, kClaude, "comment.add", {{"message", "Qual andamento?"}, {"tags", {"question"}}})["id"];
  f.run("comment.reply", {{"id", q}, {"message", "130?"}});
  const json done = runAs(f, kFelipe, "comment.add", {{"clip", s.groove}, {"message", "ok"}})["id"];
  f.run("comment.resolve", {{"id", done}, {"resolution", "feito"}});

  const std::string overview = str(f.run("project.overview")["text"]);
  CHECK_THAT(overview, ContainsSubstring("comments: 2 open (1 for agent, 1 for human), 1 resolved\n"));
  CHECK_THAT(overview, ContainsSubstring("  ! n5 project → human: Qual andamento? (agent:claude-code, 1 reply, #question)\n"));
  CHECK_THAT(overview, ContainsSubstring("  ! n4 bars 5-6 → agent: fill mais agressivo (human:Felipe)\n"));
  // The track's comment sits right under the track line, before its clips.
  CHECK(overview.find("! n4") > overview.find("t1 \"Bateria\""));
  CHECK(overview.find("! n4") < overview.find("c2 midi"));
  CHECK_THAT(overview, !ContainsSubstring("! n6"));  // resolved

  // clip.get / clip.show list the open comments at a time inside the clip.
  const json fillClip = f.run("clip.get", {{"clip", s.fill}});
  REQUIRE(fillClip["comments"].size() == 1);  // the untimed project-wide question is not about this clip
  CHECK(fillClip["comments"][0]["id"] == "n4");
  CHECK(fillClip["comments"][0]["where"] == "bars 5-6");
  CHECK(fillClip["comments"][0]["assignee"] == "agent");
  CHECK_FALSE(f.run("clip.get", {{"clip", s.groove}}).contains("comments"));  // its comment is resolved
  CHECK_THAT(str(f.run("clip.show", {{"clip", s.fill}})["text"]),
             ContainsSubstring("! n4 bars 5-6 → agent: fill mais agressivo (human:Felipe)"));
  CHECK_THAT(str(f.run("clip.show", {{"clip", s.fill}, {"format", "notation"}})["text"]), ContainsSubstring("! n4"));

  // project.history says who made each step.
  runAs(f, kFelipe, "track.set", {{"id", s.drums}, {"mute", true}});
  CHECK(f.run("project.history", {{"limit", 1}})["undo"] == json::array({json{{"label", "track.set"}, {"by", "Felipe"}}}));
  CHECK(f.run("project.info")["comments"] == json{{"open", 2}, {"total", 3}});
}

TEST_CASE("answering someone else's question hands it back instead of closing it", "[comments][commands]") {
  Song s;
  CoreFixture& f = s.f;
  const json question = runAs(f, kClaude, "comment.add",
                              {{"track", s.drums}, {"bars", "5-6"}, {"message", "Kit acústico ou eletrônico?"}, {"tags", {"question"}}})["id"];
  CHECK(stored(f, question).assignee == "human");

  // The human answers by resolving: the answer goes back to the agent that asked.
  const json answered = runAs(f, kFelipe, "comment.resolve", {{"id", question}, {"resolution", "Acústico, com escovinha"}});
  CHECK(answered == json{{"id", question}, {"status", "open"}, {"answered", true}, {"assignee", "agent"}});
  const Comment& open = stored(f, question);
  CHECK(open.isOpen());
  CHECK(open.tags == std::vector<std::string>{"answered"});
  REQUIRE(open.replies.size() == 1);
  CHECK(open.replies[0].text == "Acústico, com escovinha");
  CHECK(open.replies[0].author == "Felipe");
  CHECK(open.replies[0].authorKind == "human");

  // The asker sees it in its queue with the answer, and in the overview.
  json mine = json::array();
  const json queue = f.run("comment.list", {{"assignee", "agent"}});
  for (const auto& row : queue["comments"])
    if (row["id"] == question) mine.push_back(row);
  REQUIRE(mine.size() == 1);
  CHECK(mine[0]["answer"] == "Acústico, com escovinha");
  CHECK_THAT(str(f.run("project.overview")["text"]), ContainsSubstring("answer (Felipe): Acústico, com escovinha"));

  // The asker closes it once it has acted on the answer.
  CHECK(runAs(f, kClaude, "comment.resolve", {{"id", question}, {"resolution", "Troquei o kit"}}) ==
        json{{"id", question}, {"status", "done"}});
  CHECK(stored(f, question).status == "done");

  // close=true closes at once; so does wontdo, and a comment that was no question.
  const json other = runAs(f, kClaude, "comment.add", {{"message", "Posso dobrar o baixo?"}, {"tags", {"question"}}})["id"];
  CHECK(runAs(f, kFelipe, "comment.resolve", {{"id", other}, {"resolution", "Não"}, {"close", true}})["status"] == "done");
  const json third = runAs(f, kClaude, "comment.add", {{"message", "Mais reverb?"}, {"tags", {"question"}}})["id"];
  CHECK(runAs(f, kFelipe, "comment.resolve", {{"id", third}, {"resolution", "Não"}, {"status", "wontdo"}})["status"] == "wontdo");
  const json request = runAs(f, kFelipe, "comment.add", {{"message", "baixo mais alto"}})["id"];
  CHECK(runAs(f, kClaude, "comment.resolve", {{"id", request}, {"resolution", "+3 dB"}})["status"] == "done");
}

TEST_CASE("comment.get widens the window to places the text names, and counts notes outside the band", "[comments][commands]") {
  Song s;  // Groove bars 1-4, Fill bars 5-6
  CoreFixture& f = s.f;
  f.run("clip.add", {{"track", s.drums}, {"start", 60}, {"length", 4}, {"notes", "C2:q*4"}});  // bar 16

  // About bar 3, but naming the fill at 5.1 (close: shown) and bar 16 (far: listed).
  // "1.2 kHz" is a frequency, not bar 1 beat 2.
  const json id = runAs(f, kFelipe, "comment.add",
                        {{"track", s.drums}, {"bars", "3"},
                         {"message", "a virada no 5.1 está fraca, corta 1.2 kHz; o compasso 16 está bom"}})["id"];
  const json context = f.run("comment.get", {{"id", id}})["context"];
  CHECK(context["window"] == json::array({8.0, 20.0}));
  CHECK(context["windowWidenedFor"] == json::array({"bar 5.1"}));
  CHECK(context["mentionedElsewhere"] == json::array({"bar 16"}));
  REQUIRE(context["midi"].size() == 2);  // the Groove's bar 3-4 and the Fill's bar 5
  CHECK(context["midi"][0]["clip"] == s.groove);
  CHECK(context["midi"][1]["clip"] == s.fill);

  // A pitch band hides the other notes of the window, and says so.
  const json band = runAs(f, kFelipe, "comment.add",
                          {{"clip", s.groove}, {"bars", "1"}, {"pitchLow", 40}, {"pitchHigh", 50}, {"message", "tons"}})["id"];
  const json midi = f.run("comment.get", {{"id", band}})["context"]["midi"][0];
  CHECK(midi["noteCount"] == 0);
  CHECK(midi["outsideBand"] == 4);
  CHECK_THAT(str(midi["outsideBandHint"]), ContainsSubstring("clip.get --clip " + s.groove + " --from 0 --to 4"));
}
