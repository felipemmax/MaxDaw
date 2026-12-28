#include <stdexcept>

#include <catch2/matchers/catch_matchers_string.hpp>

#include "TestSupport.h"
#include "core/commands/ArgParser.h"
#include "core/commands/Schema.h"

using namespace maxdaw;
using namespace maxdaw::test;
using Catch::Matchers::ContainsSubstring;

namespace {

// A registry with one command of every param kind, echoing what it received.
struct SchemaFixture {
  Session session;
  CommandRegistry registry;
  CommandContext context{session, registry};

  SchemaFixture() {
    CommandSpec spec;
    spec.name = "test.echo";
    spec.summary = "Echo the validated params";
    spec.params = schema::object({
        schema::str("id", "An id").required(),
        schema::num("gainDb", "A number").min(-60).max(12),
        schema::integer("count", "An integer").min(0).def(4),
        schema::boolean("loud", "A flag").def(false),
        schema::str("mode", "An enum").oneOf({"replace", "merge", "append"}).def("replace"),
        schema::array("pitches", "Integers").items({{"type", "integer"}, {"minimum", 0}, {"maximum", 127}}),
        schema::object("options", "Nested").properties(schema::object({schema::num("swing", "0..1").min(0).max(1)})),
        schema::object("free", "Anything"),
        schema::num("ratio", "Strictly positive").moreThan(0),
        schema::str("label", "Not empty").nonEmpty(),
    });
    registry.add(std::move(spec), [](CommandContext&, const json& params) { return params; });
  }

  json run(const json& params) { return registry.run(context, "test.echo", params); }
  CommandError fail(const json& params) {
    return expectError([&] { run(params); });
  }
};

}  // namespace

TEST_CASE("schema validation fills defaults and normalises", "[registry][schema]") {
  SchemaFixture f;
  const json result = f.run({{"id", "t1"}});
  CHECK(result == json{{"id", "t1"}, {"count", 4}, {"loud", false}, {"mode", "replace"}});

  const json full = f.run({{"id", "t1"}, {"gainDb", -6}, {"count", 3.0}, {"loud", true}, {"mode", "merge"},
                           {"pitches", {60, 64.0, 67}}, {"options", {{"swing", 0.5}}}, {"free", {{"x", {1, 2}}}},
                           {"ratio", 0.1}, {"label", "a"}});
  CHECK(full["count"].is_number_integer());  // 3.0 became 3
  CHECK(full["count"] == 3);
  CHECK(full["pitches"][1].is_number_integer());
  CHECK(full["free"]["x"] == json::array({1, 2}));
  CHECK(full["options"]["swing"] == 0.5);

  // null params means "no params"; an explicit null value means "not given".
  CHECK(expectError([&] { f.registry.run(f.context, "test.echo", nullptr); }).code == errc::invalid);
  CHECK(f.run({{"id", "x"}, {"gainDb", nullptr}}).contains("gainDb") == false);
}

TEST_CASE("schema validation rejects bad params with a precise message", "[registry][schema]") {
  SchemaFixture f;

  auto error = f.fail(json::object());
  CHECK(error.code == errc::invalid);
  CHECK_THAT(error.what(), ContainsSubstring("test.echo: missing required param 'id'"));
  CHECK_THAT(error.hint, ContainsSubstring("id* (string)"));
  CHECK_THAT(error.hint, ContainsSubstring("help test.echo"));

  CHECK_THAT(f.fail({{"id", 5}}).what(), ContainsSubstring("param 'id' must be string, got integer 5"));
  CHECK_THAT(f.fail({{"id", "a"}, {"gainDb", "loud"}}).what(), ContainsSubstring("param 'gainDb' must be number, got string"));
  CHECK_THAT(f.fail({{"id", "a"}, {"count", 2.5}}).what(), ContainsSubstring("param 'count' must be integer"));
  CHECK_THAT(f.fail({{"id", "a"}, {"loud", "yes"}}).what(), ContainsSubstring("param 'loud' must be boolean"));
  CHECK_THAT(f.fail({{"id", "a"}, {"pitches", 60}}).what(), ContainsSubstring("param 'pitches' must be array"));
  CHECK_THAT(f.fail({{"id", "a"}, {"options", 1}}).what(), ContainsSubstring("param 'options' must be object"));

  CHECK_THAT(f.fail({{"id", "a"}, {"gainDb", 13}}).what(), ContainsSubstring("param 'gainDb' must be <= 12, got 13"));
  CHECK_THAT(f.fail({{"id", "a"}, {"gainDb", -61}}).what(), ContainsSubstring("must be >= -60"));
  CHECK_THAT(f.fail({{"id", "a"}, {"ratio", 0}}).what(), ContainsSubstring("param 'ratio' must be > 0"));
  CHECK_THAT(f.fail({{"id", "a"}, {"label", ""}}).what(), ContainsSubstring("param 'label' must not be empty"));
  CHECK_THAT(f.fail({{"id", "a"}, {"pitches", {60, 128}}}).what(), ContainsSubstring("param 'pitches[1]' must be <= 127"));
  CHECK_THAT(f.fail({{"id", "a"}, {"options", {{"swing", 2}}}}).what(), ContainsSubstring("param 'options.swing' must be <= 1"));
  // An integer without a declared maximum must fit in 32 bits: a handler's get<int>()
  // would otherwise wrap 4294967297 into 1.
  CHECK_THAT(f.fail({{"id", "a"}, {"count", 4294967297LL}}).what(), ContainsSubstring("param 'count' must be <= 2147483647"));
  CHECK_THAT(f.fail({{"id", "a"}, {"count", 4294967297.0}}).what(), ContainsSubstring("must be <= 2147483647"));
  CHECK(f.run({{"id", "a"}, {"count", 2147483647}})["count"] == 2147483647);

  error = f.fail({{"id", "a"}, {"mode", "merg"}});
  CHECK_THAT(error.what(), ContainsSubstring("must be one of: replace, merge, append"));
  CHECK_THAT(error.hint, ContainsSubstring("Did you mean 'merge'?"));

  CHECK(expectError([&] { f.registry.run(f.context, "test.echo", json::array()); }).code == errc::invalid);
}

TEST_CASE("unknown params are rejected with a did-you-mean hint", "[registry][schema]") {
  SchemaFixture f;
  auto error = f.fail({{"id", "a"}, {"gainDB", 1}});
  CHECK(error.code == errc::invalid);
  CHECK_THAT(error.what(), ContainsSubstring("unknown param 'gainDB'"));
  CHECK_THAT(error.hint, ContainsSubstring("Did you mean 'gainDb'?"));
  CHECK_THAT(error.hint, ContainsSubstring("Valid params: id* (string)"));

  error = f.fail({{"id", "a"}, {"options", {{"swng", 0.5}}}});
  CHECK_THAT(error.what(), ContainsSubstring("unknown param 'options.swng'"));
  CHECK_THAT(error.hint, ContainsSubstring("Did you mean 'swing'?"));

  error = f.fail({{"id", "a"}, {"zzzzzz", 1}});
  CHECK_THAT(error.hint, !ContainsSubstring("Did you mean"));
}

TEST_CASE("registry rejects malformed specs at registration", "[registry]") {
  CommandRegistry registry;
  const auto handler = [](CommandContext&, const json&) { return json::object(); };
  const auto spec = [](std::string name, std::string summary = "Does a thing") {
    CommandSpec s;
    s.name = std::move(name);
    s.summary = std::move(summary);
    return s;
  };

  registry.add(spec("clip.write"), handler);
  CHECK_THROWS_AS(registry.add(spec("clip.write"), handler), std::logic_error);  // duplicate
  CHECK_THROWS_AS(registry.add(spec("Clip.Write"), handler), std::logic_error);
  CHECK_THROWS_AS(registry.add(spec("clip..write"), handler), std::logic_error);
  CHECK_THROWS_AS(registry.add(spec("clip.write "), handler), std::logic_error);
  CHECK_THROWS_AS(registry.add(spec(""), handler), std::logic_error);
  CHECK_THROWS_AS(registry.add(spec("a.b", ""), handler), std::logic_error);
  CHECK_THROWS_AS(registry.add(spec("a.b", std::string(81, 'x')), handler), std::logic_error);
  CHECK_THROWS_AS(registry.add(spec("a.c"), CommandFn{}), std::logic_error);
  CommandSpec badSchema = spec("a.d");
  badSchema.params = {{"type", "string"}};
  CHECK_THROWS_AS(registry.add(std::move(badSchema), handler), std::logic_error);

  registry.add(spec("clip.read"), handler);
  registry.add(spec("track.addFx"), handler);
  REQUIRE(registry.find("clip.read") != nullptr);
  CHECK(registry.find("clip.read")->params["type"] == "object");  // defaulted to "no params"
  CHECK(registry.find("nope") == nullptr);
  CHECK(registry.names() == std::vector<std::string>{"clip.read", "clip.write", "track.addFx"});
  CHECK(registry.list("clip").size() == 2);
  CHECK(registry.list("clip.w").size() == 1);
  CHECK(registry.list().size() == 3);
}

TEST_CASE("registry rejects specs that cannot work", "[registry]") {
  CommandRegistry registry;
  const auto handler = [](CommandContext&, const json&) { return json::object(); };

  // A worker runs off the message thread; a transaction there would race.
  CommandSpec racing;
  racing.name = "audio.import";
  racing.summary = "Slow and mutating";
  racing.thread = CommandThread::Worker;
  racing.mutates = true;
  CHECK_THROWS_AS(registry.add(std::move(racing), handler), std::logic_error);

  // Param names a front-end keeps for itself would never reach the command.
  for (const auto reserved : schema::kReservedParamNames) {
    INFO(reserved);
    CommandSpec spec;
    spec.name = "marker.add";
    spec.summary = "Uses a reserved param name";
    spec.params = schema::object({schema::str(std::string(reserved), "Stolen by the CLI")});
    CHECK_THROWS_AS(registry.add(std::move(spec), handler), std::logic_error);
  }
  CHECK(schema::isReservedParamName("text"));
  CHECK(schema::isReservedParamName("gesture"));
  CHECK_FALSE(schema::isReservedParamName("name"));
  CHECK(registry.names().empty());
}

TEST_CASE("the gesture param folds repeated calls into one undo step", "[registry][gesture]") {
  CoreFixture f;
  f.run("track.add", {{"name", "Piano"}});
  for (const double db : {-1.0, -2.0, -3.0})
    CHECK(f.run("track.set", {{"id", "t1"}, {"volumeDb", db}, {"gesture", "fader-7"}}) == json{{"id", "t1"}, {"volumeDb", db}});
  CHECK(f.session.undoLabels() == std::vector<std::string>{"track.set", "track.add"});

  // Works through batch as well, and a new key starts a new step.
  f.run("batch", {{"gesture", "fader-7"}, {"commands", json::array({{{"cmd", "track.set"}, {"params", {{"id", "t1"}, {"volumeDb", -4}}}}})}});
  CHECK(f.session.undoLabels().size() == 2);
  f.run("track.set", {{"id", "t1"}, {"pan", 0.5}, {"gesture", "pan-8"}});
  f.run("track.set", {{"id", "t1"}, {"pan", 0.6}, {"gesture", "pan-8"}});
  CHECK(f.session.undoLabels().size() == 3);

  f.run("project.undo");
  CHECK(f.project().tracks[0].pan == 0);
  CHECK(f.project().tracks[0].volumeDb == -4);
  f.run("project.undo");
  CHECK(f.project().tracks[0].volumeDb == 0);

  // Read-only commands accept and ignore it; anything but a string is refused.
  CHECK(f.run("track.list", {{"gesture", "x"}})["tracks"].size() == 1);
  CHECK(expectError([&] { f.run("track.set", {{"id", "t1"}, {"mute", true}, {"gesture", {{"k", 1}}}}); }).code == errc::invalid);
  CHECK_FALSE(f.project().tracks[0].mute);
}

TEST_CASE("path params must be absolute at the host and are resolved by clients", "[registry][schema]") {
  const json schema = schema::object({
      schema::path("file", "A file").required(),
      schema::array("files", "More files").items(schema::path("item", "One file").schema()),
      schema::object("options", "Nested").properties(schema::object({schema::path("log", "Log file")})),
      schema::str("name", "Not a path"),
  });
  CHECK(schema["properties"]["file"] == json{{"type", "string"}, {"format", "path"}, {"description", "A file"}});

  TempDir temp;
  const std::string absolute = files::toUtf8(temp.path() / "out.wav");
  CHECK(schema::validate(schema, {{"file", absolute}}, "test.cmd")["file"] == absolute);
  const auto error = expectError([&] { schema::validate(schema, {{"file", "renders/out.wav"}}, "test.cmd"); });
  CHECK(error.code == errc::invalid);
  CHECK_THAT(error.what(), ContainsSubstring("param 'file' must be an absolute path"));
  CHECK_THAT(error.hint, ContainsSubstring("working directory"));
  CHECK(expectError([&] { schema::validate(schema, {{"file", absolute}, {"files", {"a.wav"}}}, "test.cmd"); }).code == errc::invalid);

  // What the CLI and the MCP server do before sending.
  const json resolved = schema::absolutizePaths(
      schema,
      {{"file", "renders/../out.wav"}, {"files", {"a.wav", absolute}}, {"options", {{"log", "./log.txt"}}}, {"name", "rel/ative"}, {"unknown", "x/y"}},
      temp.path());
  CHECK(resolved["file"] == absolute);
  CHECK(resolved["files"] == json::array({files::toUtf8(temp.path() / "a.wav"), absolute}));
  CHECK(resolved["options"]["log"] == files::toUtf8(temp.path() / "log.txt"));
  CHECK(resolved["name"] == "rel/ative");
  CHECK(resolved["unknown"] == "x/y");
  CHECK_NOTHROW(schema::validate(schema, {{"file", resolved["file"]}, {"files", resolved["files"]}}, "test.cmd"));

  // The project commands use it: the host never guesses a directory.
  CoreFixture f;
  CHECK(expectError([&] { f.run("project.save", {{"dir", "Song"}}); }).code == errc::invalid);
  CHECK(expectError([&] { f.run("project.open", {{"dir", "./Song"}}); }).code == errc::invalid);
  CHECK(f.run("help", {{"topic", "project.new"}})["params"]["properties"]["dir"]["format"] == "path");
}

TEST_CASE("every registered core command has a well-formed spec", "[registry]") {
  CoreFixture f;
  for (const CommandSpec* spec : f.registry.list()) {
    INFO(spec->name);
    CHECK(spec->summary.size() <= 80);
    CHECK_FALSE(spec->examples.empty());
    CHECK(spec->params.value("type", "") == "object");
    CHECK(spec->params.value("additionalProperties", true) == false);
    for (const auto& example : spec->examples) CHECK((example.rfind("maxdaw ", 0) == 0 || example.rfind("echo ", 0) == 0));
    for (const auto& property : spec->params["properties"].items()) {
      INFO(property.key());
      CHECK(property.value().contains("description"));
    }
  }
}

TEST_CASE("unknown commands get a did-you-mean hint", "[registry]") {
  CoreFixture f;
  const auto error = expectError([&] { f.run("trak.add"); });
  CHECK(error.code == errc::notFound);
  CHECK_THAT(error.what(), ContainsSubstring("Unknown command 'trak.add'"));
  CHECK_THAT(error.hint, ContainsSubstring("Did you mean 'track.add'?"));
}

TEST_CASE("mutating commands run in one transaction; failures leave no trace", "[registry]") {
  Session session;
  CommandRegistry registry;
  CommandContext context{session, registry};

  CommandSpec add;
  add.name = "test.add";
  add.summary = "Add a track, optionally failing afterwards";
  add.mutates = true;
  add.params = schema::object({schema::str("fail", "How to fail").oneOf({"no", "error", "exception", "invalid"}).def("no")});
  registry.add(std::move(add), [](CommandContext& ctx, const json& params) {
    Project& project = ctx.edit();
    Track track;
    track.id = project.allocId(idPrefix::track);
    project.tracks.push_back(track);
    const std::string fail = params.at("fail").get<std::string>();
    if (fail == "error") throw CommandError(errc::state, "refused", "try later");
    if (fail == "exception") throw std::runtime_error("kaboom");
    if (fail == "invalid") project.tracks.back().pan = 99;
    return json{{"id", project.tracks.back().id}};
  });

  CommandSpec peek;
  peek.name = "test.peek";
  peek.summary = "Read-only command that wrongly tries to edit";
  registry.add(std::move(peek), [](CommandContext& ctx, const json&) {
    ctx.edit().name = "nope";
    return json::object();
  });

  CHECK(registry.run(context, "test.add", json::object()) == json{{"id", "t1"}});
  CHECK(session.undoLabels() == std::vector<std::string>{"test.add"});

  auto error = expectError([&] { registry.run(context, "test.add", {{"fail", "error"}}); });
  CHECK(error.code == errc::state);
  CHECK(error.hint == "try later");

  error = expectError([&] { registry.run(context, "test.add", {{"fail", "exception"}}); });
  CHECK(error.code == errc::internal);
  CHECK_THAT(error.what(), ContainsSubstring("kaboom"));

  error = expectError([&] { registry.run(context, "test.add", {{"fail", "invalid"}}); });
  CHECK(error.code == errc::invalid);

  // Three failures: still one track and one undo step. The ids the failed attempts
  // took are burnt, never handed out again.
  CHECK(session.project().tracks.size() == 1);
  CHECK(session.project().nextId == 5);
  CHECK(registry.run(context, "test.add", json::object()) == json{{"id", "t5"}});
  session.undo();
  CHECK(session.undoLabels().size() == 1);

  CHECK(expectError([&] { registry.run(context, "test.peek", json::object()); }).code == errc::internal);
  CHECK(session.project().name == "Untitled");
  CHECK(context.engine() == nullptr);
  CHECK(expectError([&] { context.requireEngine(); }).code == errc::unsupported);
}

TEST_CASE("atomic batch: all or nothing, one undo step", "[registry][batch]") {
  CoreFixture f;
  f.run("track.add", {{"name", "Existing"}});
  const Project before = f.project();

  SECTION("success is a single undo step") {
    const json results = f.registry.runBatch(f.context,
                                             json::array({{{"cmd", "track.add"}, {"params", {{"name", "A"}}}},
                                                          {{"cmd", "track.add"}, {"params", {{"name", "B"}}}},
                                                          {{"cmd", "track.set"}, {"params", {{"id", "t2"}, {"mute", true}}}},
                                                          {{"cmd", "track.list"}}}),
                                             true);
    REQUIRE(results.size() == 4);
    CHECK(results[0]["id"] == "t2");
    CHECK(results[1]["id"] == "t3");
    CHECK(results[2] == json{{"id", "t2"}, {"mute", true}});
    CHECK(results[3]["tracks"].size() == 3);
    CHECK(f.session.undoLabels() == std::vector<std::string>{"batch: track.add +3", "track.add"});
    f.run("project.undo");
    CHECK(sameContent(f.project(), before));
  }
  SECTION("a failure rolls back everything that ran before it") {
    const auto error = expectError([&] {
      f.registry.runBatch(f.context,
                          json::array({{{"cmd", "track.add"}, {"params", {{"name", "A"}}}},
                                       {{"cmd", "track.set"}, {"params", {{"id", "t1"}, {"volumeDb", -12}}}},
                                       {{"cmd", "track.remove"}, {"params", {{"id", "t77"}}}},
                                       {{"cmd", "track.add"}}}),
                          true);
    });
    CHECK(error.code == errc::notFound);
    CHECK_THAT(error.what(), ContainsSubstring("batch command #3 failed"));
    CHECK_THAT(error.what(), ContainsSubstring("t77"));
    // The hint lists ids as the failing command saw them, including the track the
    // batch itself had added; it must say so, because the rollback removes it again.
    CHECK_THAT(error.hint, ContainsSubstring("Valid track ids: t1, t2."));
    CHECK_THAT(error.hint, ContainsSubstring("state inside the batch; ids from 2 up were created by it and are gone"));
    CHECK_THAT(error.hint, ContainsSubstring("The batch is atomic: nothing was applied."));
    CHECK(sameContent(f.project(), before));
    CHECK(f.session.undoLabels() == std::vector<std::string>{"track.add"});
  }
  SECTION("a param error rolls back too") {
    CHECK(expectError([&] {
            f.registry.runBatch(f.context,
                                json::array({{{"cmd", "track.add"}}, {{"cmd", "track.set"}, {"params", {{"id", "t1"}, {"pan", 5}}}}}),
                                true);
          }).code == errc::invalid);
    CHECK(sameContent(f.project(), before));
  }
  SECTION("malformed batches are refused before anything runs") {
    CHECK(expectError([&] { f.registry.runBatch(f.context, json::object(), true); }).code == errc::invalid);
    CHECK(expectError([&] { f.registry.runBatch(f.context, json::array({{{"params", {}}}}), true); }).code == errc::invalid);
    CHECK(expectError([&] { f.registry.runBatch(f.context, json::array({{{"cmd", "track.add"}, {"args", {}}}}), true); }).code ==
          errc::invalid);
    const auto error = expectError([&] {
      f.registry.runBatch(f.context, json::array({{{"cmd", "track.add"}}, {{"cmd", "track.ad"}}}), true);
    });
    CHECK(error.code == errc::notFound);
    CHECK_THAT(error.hint, ContainsSubstring("Did you mean 'track.add'?"));
    CHECK(sameContent(f.project(), before));
  }
  SECTION("commands that replace the project, its history or the host are refused up front") {
    for (const char* banned : {"project.undo", "project.redo", "project.new", "project.save", "batch"}) {
      INFO(banned);
      const auto error = expectError([&] {
        f.registry.runBatch(f.context, json::array({{{"cmd", "track.add"}}, {{"cmd", banned}}}), true);
      });
      CHECK(error.code == errc::state);
      CHECK_THAT(error.what(), ContainsSubstring("batch command #2"));
      CHECK_THAT(error.hint, ContainsSubstring("Nothing was run"));
      CHECK(f.project() == before);  // not even an id was taken
    }
    CHECK(f.run("help", {{"topic", "project.undo"}})["batch"] == false);
    CHECK_FALSE(f.run("help", {{"topic", "track.add"}}).contains("batch"));
  }
  SECTION("a failing batch that created nothing gives the plain hint") {
    const auto error = expectError([&] {
      f.registry.runBatch(f.context, json::array({{{"cmd", "track.remove"}, {"params", {{"id", "t77"}}}}}), true);
    });
    CHECK_THAT(error.hint, ContainsSubstring("Valid track ids: t1. The batch is atomic: nothing was applied."));
  }
  SECTION("long-running worker commands are refused inside a batch") {
    CommandSpec worker;
    worker.name = "test.render";
    worker.summary = "A slow command";
    worker.thread = CommandThread::Worker;
    f.registry.add(std::move(worker), [](CommandContext&, const json&) { return json::object(); });
    for (const bool atomic : {true, false}) {
      const auto error = expectError([&] {
        f.registry.runBatch(f.context, json::array({{{"cmd", "track.add"}}, {{"cmd", "test.render"}}}), atomic);
      });
      CHECK(error.code == errc::state);
      CHECK_THAT(error.what(), ContainsSubstring("long-running"));
      CHECK(f.project() == before);
    }
    CHECK(f.run("help", {{"topic", "test.render"}})["batch"] == false);
  }
}

TEST_CASE("non-atomic batch keeps what worked", "[registry][batch]") {
  CoreFixture f;
  const json results = f.run("batch", {{"atomic", false},
                                       {"commands", json::array({{{"cmd", "track.add"}, {"params", {{"name", "A"}}}},
                                                                 {{"cmd", "track.set"}, {"params", {{"id", "t9"}, {"mute", true}}}},
                                                                 {{"cmd", "track.set"}, {"params", {{"id", "t1"}, {"pan", 3}}}},
                                                                 {{"cmd", "track.add"}, {"params", {{"name", "B"}}}}})}});
  REQUIRE(results.size() == 4);
  CHECK(results[0]["id"] == "t1");
  CHECK(results[1]["error"]["code"] == errc::notFound);
  CHECK(results[2]["error"]["code"] == errc::invalid);
  CHECK(results[3]["id"] == "t2");
  CHECK(f.project().tracks.size() == 2);
  CHECK(f.project().tracks[0].pan == 0);
  CHECK(f.session.undoLabels().size() == 1);

  // The "batch" command defaults to atomic.
  CHECK(expectError([&] {
          f.run("batch", {{"commands", json::array({{{"cmd", "track.add"}}, {{"cmd", "track.remove"}, {"params", {{"id", "t9"}}}}})}});
        }).code == errc::notFound);
  CHECK(f.project().tracks.size() == 2);
}

TEST_CASE("flag arguments are typed by the schema", "[cli][args]") {
  const json schema = schema::object({
      schema::str("id", "Id").required(),
      schema::str("name", "Name"),
      schema::num("volumeDb", "Volume"),
      schema::integer("index", "Index"),
      schema::boolean("mute", "Mute"),
      schema::array("ids", "Ids").items({{"type", "string"}}),
      schema::array("pitches", "Pitches").items({{"type", "integer"}}),
      schema::object("options", "Options"),
      schema::any("value", "Anything"),
  });
  const auto parse = [&](std::vector<std::string> args) { return parseFlagArgs(schema, args, "test.cmd"); };

  CHECK(parse({"--id", "t1", "--name", "Grand Piano", "--volumeDb", "-6", "--index", "2", "--mute"}) ==
        json{{"id", "t1"}, {"name", "Grand Piano"}, {"volumeDb", -6.0}, {"index", 2}, {"mute", true}});
  CHECK(parse({"--index", "2"})["index"].is_number_integer());
  CHECK(parse({"--id=t1", "--volumeDb=-0.5", "--mute=false"}) == json{{"id", "t1"}, {"volumeDb", -0.5}, {"mute", false}});
  CHECK(parse({"--no-mute"}) == json{{"mute", false}});
  CHECK(parse({"--mute", "false", "--id", "x"}) == json{{"mute", false}, {"id", "x"}});
  CHECK(parse({"--volume-db", "3"}) == json{{"volumeDb", 3.0}});
  // A string param keeps text that happens to look like a number or JSON.
  CHECK(parse({"--name", "123"}) == json{{"name", "123"}});
  CHECK(parse({"--name", "--weird"}) == json{{"name", "--weird"}});

  CHECK(parse({"--ids", "[\"c1\",\"c2\"]"}) == json{{"ids", {"c1", "c2"}}});
  CHECK(parse({"--ids", "c1,c2"}) == json{{"ids", {"c1", "c2"}}});
  CHECK(parse({"--ids", " c1, c 2 , "}) == json{{"ids", {"c1", "c 2"}}});
  CHECK(parse({"--ids", "c1", "--name", "x", "--ids=c2,c3"}) == json{{"ids", {"c1", "c2", "c3"}}, {"name", "x"}});
  CHECK(parse({"--pitches", "60,64,67"}) == json{{"pitches", {60, 64, 67}}});
  CHECK(parse({"--options", "{\"swing\":0.6}"}) == json{{"options", {{"swing", 0.6}}}});
  CHECK(parse({"--value", "12"}) == json{{"value", 12}});
  CHECK(parse({"--value", "hello"}) == json{{"value", "hello"}});

  // --json is the base; flags override it.
  CHECK(parse({"--json", "{\"id\":\"t1\",\"name\":\"A\"}", "--name", "B"}) == json{{"id", "t1"}, {"name", "B"}});

  // Unknown flags are forwarded so the registry can explain them.
  CHECK(parse({"--volme", "3"}) == json{{"volme", 3}});
  CHECK(parse({"--whatever"}) == json{{"whatever", true}});

  const auto usageError = [&](std::vector<std::string> args) {
    return expectError([&] { parse(args); });
  };
  CHECK(usageError({"--volumeDb", "loud"}).code == errc::usage);
  // Not numbers a command can use: they must not slip through as null or NaN.
  for (const char* notFinite : {"nan", "inf", "-inf", "infinity", "NaN", "1e999"}) {
    INFO(notFinite);
    const auto error = usageError({"--volumeDb", notFinite});
    CHECK(error.code == errc::usage);
    CHECK_THAT(error.what(), ContainsSubstring("--volumeDb needs a number"));
    CHECK(usageError({"--index", notFinite}).code == errc::usage);
  }
  // Too large for an integer: passed on as a number for validation to reject, not cast.
  CHECK(parse({"--index", "1e30"})["index"].is_number_float());
  CHECK(parse({"--index", "-4"}) == json{{"index", -4}});
  CHECK(parse({"--index", "2.5"}) == json{{"index", 2.5}});
  CHECK(usageError({"--name"}).code == errc::usage);
  CHECK(usageError({"--options", "nope"}).code == errc::usage);
  CHECK(usageError({"--json", "[1]"}).code == errc::usage);
  const auto positional = usageError({"t1"});
  CHECK(positional.code == errc::usage);
  CHECK_THAT(positional.hint, ContainsSubstring("id* (string)"));
}

TEST_CASE("command lines split like a shell", "[cli][args]") {
  using Tokens = std::vector<std::string>;
  CHECK(splitCommandLine("track.add --name Piano") == Tokens{"track.add", "--name", "Piano"});
  CHECK(splitCommandLine("  track.add   --name  \"Grand Piano\"  ") == Tokens{"track.add", "--name", "Grand Piano"});
  CHECK(splitCommandLine("a --json '{\"x\": \"y z\"}'") == Tokens{"a", "--json", "{\"x\": \"y z\"}"});
  // (Raw strings are kept out of the CHECK macros: MSVC cannot stringify them.)
  const std::string escapedQuotes = R"(a --name "say \"hi\"")";
  CHECK(splitCommandLine(escapedQuotes) == Tokens{"a", "--name", "say \"hi\""});
  const std::string windowsPath = R"(project.open --dir C:\Music\Demo)";
  CHECK(splitCommandLine(windowsPath) == Tokens{"project.open", "--dir", "C:\\Music\\Demo"});
  CHECK(splitCommandLine("a --name \"\"") == Tokens{"a", "--name", ""});
  CHECK(splitCommandLine("").empty());
  CHECK(expectError([] { splitCommandLine("a --name \"open"); }).code == errc::usage);
}

TEST_CASE("a command takes its object's name for its id, and id for its object", "[registry][schema][aliases]") {
  CoreFixture f;
  const std::string track = f.run("track.add", {{"name", "Piano"}})["id"].get<std::string>();
  const std::string clip = f.run("clip.add", {{"track", track}, {"notes", "C4:q E4 G4"}})["id"].get<std::string>();
  const std::string note = f.run("comment.add", {{"track", track}, {"message", "mais alto"}})["id"].get<std::string>();

  // track.* name the track 'id'; --track works too.
  f.run("track.set", {{"track", track}, {"mute", true}});
  CHECK(f.project().tracks[0].mute);
  CHECK(f.run("track.get", {{"track", track}})["id"] == track);
  // clip.* name it 'clip'; --id works too. comment.* the same way round as track.*.
  CHECK(f.run("clip.get", {{"id", clip}})["id"] == clip);
  CHECK(f.run("comment.get", {{"comment", note}, {"context", false}})["id"] == note);

  // Both names: fine when they agree, an error when they do not.
  f.run("track.set", {{"id", track}, {"track", track}, {"solo", true}});
  const CommandError both = expectError([&] { f.run("track.set", {{"id", track}, {"track", "t99"}, {"mute", false}}); });
  CHECK(both.code == errc::invalid);
  CHECK_THAT(both.what(), ContainsSubstring("track"));

  // The CLI parser and help know them.
  const json& trackSet = f.registry.find("track.set")->params;
  CHECK(parseFlagArgs(trackSet, {"--track", track, "--mute"}, "track.set") == json{{"id", track}, {"mute", true}});
  CHECK(schema::aliasesOf(trackSet, "id") == std::vector<std::string>{"track"});
  const std::string help = f.run("help", {{"topic", "track.set"}, {"format", "text"}})["text"].get<std::string>();
  CHECK_THAT(help, ContainsSubstring("(or --track)"));
  // A command whose group is not an object kind gets none.
  CHECK(schema::aliasesOf(f.registry.find("project.save")->params, "dir").empty());
}

TEST_CASE("help --format text is a compact plain-text reference", "[registry][help]") {
  CoreFixture f;
  const json one = f.run("help", {{"topic", "clip.write"}, {"format", "text"}});
  REQUIRE(one.contains("text"));
  const std::string text = one["text"].get<std::string>();
  CHECK_THAT(text, Catch::Matchers::StartsWith("clip.write: "));
  CHECK_THAT(text, ContainsSubstring("params (* = required):"));
  CHECK_THAT(text, ContainsSubstring("  --notes* string"));
  CHECK_THAT(text, ContainsSubstring("maxdaw clip.write"));
  CHECK_THAT(text, !ContainsSubstring("\"type\""));  // not JSON Schema
  // The index and a group read the same way.
  CHECK_THAT(f.run("help", {{"format", "text"}})["text"].get<std::string>(), ContainsSubstring("\ntrack: add "));
  CHECK_THAT(f.run("help", {{"topic", "clip"}, {"format", "text"}})["text"].get<std::string>(), ContainsSubstring("clip.get"));
}
