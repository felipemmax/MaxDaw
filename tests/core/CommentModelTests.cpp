// Comments in the model: JSON round trip, validation, positions in bars and the
// labels people read. The commands are covered in CommentCommandTests.cpp.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "TestSupport.h"
#include "core/model/Comments.h"
#include "core/model/ProjectJson.h"
#include "core/model/Validation.h"

using namespace maxdaw;
using namespace maxdaw::test;
using Catch::Matchers::ContainsSubstring;

namespace {

Comment makeComment(Project& p, CommentAnchor anchor, std::string text) {
  Comment c;
  c.id = p.allocId(idPrefix::comment);
  c.anchor = std::move(anchor);
  c.text = std::move(text);
  c.author = "Felipe";
  c.authorKind = "human";
  c.createdAt = c.updatedAt = "2026-12-20T18:04:05Z";
  return c;
}

// makeRichProject plus one comment of every anchor shape.
Project projectWithComments() {
  Project p = makeRichProject();
  const std::string piano = p.tracks[1].id;
  const std::string verse = p.tracks[1].clips[0].id;
  const std::string synth = p.tracks[1].instrument->id;

  p.comments.push_back(makeComment(p, {}, "A música inteira está lenta demais"));
  p.comments.push_back(makeComment(p, {piano, "", "", "", 16.0, 22.0, std::nullopt, std::nullopt}, "fill mais agressivo"));
  p.comments.push_back(makeComment(p, {piano, verse, "", "", 2.0, std::nullopt, 60, 64}, "voicing embolado"));
  p.comments.push_back(makeComment(p, {piano, "", synth, "cutoff", std::nullopt, std::nullopt, std::nullopt, std::nullopt},
                                   "filtro muito aberto"));
  p.comments.push_back(makeComment(p, {"master", "", "", "", 0.0, 4.0, std::nullopt, std::nullopt}, "limiter bombeando"));

  Comment& done = p.comments[1];
  done.status = "done";
  done.assignee = "agent";
  done.resolution = "Fill reescrito com tons em semicolcheias";
  done.resolvedBy = "claude-code";
  done.tags = {"arrangement", "ação"};
  done.replies.push_back({"claude-code", "agent", "2026-12-20T18:10:00Z", "Até o compasso 7?", json{{"future", 1}}});
  done.extra = json{{"color", "#ff0000"}};
  comments::sync(p);
  return p;
}

}  // namespace

TEST_CASE("comments survive the JSON round trip with every anchor shape and UTF-8", "[comments][model]") {
  const Project p = projectWithComments();
  REQUIRE(validateProject(p).empty());

  const std::string text = serializeProject(p);
  CHECK_THAT(text, ContainsSubstring("\"comments\""));
  CHECK_THAT(text, ContainsSubstring("fill mais agressivo"));
  CHECK_THAT(text, ContainsSubstring("ação"));
  const Project back = parseProject(text);
  CHECK(back.comments == p.comments);
  CHECK(back == p);
  CHECK(serializeProject(back) == text);

  // Only the anchor fields that are set are written.
  const ordered_json anchor = commentAnchorToJson(p.comments[2].anchor);
  CHECK(anchor.size() == 5);  // track, clip, start, pitchLow, pitchHigh
  CHECK(anchor.contains("clip"));
  CHECK_FALSE(anchor.contains("end"));
  CHECK(commentAnchorToJson(CommentAnchor{}).empty());

  // A project without comments has no "comments" key: old files stay byte-identical.
  CHECK_THAT(serializeProject(makeRichProject()), !ContainsSubstring("\"comments\""));
}

TEST_CASE("comment ids continue the project's id counter", "[comments][model]") {
  Project p = projectWithComments();
  const std::string text = serializeProject(p);
  Project back = parseProject(text);
  back.nextId = 1;  // a hand-edited file with a stale counter
  const Project reread = parseProject(serializeProject(back));
  const long long highest = comments::idNumber(p.comments.back().id);
  CHECK(reread.nextId > highest);
}

TEST_CASE("validation rejects malformed comments", "[comments][model]") {
  const auto problems = [](const std::function<void(Comment&)>& breakIt) {
    Project p = projectWithComments();
    breakIt(p.comments[1]);
    return validateProject(p);
  };
  CHECK_FALSE(problems([](Comment& c) { c.status = "closed"; }).empty());
  CHECK_FALSE(problems([](Comment& c) { c.assignee = "bob"; }).empty());
  CHECK_FALSE(problems([](Comment& c) { c.authorKind = "robot"; }).empty());
  CHECK_FALSE(problems([](Comment& c) { c.anchor.end = c.anchor.start; }).empty());
  CHECK_FALSE(problems([](Comment& c) { c.anchor.start.reset(); }).empty());  // end without start
  CHECK_FALSE(problems([](Comment& c) { c.anchor.start = -1.0; }).empty());
  CHECK_FALSE(problems([](Comment& c) { c.anchor.param = "cutoff"; }).empty());  // param without slot
  CHECK_FALSE(problems([](Comment& c) { c.anchor.pitchLow = 70, c.anchor.pitchHigh = 60; }).empty());
  CHECK_FALSE(problems([](Comment& c) { c.anchor.pitchLow = 128, c.anchor.pitchHigh = 128; }).empty());
  CHECK_FALSE(problems([](Comment& c) { c.id = "c99"; }).empty());
  // A target that no longer exists is not an error: the comment is orphaned.
  CHECK(problems([](Comment& c) { c.anchor.track = "t999"; }).empty());
}

TEST_CASE("bars and bar.beat positions follow the time-signature map", "[comments][model]") {
  Project p;
  p.timeSig = {{0, 4, 4}, {16, 3, 4}};  // bars 1-4 in 4/4, then 3/4 from beat 16 (bar 5)

  CHECK(comments::parseBars(p, "1") == std::pair<double, double>{0, 4});
  CHECK(comments::parseBars(p, "2-3") == std::pair<double, double>{4, 12});
  CHECK(comments::parseBars(p, "5") == std::pair<double, double>{16, 19});
  CHECK(comments::parseBars(p, "4-6") == std::pair<double, double>{12, 22});
  CHECK(comments::parseBars(p, " 5 - 6 ") == std::pair<double, double>{16, 22});
  CHECK(comments::barRange(p, 6) == std::pair<double, double>{19, 22});

  CHECK(comments::parseAt(p, "1") == 0);
  CHECK(comments::parseAt(p, "2.3") == 6);
  CHECK(comments::parseAt(p, "5.3") == 18);
  CHECK(comments::parseAt(p, "5.2.50") == 17.5);
  CHECK(comments::parseAt(p, "5.2.5") == 17.5);

  for (const char* bad : {"0", "x", "6-5", "1-", "-3"})
    CHECK(expectError([&] { comments::parseBars(p, bad); }).code == errc::invalid);
  for (const char* bad : {"5.4", "1.5", "1.0", "a.b", "1.2.3.4", "1.2.100"})
    CHECK(expectError([&] { comments::parseAt(p, bad); }).code == errc::invalid);
  CHECK_THAT(std::string(expectError([&] { comments::parseAt(p, "5.4"); }).what()), ContainsSubstring("3 beats (3/4)"));

  CHECK(comments::positionText(p, 16, 22.0) == "bars 5-6");
  CHECK(comments::positionText(p, 16, 19.0) == "bar 5");
  CHECK(comments::positionText(p, 16, std::nullopt) == "bar 5.1");  // a point, not all of bar 5
  CHECK(comments::positionText(p, 19, 22.0) == "bar 6");
  CHECK(comments::positionText(p, 19, std::nullopt) == "bar 6.1");
  CHECK(comments::positionText(p, 18, std::nullopt) == "bar 5.3");
  CHECK(comments::positionText(p, 17.5, std::nullopt) == "bar 5.2.50");
  CHECK(comments::positionText(p, 1, 9.0) == "bars 1.2-3.2");
  CHECK(comments::barBeatText(p, 22) == "7.1");
}

TEST_CASE("labels say where a comment points in words", "[comments][model]") {
  Project p = projectWithComments();
  // makeRichProject: Piano is t4 with instrument p5 "builtin:synth" and clip c8 "Verse";
  // 4/4 up to beat 16, then 3/4 (bar 5 = beats 16-19, bar 6 = 19-22).
  CHECK(p.comments[0].label == "project");
  CHECK(p.comments[1].label == "Piano (t4) · bars 5-6");
  CHECK(p.comments[2].label == "Piano (t4) · clip Verse (c8) · bar 1.3 · notes C4-E4");
  CHECK(p.comments[3].label == "Piano (t4) · synth \"Warm Pad\" (p5) · param cutoff");
  CHECK(p.comments[4].label == "Master · bar 1");

  CHECK(comments::localLabel(p, p.comments[1]) == "bars 5-6");
  CHECK(comments::localLabel(p, p.comments[2]) == "clip Verse (c8) · bar 1.3 · notes C4-E4");
  Comment wholeTrack = p.comments[1];
  wholeTrack.anchor.start.reset();
  wholeTrack.anchor.end.reset();
  CHECK(comments::localLabel(p, wholeTrack) == "whole track");

  // Positions are absolute: a clip-relative point moves with the clip.
  p.tracks[1].clips[0].start = 4;
  comments::sync(p);
  CHECK(comments::extent(p, p.comments[2]) == std::pair<double, double>{6, 6});
  CHECK(p.comments[2].label == "Piano (t4) · clip Verse (c8) · bar 2.3 · notes C4-E4");

  // Deleting the target orphans the comment; it keeps its last label.
  const std::string lastLabel = p.comments[2].label;
  p.tracks[1].clips.erase(p.tracks[1].clips.begin());
  CHECK_FALSE(comments::sync(p));
  CHECK(comments::isOrphaned(p, p.comments[2]));
  CHECK(p.comments[2].label == lastLabel);
  CHECK_FALSE(comments::isOrphaned(p, p.comments[1]));
}

TEST_CASE("comment overlap and listing order", "[comments][model]") {
  Project p = projectWithComments();
  const auto& c = p.comments;
  CHECK(comments::overlaps(p, c[0], 100, 104));  // no time: overlaps everything
  CHECK(comments::overlaps(p, c[1], 20, 30));
  CHECK_FALSE(comments::overlaps(p, c[1], 22, 30));  // end is exclusive
  CHECK(comments::overlaps(p, c[2], 2, 3));          // a point at `from`
  CHECK_FALSE(comments::overlaps(p, c[2], 0, 2));
  CHECK(comments::covers(p, c[1], 16));  // start of a range
  CHECK(comments::covers(p, c[1], 21.5));
  CHECK_FALSE(comments::covers(p, c[1], 22));
  CHECK(comments::covers(p, c[2], 2));
  CHECK_FALSE(comments::covers(p, c[2], 2.5));
  CHECK(comments::covers(p, c[0], 1000));

  const auto order = comments::sorted(p);
  REQUIRE(order.size() == 5);
  // No time first (project, then the slot comment on t2), then by start; ties by track order.
  CHECK(order[0]->id == c[0].id);
  CHECK(order[1]->id == c[3].id);
  CHECK(order[2]->id == c[4].id);  // master @0
  CHECK(order[3]->id == c[2].id);  // @2
  CHECK(order[4]->id == c[1].id);  // @16
}

TEST_CASE("truncate cuts on code points and flattens newlines", "[comments][model]") {
  CHECK(comments::truncate("curto", 10) == "curto");
  CHECK(comments::truncate("ação rápida", 4) == "ação…");
  CHECK(comments::truncate("ab cd", 3) == "ab…");
  CHECK(comments::truncate("linha 1\nlinha 2", 40) == "linha 1 linha 2");
  CHECK(comments::truncate("🎸🎸🎸", 2) == "🎸🎸…");
}
