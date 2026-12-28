#include <chrono>
#include <set>

#include <catch2/generators/catch_generators.hpp>

#include "TestSupport.h"
#include "core/model/ProjectJson.h"
#include "core/util/ChildProcess.h"
#include "core/util/Git.h"

using namespace maxdaw;
using namespace maxdaw::test;

namespace fs = std::filesystem;

namespace {

bool gitIsMissing() {
  static const bool missing = [] {
    try {
      return !Git(fs::temp_directory_path()).run({"--version"}).ok();
    } catch (const CommandError&) {
      return true;
    }
  }();
  return missing;
}

#define NEEDS_GIT() \
  if (gitIsMissing()) SKIP("git is not installed, so versions cannot be tested here")

void write(const fs::path& file, const std::string& content) {
  files::createDirectories(file.parent_path());
  files::writeTextAtomic(file, content);
}

struct VersionFixture : CoreFixture {
  TempDir temp;
  fs::path repo = temp.path() / files::fromUtf8("Músicas");
  fs::path song = repo / files::fromUtf8("Canção do mar");

  void create() { run("project.new", {{"name", "Canção"}, {"dir", files::toUtf8(song)}}); }
  Git git(const fs::path& directory) const { return Git(directory); }

  // A repository around the song that has work of its own.
  void makeOuterRepository() {
    files::createDirectories(repo);
    git(repo).require({"init", "--quiet", "--initial-branch=trabalho"});
    configureIdentity();
    write(repo / "letra.txt", "um\n");
    write(repo / "outra.txt", "um\n");
    git(repo).require({"add", "--all"});
    git(repo).require({"commit", "--quiet", "--message=primeiro"});
  }
  void configureIdentity() {
    git(repo).require({"config", "user.name", "Ana Músico"});
    git(repo).require({"config", "user.email", "ana@example.com"});
  }
  json save(const std::string& message) { return run("version.save", {{"message", message}}); }
  std::string head(const char* format) { return git(song).require({"log", "-1", std::string("--format=") + format}); }
  std::set<std::string> filesOfHead() {
    std::set<std::string> names;
    for (const auto& name : splitNul(git(song).requireRaw({"show", "--format=", "--name-only", "-z", "HEAD"}))) names.insert(name);
    return names;
  }
  void rename(const std::string& name) {
    session.transact("rename", [&](Project& p) { p.name = name; });
  }
  void addPlugin() {
    session.transact("plugin", [&](Project& p) {
      Track track;
      track.id = p.allocId(idPrefix::track);
      track.instrument = PluginSlot{p.allocId(idPrefix::pluginSlot), "builtin:synth", false, "", "", json::object()};
      p.tracks.push_back(track);
    });
  }
  std::string state(const std::string& file) { return files::readText(song / "plugin-state" / file); }
};

}  // namespace

TEST_CASE("a child process: output, exit code, input and time limit", "[process]") {
#if defined(_WIN32)
  const fs::path shell = findInPath("cmd").value_or(fs::path());
  REQUIRE(shell.is_absolute());
  const auto said = runChildProcess(shell, {"/c", "echo out& echo err>&2& exit 3"}, {});
  CHECK(said.exitCode == 3);
  CHECK(said.out == "out\r\n");
  CHECK(said.err.rfind("err", 0) == 0);
  CHECK_FALSE(said.timedOut);

  ChildProcessOptions options;
  options.input = std::string(200000, 'x') + "\r\n";  // more than a pipe holds
  const auto echoed = runChildProcess(findInPath("findstr").value(), {"/n", "/c:nothing like this"}, options);
  CHECK(echoed.exitCode == 1);

  ChildProcessOptions slow;
  slow.timeout = std::chrono::milliseconds(300);
  const auto begin = std::chrono::steady_clock::now();
  const auto killed = runChildProcess(findInPath("ping").value(), {"-n", "20", "127.0.0.1"}, slow);
  CHECK(killed.timedOut);
  CHECK(std::chrono::steady_clock::now() - begin < std::chrono::seconds(10));
  CHECK_FALSE(findInPath("no such program").has_value());
#endif
}

TEST_CASE("git gets its arguments exactly as they are", "[git]") {
  NEEDS_GIT();
  TempDir temp;
  const Git git(temp.path());
  CHECK_FALSE(findRepository(git).has_value());
  git.require({"init", "--quiet", "--initial-branch=main"});
  // Quotes, trailing backslashes, percent signs and accents: no shell is in between.
  for (const std::string value : {"a \"quoted\" word", "ends with \\", "\\\"", "%PATH% $HOME `x` & | > <", "Canção – ação", "", "two\nlines"}) {
    git.require({"config", "test.value", value});
    CHECK(git.run({"config", "--null", "--get", "test.value"}).out == value + std::string(1, '\0'));
  }
  const auto repository = findRepository(git);
  REQUIRE(repository.has_value());
  CHECK(repository->branch == "main");
  CHECK_FALSE(repository->hasCommits);
  CHECK(repository->prefix.empty());
  const auto error = expectError([&] { git.require({"rev-parse", "--verify", "nothing"}); });
  CHECK_FALSE(std::string(error.what()).empty());
}

TEST_CASE("version.save makes a repository in the folder and commits the project", "[version][commands]") {
  NEEDS_GIT();
  VersionFixture f;
  CHECK(expectError([&] { f.save("too early"); }).code == errc::state);
  f.create();
  f.rename("Canção 1");
  write(f.song / "audio" / "vox.wav", "big");
  write(f.song / "renders" / "mix.wav", "big");
  write(f.song / "notes.txt", "private");

  const json first = f.save("Primeira versão: \"refrão\"\n\nmais uma linha");
  CHECK(first["created"] == true);
  CHECK(first["branch"] == "main");
  CHECK(first["message"] == "Primeira versão: \"refrão\"");
  // Git may spell the path of the temp folder in another way.
  CHECK(std::filesystem::equivalent(files::fromUtf8(first["repo"].get<std::string>()), f.session.directory()));
  CHECK_FALSE(f.session.isDirty());  // it was saved first
  CHECK(first["commit"] == f.head("%h"));
  CHECK(f.head("%s") == "Primeira versão: \"refrão\"");
  CHECK(f.head("%b") == "mais uma linha");
  const auto committed = f.filesOfHead();
  CHECK(committed.size() == first["files"].get<std::size_t>());
  CHECK(committed.count("project.json") == 1);
  CHECK(committed.count(".gitignore") == 1);
  CHECK(committed.count("notes.txt") == 0);
  for (const auto& name : committed) CHECK(name.find(".wav") == std::string::npos);
  CHECK(parseProject(f.git(f.song).requireRaw({"show", "HEAD:project.json"})).name == "Canção 1");

  const json again = f.save("nothing new");
  CHECK(again == json{{"changed", false}, {"commit", first["commit"]}});

  f.rename("Canção 2");
  const json second = f.save("Segunda");
  CHECK_FALSE(second.contains("created"));
  CHECK(second["files"] == 1);
  CHECK(expectError([&] { f.save(" \n\t"); }).code == errc::invalid);
}

TEST_CASE("version.save says what it could not write next to the project", "[version][commands]") {
  NEEDS_GIT();
  VersionFixture f;
  f.create();
  CHECK_FALSE(f.save("First").contains("problems"));
  fs::remove(f.song / ".gitignore");
  files::createDirectories(f.song / ".gitignore.tmp" / "in the way");
  for (const bool edited : {true, false}) {
    if (edited) f.rename("Outro nome");
    const json saved = f.save("Second");
    CHECK(saved.contains("changed") != edited);
    REQUIRE(saved.contains("problems"));
    CHECK(saved["problems"].size() == 1);
    CHECK(saved["problems"].dump().find(".gitignore") != std::string::npos);
  }
}

TEST_CASE("the same folder in the other worktrees is found without running git", "[git]") {
  NEEDS_GIT();
  TempDir temp;
  const fs::path repo = temp.path() / files::fromUtf8("Músicas");
  const fs::path inTree = fs::path("tree") / files::fromUtf8("Canção");
  write(repo / files::fromUtf8("Canção") / "project.json", "{}");
  CHECK(otherWorkTrees(repo / files::fromUtf8("Canção")).linked.empty());
  const Git git(repo);
  git.require({"init", "--quiet", "--initial-branch=main"});
  git.require({"add", "--all"});
  git.require({"-c", "user.name=a", "-c", "user.email=a@example.com", "commit", "--quiet", "--message=one"});
  for (const char* name : {"tree", "second"})
    git.require({"worktree", "add", "--quiet", "-b", name, files::toUtf8(temp.path() / name)});

  const auto same = [](const fs::path& a, const fs::path& b) {
    std::error_code ec;
    return fs::equivalent(a, b, ec);
  };
  const auto ofMain = otherWorkTrees(repo / files::fromUtf8("Canção"));
  CHECK(ofMain.main.empty());
  CHECK(ofMain.linked.size() == 2);
  const auto ofTree = otherWorkTrees(temp.path() / inTree);
  CHECK(same(ofTree.main, repo / files::fromUtf8("Canção")));
  REQUIRE(ofTree.linked.size() == 1);
  CHECK(same(ofTree.linked[0], temp.path() / "second" / files::fromUtf8("Canção")));
  CHECK(same(otherWorkTrees(temp.path() / "tree").main, repo));

  SECTION("a junction to a folder in the repository is that folder, as for git") {
    REQUIRE(makeJunction(temp.path() / "link", repo / files::fromUtf8("Canção")));
    CHECK(insideWorkTree(temp.path() / "link"));
    CHECK(otherWorkTrees(temp.path() / "link").linked == ofMain.linked);
    REQUIRE(makeJunction(temp.path() / "tree link", temp.path() / inTree));
    CHECK(same(otherWorkTrees(temp.path() / "tree link").main, repo / files::fromUtf8("Canção")));
  }
  SECTION("paths relative to where they are written, as newer versions of git can do") {
    write(repo / ".git" / "worktrees" / "tree" / "gitdir", "../../../../tree/.git\n");
    write(temp.path() / "tree" / ".git", "gitdir: ../" + files::toUtf8(repo.filename()) + "/.git/worktrees/tree\n");
    CHECK(otherWorkTrees(repo).linked.size() == 2);
    CHECK(same(otherWorkTrees(temp.path() / "tree").main, repo));
  }
  SECTION("a folder that does not know the repository is none of its worktrees") {
    fs::remove_all(temp.path() / "tree");
    fs::create_directories(temp.path() / inTree / "audio");
    CHECK(otherWorkTrees(repo / files::fromUtf8("Canção")).linked.size() == 1);
    fs::create_directories(temp.path() / "tree" / ".git");
    CHECK(otherWorkTrees(repo / files::fromUtf8("Canção")).linked.size() == 1);
  }
  SECTION("a branch without the folder, and files that are no such links") {
    fs::remove_all(temp.path() / "second" / files::fromUtf8("Canção"));
    CHECK(otherWorkTrees(repo / files::fromUtf8("Canção")).linked.size() == 1);
    write(repo / ".git" / "worktrees" / "second" / "gitdir", "");
    write(repo / ".git" / "worktrees" / "stray", "x");
    CHECK(otherWorkTrees(repo).linked.size() == 1);
    write(temp.path() / "tree" / ".git", "nothing");
    CHECK(otherWorkTrees(temp.path() / "tree").main.empty());
  }
}

TEST_CASE("version.save in a larger repository commits nothing that is not the song", "[version][commands]") {
  NEEDS_GIT();
  VersionFixture f;
  f.makeOuterRepository();
  // Work of the user, staged and not staged.
  write(f.repo / "letra.txt", "dois\n");
  f.git(f.repo).require({"add", "letra.txt"});
  write(f.repo / "outra.txt", "dois\n");
  write(f.repo / "nova.txt", "nova\n");
  f.create();
  write(f.song / "notes.txt", "mine");
  f.git(f.repo).require({"add", "--", files::toUtf8(f.song.filename()) + "/notes.txt"});
  const std::string othersBefore = f.git(f.repo).requireRaw({"status", "--porcelain", "-z", "--", "letra.txt", "outra.txt", "nova.txt"});

  const json saved = f.save("versão");
  CHECK_FALSE(saved.contains("created"));
  CHECK(saved["branch"] == "trabalho");
  CHECK(fs::equivalent(files::fromUtf8(saved["repo"].get<std::string>()), f.repo));
  CHECK_FALSE(fs::exists(f.song / ".git"));
  for (const auto& name : f.filesOfHead()) CHECK(name.rfind("Canção do mar/", 0) == 0);
  CHECK(f.filesOfHead().count("Canção do mar/notes.txt") == 0);
  // Staged stays staged, changed stays changed, new stays new.
  CHECK(f.git(f.repo).requireRaw({"status", "--porcelain", "-z", "--", "letra.txt", "outra.txt", "nova.txt"}) == othersBefore);
  CHECK(f.git(f.repo).requireRaw({"diff", "--cached", "--name-only", "-z"}).find("notes.txt") != std::string::npos);

  // A commit of the user does not show up as a version of the song.
  f.git(f.repo).require({"commit", "--quiet", "--message=letra"});
  f.git(f.repo).require({"commit", "--quiet", "--all", "--message=outra"});
  const json list = f.run("version.list");
  REQUIRE(list["versions"].size() == 1);
  CHECK(list["versions"][0]["message"] == "versão");
  CHECK(list["unsaved"] == false);
}

TEST_CASE("versions carry who made them, also without a git identity", "[version][commands]") {
  NEEDS_GIT();
  VersionFixture f;
  f.create();
  f.context.setCaller({"agent", "Compositor São"});
  f.save("by an agent");  // no identity is configured in the tests
  CHECK(f.head("%an") == "Compositor São");
  CHECK(f.head("%ae").find("@maxdaw.local") != std::string::npos);

  f.context.setCaller({"human", "Ana"});
  f.rename("two");
  f.save("by a human nobody configured");
  CHECK(f.head("%an") == "Ana");

  f.git(f.song).require({"config", "user.name", "Ana Músico"});
  f.git(f.song).require({"config", "user.email", "ana@example.com"});
  f.rename("three");
  f.save("by a human with an identity");
  CHECK(f.head("%an <%ae>") == "Ana Músico <ana@example.com>");
  CHECK(f.head("%cn") == "Ana Músico");
  CHECK(f.run("version.list")["versions"][2]["by"] == "Compositor São");
}

TEST_CASE("a plugin's sound is in the version even where git ignores *.bin", "[version][commands]") {
  NEEDS_GIT();
  VersionFixture f;
  f.makeOuterRepository();
  write(f.repo / ".gitignore", "*.bin\n");
  f.create();
  write(f.song / "plugin-state" / "p1.bin", "sound");
  f.save("with the sound");
  CHECK(f.filesOfHead().count("Canção do mar/plugin-state/p1.bin") == 1);
}

TEST_CASE("plugin sounds survive line end conversion and filters of the repository", "[version][commands]") {
  NEEDS_GIT();
  VersionFixture f;
  f.makeOuterRepository();
  f.git(f.repo).require({"config", "core.autocrlf", "true"});
  // As Git LFS does it: what the repository holds is not the file. The filter is the user's.
  f.git(f.repo).require({"config", "--global", "filter.note.clean", "sed s/sound/note/"});
  f.git(f.repo).require({"config", "--global", "filter.note.smudge", "sed s/note/sound/"});
  write(f.repo / ".gitattributes", "*.bin filter=note\n");
  f.create();
  write(f.song / "plugin-state" / "p1.bin", "sound one\n");
  write(f.song / "plugin-state" / "p2.txt", "line\r\nline\r\n");
  const std::string first = f.save("one")["commit"];
  CHECK(f.git(f.song).requireRaw({"show", "HEAD:./plugin-state/p1.bin"}) == "note one\n");
  write(f.song / "plugin-state" / "p1.bin", "sound two\n");
  write(f.song / "plugin-state" / "p2.txt", "other");
  f.save("two");
  f.run("version.restore", {{"commit", first}});
  CHECK(f.state("p1.bin") == "sound one\n");
  CHECK(f.state("p2.txt") == "line\r\nline\r\n");
}

TEST_CASE("no program that a repository names is run by version.*", "[version][commands]") {
  NEEDS_GIT();
  VersionFixture f;
  f.makeOuterRepository();
  f.create();
  write(f.song / "plugin-state" / "p1.bin", "sound one\n");
  const std::string first = f.save("one")["commit"];

  // Every way the configuration, the attributes and the hooks of a repository can start one.
  const auto traces = f.temp.path() / "ran";
  files::createDirectories(traces);
  const auto tell = [&](const std::string& who) { return "sh -c 'echo ran >> \"" + files::toUtf8(traces) + "/" + who + "\"; cat'"; };
  for (const auto& [key, who] : std::vector<std::pair<std::string, std::string>>{
           {"filter.evil.clean", "clean"},          {"filter.evil.smudge", "smudge"},       {"filter.long.process", "process"},
           {"filter.lfs.clean", "lfs-clean"},       {"filter.lfs.smudge", "lfs-smudge"},
           {"diff.evil.textconv", "textconv"},      {"diff.evil.command", "diff-command"},  {"diff.external", "diff-external"},
           {"core.fsmonitor", "fsmonitor"},         {"core.pager", "pager"},                {"core.editor", "editor"},
           {"credential.helper", "credential"},     {"core.sshCommand", "ssh"},             {"gpg.program", "gpg"},
           {"hook.evil.command", "config-hook"},    {"core.askPass", "askpass"}})
    f.git(f.repo).require({"config", key, tell(who)});
  f.git(f.repo).require({"config", "filter.evil.required", "true"});
  f.git(f.repo).require({"config", "hook.evil.event", "pre-commit"});
  f.git(f.repo).require({"config", "commit.gpgSign", "true"});
  const fs::path hooks = f.repo / "hooks";  // versioned, as a repository can bring them
  f.git(f.repo).require({"config", "core.hooksPath", files::toUtf8(hooks)});
  for (const fs::path& folder : {hooks, f.repo / ".git" / "hooks"})
    for (const char* hook : {"pre-commit", "prepare-commit-msg", "commit-msg", "post-commit", "post-index-change", "reference-transaction"})
      write(folder / hook, "#!/bin/sh\necho ran >> \"" + files::toUtf8(traces) + "/" + hook + "\"\n");
  // One filter each: git asks "process" only when there is one. A file of the song that has one
  // stops version.save: the next test.
  write(f.repo / ".git" / "info" / "attributes",
        "*.bin diff=evil\nproject.json diff=evil\nletra.txt filter=evil\noutra.txt filter=long\nnova.txt filter=lfs\n");
  write(f.repo / "nova.txt", "nova\n");

  f.rename("two");
  write(f.song / "plugin-state" / "p1.bin", "sound two\n");
  f.save("two");
  f.run("version.list");
  f.run("version.restore", {{"commit", first}});
  CHECK(f.state("p1.bin") == "sound one\n");
  for (const auto& entry : fs::directory_iterator(traces)) FAIL_CHECK("ran: " << files::toUtf8(entry.path().filename()));
  CHECK(f.git(f.song).requireRaw({"show", "HEAD:./plugin-state/p1.bin"}) == "sound one\n");

  // The traps are real: git by itself falls into them.
  const auto git = findInPath("git");
  if (!git) return;
  write(f.repo / "letra.txt", "dois\n");
  write(f.repo / "outra.txt", "dois\n");
  runChildProcess(*git, {"-C", files::toUtf8(f.repo), "add", "--intent-to-add", "nova.txt"}, {});
  const auto ran = runChildProcess(*git, {"-C", files::toUtf8(f.repo), "-c", "commit.gpgSign=false", "commit", "--all", "--message=x"}, {});
  for (const char* who : {"clean", "process", "lfs-clean", "fsmonitor", "pre-commit", "post-commit"}) {
    INFO(who << ": " << ran.err);
    CHECK(fs::exists(traces / who));
  }
}

TEST_CASE("version.* never keeps a file without the filter that the repository wants for it", "[version][commands]") {
  NEEDS_GIT();
  VersionFixture f;
  f.makeOuterRepository();
  f.create();
  write(f.song / "plugin-state" / "p1.bin", "sound one\n");
  const std::string first = f.save("one")["commit"];
  const std::string before = f.head("%H");
  // As git-crypt sets it up: what is committed without the filter is no longer a secret.
  const std::string which = GENERATE("project.json", "*.bin", ".gitignore", "a filter that is not set up here", "a false lfs");
  INFO(which);
  std::string filter = "git-crypt";
  if (which == "a false lfs") filter = "lfs";
  if (which != "a filter that is not set up here") {
    f.git(f.repo).require({"config", "filter." + filter + ".clean", "tr a-z n-za-m"});
    f.git(f.repo).require({"config", "filter." + filter + ".smudge", "tr a-z n-za-m"});
    f.git(f.repo).require({"config", "filter." + filter + ".required", "true"});
  }
  const std::string pattern = which.find(' ') == std::string::npos ? which : std::string("project.json");
  write(f.repo / ".gitattributes", pattern + " filter=" + filter + "\n");
  f.rename("a secret");
  if (which == "*.bin") f.addPlugin();  // whose file is not there before the project is saved
  if (which == "*.bin") fs::remove_all(f.song / "plugin-state");
  const std::string onDisk = files::readText(f.song / "project.json");

  const std::vector<std::pair<std::string, json>> calls = {{"version.save", json{{"message", "two"}}},
                                                           {"version.restore", json{{"commit", first}}}};
  for (const auto& [command, params] : calls) {
    INFO(command);
    const auto error = expectError([&, name = command, given = params] { f.run(name, given); });
    CHECK(error.code == errc::state);
    CHECK(std::string(error.what()).find("'" + filter + "'") != std::string::npos);
    CHECK(std::string(error.what()).find(which == "*.bin" ? "plugin-state/p" : pattern) != std::string::npos);
    CHECK(error.hint.find("git commit") != std::string::npos);
  }
  // Nothing was written.
  CHECK(files::readText(f.song / "project.json") == onDisk);
  CHECK(f.session.isDirty());
  CHECK(f.head("%H") == before);
  CHECK(f.git(f.repo).requireRaw({"diff", "--cached", "--name-only", "-z"}).empty());
  CHECK_NOTHROW(f.run("version.list"));

  // Set up by the user for all repositories it is theirs to run, for every file.
  if (filter == "lfs") return;
  f.git(f.repo).require({"config", "--global", "filter.git-crypt.clean", "tr a-z n-za-m"});
  f.git(f.repo).require({"config", "--global", "filter.git-crypt.smudge", "tr a-z n-za-m"});
  const std::string second = f.save("two")["commit"];
  if (which == "project.json") CHECK(f.git(f.song).requireRaw({"show", "HEAD:./project.json"}).find("n frperg") != std::string::npos);
  f.rename("three");
  f.save("three");
  f.run("version.restore", {{"commit", second}});
  CHECK(f.session.project().name == "a secret");
  f.git(f.repo).require({"config", "--global", "--remove-section", "filter.git-crypt"});
}

TEST_CASE("Git LFS of the repository works on, and a filter the user has set up for all of them wins", "[version][commands]") {
  NEEDS_GIT();
  VersionFixture f;
  f.makeOuterRepository();
  f.git(f.repo).require({"config", "--global", "filter.note.clean", "sed s/sound/note/"});
  f.git(f.repo).require({"config", "filter.note.clean", "sed s/sound/evil/"});
  write(f.repo / ".gitattributes", "*.bin filter=note\n");
  f.create();
  write(f.song / "plugin-state" / "p1.bin", "sound\n");
  f.save("one");
  CHECK(f.git(f.song).requireRaw({"show", "HEAD:./plugin-state/p1.bin"}) == "note\n");

  if (!Git(f.repo).run({"lfs", "version"}).ok()) SKIP("Git LFS is not installed");
  f.git(f.repo).require({"config", "filter.lfs.clean", "git-lfs clean -- %f"});
  f.git(f.repo).require({"config", "filter.lfs.smudge", "git-lfs smudge -- %f"});
  f.git(f.repo).require({"config", "filter.lfs.process", "git-lfs filter-process"});
  f.git(f.repo).require({"config", "filter.lfs.required", "true"});
  write(f.repo / ".gitattributes", "*.bin filter=lfs -text\n");
  write(f.song / "plugin-state" / "p1.bin", "a big sound\n");
  const std::string big = f.save("lfs")["commit"];
  CHECK(f.git(f.song).requireRaw({"show", "HEAD:./plugin-state/p1.bin"}).rfind("version https://git-lfs", 0) == 0);
  write(f.song / "plugin-state" / "p1.bin", "another\n");
  f.save("lfs 2");
  f.run("version.restore", {{"commit", big}});
  CHECK(f.state("p1.bin") == "a big sound\n");
}

TEST_CASE("a repository inside plugin-state, or a program that cannot be switched off, stops version.*", "[version][commands]") {
  NEEDS_GIT();
  VersionFixture f;
  f.makeOuterRepository();
  f.create();
  f.save("one");
  const std::string before = f.head("%H");
  SECTION("a repository inside") {
    files::createDirectories(f.song / "plugin-state" / "x");
    Git(f.song / "plugin-state" / "x").require({"init", "--quiet"});
    CHECK(expectError([&] { f.save("two"); }).code == errc::state);
    CHECK(expectError([&] { f.run("version.list"); }).code == errc::state);
    CHECK(f.head("%H") == before);
  }
  SECTION("a name git cannot be told about") {
    f.git(f.repo).require({"config", "filter.a=b.clean", "sh -c 'echo ran > ran.txt; cat'"});
    CHECK(expectError([&] { f.save("two"); }).code == errc::state);
    CHECK_FALSE(fs::exists(f.repo / "ran.txt"));
  }
}

TEST_CASE("version.save and version.restore keep what git pull brought", "[version][commands]") {
  NEEDS_GIT();
  VersionFixture f;
  f.create();
  const std::string first = f.save("one")["commit"];
  f.rename("mine");
  Project theirs = parseProject(files::readText(f.song / "project.json"));
  theirs.name = "theirs";
  write(f.song / "project.json", serializeProject(theirs));
  CHECK(expectError([&] { f.save("two"); }).code == errc::state);
  CHECK(expectError([&] { f.run("version.restore", {{"commit", first}}); }).code == errc::state);
  CHECK(parseProject(files::readText(f.song / "project.json")).name == "theirs");
  f.run("version.save", {{"message", "two"}, {"overwrite", true}});
  CHECK(parseProject(files::readText(f.song / "project.json")).name == "mine");
}

TEST_CASE("a version records that every plugin sound is gone", "[version][commands]") {
  NEEDS_GIT();
  VersionFixture f;
  f.create();
  write(f.song / "plugin-state" / "p1.bin", "sound");
  const std::string first = f.save("one")["commit"];
  fs::remove_all(f.song / "plugin-state");
  CHECK(f.save("two")["files"] == 1);
  CHECK(f.run("version.list")["unsaved"] == false);
  f.run("version.restore", {{"commit", first}});
  CHECK(f.state("p1.bin") == "sound");
}

TEST_CASE("a song folder that the outer repository ignores gets its own", "[version][commands]") {
  NEEDS_GIT();
  VersionFixture f;
  f.makeOuterRepository();
  write(f.repo / ".gitignore", "Canção*/\n");
  f.create();
  const json saved = f.save("one");
  CHECK(saved["created"] == true);
  CHECK(fs::exists(f.song / ".git"));
  CHECK(f.git(f.repo).require({"log", "-1", "--format=%s"}) == "primeiro");
  f.rename("two");
  CHECK_FALSE(f.save("two").contains("created"));
  CHECK(f.run("version.list")["versions"].size() == 2);
}

TEST_CASE("version.save refuses an unfinished merge and a detached HEAD, and changes nothing", "[version][commands]") {
  NEEDS_GIT();
  VersionFixture f;
  f.makeOuterRepository();
  f.create();
  f.save("one");
  const std::string before = f.head("%H");
  f.rename("unsaved");

  SECTION("merge in progress") {
    f.git(f.repo).require({"switch", "--quiet", "--create", "outro", "HEAD~1"});
    write(f.repo / "letra.txt", "b\n");
    f.git(f.repo).require({"commit", "--quiet", "--all", "--message=b"});
    f.git(f.repo).require({"switch", "--quiet", "trabalho"});
    write(f.repo / "letra.txt", "a\n");
    f.git(f.repo).require({"commit", "--quiet", "--all", "--message=a"});
    CHECK_FALSE(f.git(f.repo).run({"merge", "outro"}).ok());
    const std::string during = f.head("%H");
    const auto error = expectError([&] { f.save("two"); });
    CHECK(error.code == errc::state);
    CHECK(std::string(error.what()).find("merge") != std::string::npos);
    CHECK(f.head("%H") == during);
  }
  SECTION("no branch") {
    f.git(f.repo).require({"checkout", "--quiet", "--detach"});
    const auto error = expectError([&] { f.save("two"); });
    CHECK(error.code == errc::state);
    CHECK(error.hint.find("git switch") != std::string::npos);
    CHECK(expectError([&] { f.run("version.restore", {{"commit", before}}); }).code == errc::state);
    CHECK(f.head("%H") == before);
    CHECK(f.run("version.list")["branch"].is_null());
  }
  CHECK(f.session.project().name == "unsaved");
}

TEST_CASE("version.list: nothing yet, unsaved changes, limit and text", "[version][commands]") {
  NEEDS_GIT();
  VersionFixture f;
  f.create();
  const json none = f.run("version.list");
  CHECK(none["repo"].is_null());
  CHECK(none["unsaved"] == true);
  CHECK(none["versions"].empty());
  f.git(f.song).require({"init", "--quiet", "--initial-branch=main"});
  CHECK(f.run("version.list")["versions"].empty());  // a repository without a commit

  f.save("um");
  f.rename("dois");
  CHECK(f.run("version.list")["unsaved"] == true);  // edited, not saved
  f.run("project.save");
  CHECK(f.run("version.list")["unsaved"] == true);  // saved, not a version
  f.save("dois, com \x1f e acentuação");
  const json list = f.run("version.list");
  CHECK(list["unsaved"] == false);
  REQUIRE(list["versions"].size() == 2);
  CHECK(list["versions"][0]["message"].get<std::string>().find("acentuação") != std::string::npos);
  CHECK(list["versions"][1]["message"] == "um");
  CHECK(list["versions"][0]["date"].get<std::string>().size() >= 20);
  CHECK(list["text"].get<std::string>().find("um\n") != std::string::npos);
  CHECK(f.run("version.list", {{"limit", 1}})["versions"].size() == 1);

  write(f.song / "plugin-state" / "p9.bin", "new sound");
  CHECK(f.run("version.list")["unsaved"] == true);
}

TEST_CASE("version.list says where the versions of a renamed song are", "[version][commands]") {
  NEEDS_GIT();
  VersionFixture f;
  f.session.setMediaRootSource([] { return fs::path(); });
  f.makeOuterRepository();
  f.create();
  f.save("one");
  CHECK_FALSE(f.run("version.list").contains("formerFolder"));
  // Another song that somebody deleted is not it.
  f.run("project.new", {{"name", "Outra"}, {"dir", files::toUtf8(f.repo / "Outra")}});
  f.save("other");
  fs::remove_all(f.repo / "Outra");

  const fs::path now = f.repo / files::fromUtf8("Canção final");
  f.run("project.new");
  fs::rename(f.song, now);
  f.run("project.open", {{"dir", files::toUtf8(now)}});
  json list = f.run("version.list");
  CHECK(list["versions"].empty());
  CHECK(list["formerFolder"] == "Canção do mar");
  CHECK(list["text"].get<std::string>().find("Older versions are under Canção do mar") != std::string::npos);
  f.save("two");
  list = f.run("version.list");
  CHECK(list["versions"].size() == 1);
  CHECK(list["formerFolder"] == "Canção do mar");

  // As it says: with the old name they are all there.
  f.run("project.new");
  fs::rename(now, f.song);
  f.run("project.open", {{"dir", files::toUtf8(f.song)}});
  list = f.run("version.list");
  REQUIRE(list["versions"].size() == 1);
  CHECK(list["versions"][0]["message"] == "one");
  CHECK(f.run("version.restore", {{"commit", list["versions"][0]["commit"]}}).contains("restored"));

  // A copy that was tried out and deleted is no former name of it.
  const fs::path copy = f.repo / "Teste";
  fs::copy(f.song, copy, fs::copy_options::recursive);
  f.run("project.open", {{"dir", files::toUtf8(copy)}});
  f.rename("Teste");
  f.save("a try");
  f.run("project.open", {{"dir", files::toUtf8(f.song)}});
  fs::remove_all(copy);
  CHECK_FALSE(f.run("version.list").contains("formerFolder"));
}

TEST_CASE("version.restore brings back the song and keeps what was there", "[version][commands]") {
  NEEDS_GIT();
  VersionFixture f;
  f.makeOuterRepository();
  f.create();
  write(f.song / "plugin-state" / "p1.bin", std::string("one\0\r\n\n", 7));
  write(f.song / "plugin-state" / "p2.bin", "removed later");
  f.rename("um");
  const std::string first = f.save("um")["commit"];
  write(f.song / "plugin-state" / "p1.bin", "two");
  fs::remove(f.song / "plugin-state" / "p2.bin");
  write(f.song / "plugin-state" / "p3.bin", "added later");
  f.rename("dois");
  const std::string second = f.save("dois")["commit"];
  write(f.repo / "letra.txt", "staged\n");
  f.git(f.repo).require({"add", "letra.txt"});
  write(f.song / "audio" / "vox.wav", "recorded since");

  // Edits nobody saved, and a sound that is in no version yet.
  f.rename("três, sem salvar");
  write(f.song / "plugin-state" / "p3.bin", "touched");
  const json result = f.run("version.restore", {{"commit", first}});
  CHECK(result["restored"] == first);
  CHECK(result["message"] == "um");
  REQUIRE(result.contains("backup"));
  CHECK(f.session.project().name == "um");
  CHECK_FALSE(f.session.isDirty());
  CHECK(f.state("p1.bin") == std::string("one\0\r\n\n", 7));
  CHECK(f.state("p2.bin") == "removed later");
  CHECK_FALSE(fs::exists(f.song / "plugin-state" / "p3.bin"));
  CHECK(files::readText(f.song / "audio" / "vox.wav") == "recorded since");
  CHECK(files::readText(f.repo / "letra.txt") == "staged\n");
  CHECK(f.git(f.repo).requireRaw({"diff", "--cached", "--name-only", "-z"}) == std::string("letra.txt\0", 10));
  CHECK(f.head("%s") == "Restore " + first + ": um");
  CHECK(result["commit"] == f.head("%h"));
  CHECK(f.run("version.list")["unsaved"] == false);

  // The state before is a version like the others.
  const json back = f.run("version.restore", {{"commit", result["backup"]}});
  CHECK_FALSE(back.contains("backup"));  // nothing had changed since
  CHECK(f.session.project().name == "três, sem salvar");
  CHECK(f.state("p3.bin") == "touched");
  CHECK(f.state("p1.bin") == "two");
  CHECK_FALSE(fs::exists(f.song / "plugin-state" / "p2.bin"));

  const json same = f.run("version.restore", {{"commit", back["commit"]}});
  CHECK(same["changed"] == false);
  CHECK(f.run("version.list")["versions"].size() == 5);
  CHECK(f.run("version.restore", {{"commit", second}})["restored"] == second);
  CHECK(f.session.project().name == "dois");
}

TEST_CASE("version.restore keeps the media folder and never hands out an id twice", "[version][commands]") {
  NEEDS_GIT();
  VersionFixture f;
  const auto root = f.temp.path() / "media";
  f.create();
  const std::string first = f.save("before the media folder")["commit"];
  files::createDirectories(root);
  f.session.setMediaRootSource([root] { return root; });
  f.run("project.save");
  const auto media = f.session.mediaDirectory();
  f.run("track.add", {{"name", "Vox"}});
  const std::string track = f.session.project().tracks.back().id;
  f.run("version.restore", {{"commit", first}});
  CHECK(f.session.mediaDirectory() == media);
  f.run("track.add", {{"name", "Outra"}});
  CHECK(f.session.project().tracks.back().id != track);
}

TEST_CASE("version.restore takes only versions of this project", "[version][commands]") {
  NEEDS_GIT();
  VersionFixture f;
  f.makeOuterRepository();
  f.create();
  CHECK(expectError([&] { f.run("version.restore", {{"commit", "HEAD"}}); }).code == errc::notFound);
  f.save("one");
  f.rename("two");
  const std::string head = f.head("%H");
  const std::string trap = files::toUtf8(f.temp.path() / "trap");
  for (const std::string given : {std::string("--all"), "--output=" + trap, std::string("-h"), std::string("HEAD~1"), std::string("nothing"),
                                  std::string("HEAD:project.json"), std::string("../x"), std::string("HEAD --all"), std::string("a\nb")}) {
    INFO(given);
    CHECK(expectError([&] { f.run("version.restore", {{"commit", given}}); }).code == errc::notFound);
  }
  CHECK_FALSE(fs::exists(f.temp.path() / "trap"));
  CHECK(f.head("%H") == head);
  CHECK(f.session.project().name == "two");
  CHECK(f.session.isDirty());

  SECTION("one whose project is damaged is refused before anything changes") {
    write(f.song / "project.json", "{ broken");
    f.git(f.repo).require({"commit", "--quiet", "--all", "--message=broken"});
    const std::string broken = f.head("%h");
    CHECK(expectError([&] { f.run("project.save"); }).code == errc::state);  // it is not what was opened
    f.run("project.save", {{"overwrite", true}});
    f.save("whole again");
    const std::string now = f.head("%H");
    CHECK_THROWS_AS(f.run("version.restore", {{"commit", broken}}), CommandError);
    CHECK(f.head("%H") == now);
    CHECK(f.session.project().name == "two");
  }
}

TEST_CASE("a restore that cannot write puts back what was there", "[version][commands]") {
  NEEDS_GIT();
  VersionFixture f;
  f.create();
  write(f.song / "plugin-state" / "a.bin", "one");
  write(f.song / "plugin-state" / "b.bin", "one");
  f.rename("um");
  const std::string first = f.save("um")["commit"];
  write(f.song / "plugin-state" / "a.bin", "two");
  fs::remove(f.song / "plugin-state" / "b.bin");
  f.rename("dois");
  f.save("dois");
  // A folder where the file has to go.
  files::createDirectories(f.song / "plugin-state" / "b.bin" / "in the way");
  CHECK_THROWS_AS(f.run("version.restore", {{"commit", first}}), CommandError);
  CHECK(f.session.project().name == "dois");
  CHECK(f.state("a.bin") == "two");
  CHECK(parseProject(files::readText(f.song / "project.json")).name == "dois");
}
