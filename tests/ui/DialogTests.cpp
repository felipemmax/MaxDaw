#include <fstream>

#include "UiTestSupport.h"
#include "core/commands/Schema.h"
#include "core/util/AppPaths.h"
#include "core/util/Git.h"

// File > Versions, File > Media folder and ui.showDialog, clicked through the way a human
// does it, with the real commands behind them.

using namespace maxdaw;
using namespace maxdaw::test;

namespace fs = std::filesystem;

namespace {

bool gitIsMissing() {
  try {
    return !Git(fs::temp_directory_path()).run({"--version"}).ok();
  } catch (const CommandError&) {
    return true;
  }
}

struct DialogFixture : WindowFixture {
  fs::path song = folder.path() / files::fromUtf8("Músicas") / files::fromUtf8("Refrão com virada");

  void createSong() { agent("project.new", {{"name", "Refrão"}, {"dir", files::toUtf8(song)}}); }
  void write(const fs::path& file, std::size_t bytes) {
    files::createDirectories(file.parent_path());
    std::ofstream(file, std::ios::binary) << std::string(bytes, 'x');
  }
  juce::ListBox& list(juce::Component& dialog) {
    auto* found = find<juce::ListBox>(dialog);
    REQUIRE(found != nullptr);
    return *found;
  }
  static int rows(juce::ListBox& list) { return list.getListBoxModel()->getNumRows(); }
  void typeMessage(juce::Component& dialog, const juce::String& text) {
    auto* editor = find<juce::TextEditor>(dialog);
    REQUIRE(editor != nullptr);
    editor->setText(text, true);
    waitFor([&] { return button(dialog, "Save version").isEnabled(); });
  }
};

}  // namespace

TEST_CASE("the Versions dialog saves a version and goes back to one", "[ui][versions]") {
  if (gitIsMissing()) SKIP("git is not installed, so versions cannot be tested here");
  DialogFixture f;
  f.createSong();
  auto& dialog = f.openDialog("versions");
  auto& list = f.list(dialog);
  CHECK(f.rows(list) == 0);
  CHECK_FALSE(f.button(dialog, "Save version").isEnabled());  // a version says what is new
  CHECK_FALSE(f.button(dialog, "Restore...").isEnabled());

  f.typeMessage(dialog, juce::String::fromUTF8("Primeira ideia: refrão"));
  f.click(dialog, "Save version");
  f.waitFor([&] { return f.rows(list) == 1; });
  CHECK(f.find<juce::TextEditor>(dialog)->isEmpty());
  CHECK(f.saysSomewhere(dialog, juce::String::fromUTF8("Saved the version \"Primeira ideia: refrão\"")));
  CHECK(f.saysSomewhere(dialog, "Nothing has changed since the last version"));
  // It ran in the background, where the host takes it for an agent's: the window tells it.
  CHECK(std::count(f.done.begin(), f.done.end(), "version.save") == 1);

  // Nothing new: it says so instead of keeping the same thing twice.
  f.typeMessage(dialog, "again");
  f.click(dialog, "Save version");
  f.waitFor([&] { return f.saysSomewhere(dialog, "there is no new one"); });
  CHECK(f.rows(list) == 1);

  // What an agent changes and saves is in the list too.
  f.agent("track.add", {{"name", "Bateria"}});
  f.waitFor([&] { return f.saysSomewhere(dialog, "has changed since the last version"); });
  f.agent("version.save", {{"message", "Bateria"}});
  f.waitFor([&] { return f.rows(list) == 2; });
  f.agent("track.add", {{"name", "Baixo"}});

  // It asks first, and leaves everything alone when the answer is no.
  list.selectRow(1);
  f.click(dialog, "Restore...");
  f.waitFor([&] { return f.saysSomewhere(dialog, "Go back to"); });
  CHECK(f.saysSomewhere(dialog, juce::String::fromUTF8("Primeira ideia: refrão")));
  CHECK(f.saysSomewhere(dialog, "kept as a version first"));
  f.click(dialog, "Cancel");
  f.waitFor([&] { return !f.saysSomewhere(dialog, "Go back to"); });
  CHECK(f.session.project().tracks.size() == 2);

  f.click(dialog, "Restore...");
  f.waitFor([&] { return f.button(dialog, "Restore").isVisible(); });
  f.click(dialog, "Restore");
  f.waitFor([&] { return f.session.project().tracks.empty(); });
  f.waitFor([&] { return f.rows(list) == 4; });  // the two, what was there before, and the restored one
  CHECK(f.saysSomewhere(dialog, "The project is back at"));
  CHECK(f.saysSomewhere(dialog, "What you had before is in the list"));

  // It was the human who opened the project again, so no agent is said to have done it.
  const auto log = f.commandLog();
  CHECK(log.contains("version.restore finished"));
  CHECK(log.indexOf("opened project") == log.lastIndexOf("opened project"));  // the agent's, at the beginning
}

TEST_CASE("choosing another version takes the question back", "[ui][versions]") {
  if (gitIsMissing()) SKIP("git is not installed, so versions cannot be tested here");
  DialogFixture f;
  f.createSong();
  f.agent("version.save", {{"message", "one"}});
  f.agent("track.add");
  f.agent("version.save", {{"message", "two"}});
  auto& dialog = f.openDialog("versions");
  auto& list = f.list(dialog);
  REQUIRE(f.rows(list) == 2);
  list.selectRow(1);
  f.click(dialog, "Restore...");
  f.waitFor([&] { return f.button(dialog, "Restore").isVisible(); });
  list.selectRow(0);
  CHECK_FALSE(f.button(dialog, "Restore").isVisible());
  CHECK(f.session.project().tracks.size() == 1);

  // Another project has other versions.
  f.agent("project.new", {{"name", "Outra"}});
  f.waitFor([&] { return f.rows(list) == 0 && !f.content().isDialogLoading("versions"); });
}

TEST_CASE("the Media dialog moves a project's audio to the media folder and back", "[ui][media]") {
  DialogFixture f;
  f.createSong();
  f.write(f.song / "audio" / "voz.wav", 2 << 20);
  f.write(f.song / "renders" / "mix.wav", 1 << 20);
  auto& dialog = f.openDialog("media");
  CHECK(f.saysSomewhere(dialog, "Audio 2 MB,  exports 1 MB"));
  CHECK(f.saysSomewhere(dialog, "each project keeps its audio in its own folder"));
  CHECK_FALSE(f.button(dialog, "Move this project's audio there").isVisible());
  CHECK_FALSE(f.button(dialog, "Keep audio in the project folders").isVisible());
  CHECK(f.rows(f.list(dialog)) > 0);

  const fs::path media = f.folder.path() / files::fromUtf8("Mídia");
  f.agent("media.set", {{"root", files::toUtf8(media)}});
  static_cast<ui::ToolContent&>(dynamic_cast<ui::ToolContent&>(dialog)).refresh();
  f.waitFor([&] { return f.button(dialog, "Move this project's audio there").isVisible(); });
  CHECK(f.saysSomewhere(dialog, "3 MB of this project are not in the media folder yet"));

  f.click(dialog, "Move this project's audio there");
  f.waitFor([&] { return f.saysSomewhere(dialog, "Moved 2 files (3 MB) to the media folder"); });
  CHECK(fs::is_regular_file(f.session.mediaDirectory() / "audio" / "voz.wav"));
  CHECK(f.session.mediaDirectory().parent_path() == media);
  CHECK_FALSE(fs::exists(f.song / "audio" / "voz.wav"));
  f.waitFor([&] { return !f.button(dialog, "Move this project's audio there").isVisible(); });

  f.waitFor([&] { return f.button(dialog, "Keep audio in the project folders").isEnabled(); });
  f.click(dialog, "Keep audio in the project folders");
  f.waitFor([&] { return f.button(dialog, "Move this project's audio there").isVisible(); });
  CHECK(media::configuredRoot().path.empty());
  f.click(dialog, "Move this project's audio there");
  f.waitFor([&] { return fs::exists(f.song / "audio" / "voz.wav") && f.saysSomewhere(dialog, "Moved 2 files"); });
  CHECK(f.saysSomewhere(dialog, "to the project's own folder"));
}

TEST_CASE("the Media dialog says that a media folder is missing, and that the environment chose it", "[ui][media]") {
  DialogFixture f;
  f.createSong();
  const fs::path media = f.folder.path() / "gone";
  f.agent("media.set", {{"root", files::toUtf8(media)}});
  fs::remove_all(media);
  auto& dialog = f.openDialog("media");
  CHECK(f.saysSomewhere(dialog, "Not there now"));
  CHECK(f.saysSomewhere(dialog, "is not there: its audio is silent"));
  CHECK(f.button(dialog, "Choose folder...").isEnabled());
  CHECK_FALSE(f.button(dialog, "Show folder").isEnabled());

  struct FromEnvironment {
    explicit FromEnvironment(const std::string& path) { set(path); }
    ~FromEnvironment() { set(""); }
    static void set(const std::string& path) {
#if JUCE_WINDOWS
      _putenv_s("MAXDAW_MEDIA_DIR", path.c_str());
#endif
    }
  } environment(f.folder.utf8());
  dynamic_cast<ui::ToolContent&>(dialog).refresh();
  f.waitFor([&] { return f.saysSomewhere(dialog, "MAXDAW_MEDIA_DIR"); });
  CHECK_FALSE(f.button(dialog, "Choose folder...").isEnabled());
  CHECK_FALSE(f.button(dialog, "Keep audio in the project folders").isVisible());
}

TEST_CASE("ui.showDialog opens a dialog with its data, and closes it", "[ui]") {
  DialogFixture f;
  f.createSong();
  for (const char* name : {"export", "versions", "media", "devices", "plugins", "log"}) {
    INFO(name);
    const json shown = f.agent("ui.showDialog", {{"dialog", name}});
    CHECK(shown == json{{"dialog", name}, {"windowVisible", false}});
    REQUIRE(f.content().screenshotTarget("dialog", {}) != nullptr);
    // Nobody has shown the window, so its dialog must not pop up either.
    CHECK_FALSE(f.content().screenshotTarget("dialog", {})->isShowing());
    f.agent("ui.showDialog", {{"dialog", name}, {"close", true}});
    f.waitFor([&] { return f.content().screenshotTarget("dialog", {}) == nullptr; });
  }
}

TEST_CASE("the window's title follows a save that nobody announced", "[ui]") {
  DialogFixture f;
  f.createSong();
  f.waitFor([&] { return f.title() == juce::String::fromUTF8("MaxDaw - Refrão"); });
  f.agent("track.add");
  f.waitFor([&] { return f.title() == juce::String::fromUTF8("MaxDaw - Refrão *"); });
  f.agent("project.save");
  f.waitFor([&] { return f.title() == juce::String::fromUTF8("MaxDaw - Refrão"); });
}

TEST_CASE("media that an agent moves is announced as that, not as an edit", "[ui][media]") {
  DialogFixture f;
  f.createSong();
  juce::File wav(ui::toJuce(files::toUtf8(f.folder.path() / "take.wav")));
  {
    std::unique_ptr<juce::OutputStream> stream = wav.createOutputStream();
    auto writer = juce::WavAudioFormat().createWriterFor(
        stream, juce::AudioFormatWriterOptions().withSampleRate(48000).withNumChannels(1).withBitsPerSample(16));
    REQUIRE(writer != nullptr);
    juce::AudioBuffer<float> silence(1, 4800);
    silence.clear();
    writer->writeFromAudioSampleBuffer(silence, 0, silence.getNumSamples());
  }
  const std::string track = f.agent("track.add").at("id").get<std::string>();
  f.agent("audio.import", {{"file", files::toUtf8(f.folder.path() / "take.wav")}, {"track", track}, {"start", 0}});
  f.agent("media.set", {{"root", files::toUtf8(f.folder.path() / "media")}});
  f.agent("media.move");
  const auto log = f.commandLog();
  CHECK(log.contains("this project's audio is now kept in"));
  // The import is named once, by the import.
  CHECK(log.indexOf("Import") == log.lastIndexOf("Import"));
}

TEST_CASE("the command runner knows how far its workers are, and cleans up after them", "[ui]") {
  DialogFixture f;
  std::atomic<bool> release{false};
  CommandSpec spec;
  spec.name = "test.slow";
  spec.summary = "Waits";
  spec.params = schema::none();
  spec.thread = CommandThread::Worker;
  f.registry.add(std::move(spec), [&](CommandContext& context, const json&) -> json {
    context.progress(0.25, "a quarter");
    while (!release) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    throw CommandError(errc::state, "It did not work", "Try again.");
  });
  CommandContext context(f.session, f.registry, &f.engine);
  ui::CommandRunner runner(UiContext{f.session, f.registry, context, f.engine, {}});

  juce::String failure;
  runner.runAsync("test.slow", json::object(), [&](std::optional<json> result, juce::String error) {
    CHECK_FALSE(result.has_value());
    CHECK_FALSE(runner.work("test.slow"));  // over, for whoever asks from here
    failure = error;
  });
  CHECK(runner.hasActiveWorker());
  f.waitFor([&] { return runner.work("test.slow") && runner.work("test.slow")->message == "a quarter"; });
  CHECK(runner.work("test.slow")->fraction == 0.25);
  CHECK_FALSE(runner.work("media.move"));
  release = true;
  f.waitFor([&] { return failure.isNotEmpty(); });
  CHECK_FALSE(runner.hasActiveWorker());
  CHECK(failure == "E_STATE: It did not work  (Try again.)");
  CHECK(ui::CommandRunner::plainFailure(failure) == "It did not work\nTry again.");
  CHECK(ui::CommandRunner::plainFailure("something else") == "something else");
  CHECK(ui::CommandRunner::plainFailure("E_IO: No room  (Nothing was deleted. Run media.move again when it is solved.)") ==
        "No room\nNothing was deleted. Try again when it is solved.");
  CHECK(ui::CommandRunner::plainFailure("E_STATE: Busy  (Run media.move again; or wait)") == "Busy\nTry again; or wait");
  CHECK(runner.log().back().error);

  // A query is nobody's news.
  const std::size_t said = runner.log().size();
  bool answered = false;
  runner.queryAsync("test.slow", json::object(), [&](std::optional<json>, juce::String) { answered = true; });
  CHECK_FALSE(runner.hasActiveWorker());
  CHECK_FALSE(runner.work("test.slow"));
  f.waitFor([&] { return answered; });
  CHECK(runner.log().size() == said);
}

TEST_CASE("sizes and times read the way people say them", "[ui]") {
  CHECK(ui::formatSize(0) == "0 MB");
  CHECK(ui::formatSize(0.2) == "less than 1 MB");
  CHECK(ui::formatSize(312.4) == "312 MB");
  CHECK(ui::formatSize(1536) == "1.5 GB");
  CHECK(ui::formatSize(1.5 * 1024 * 1024) == "1.5 TB");
  const auto now = juce::Time::getCurrentTime();
  CHECK(ui::formatWhen(now.toISO8601(true)).startsWith("Today "));
  CHECK(ui::formatWhen((now - juce::RelativeTime::days(1)).toISO8601(true)).startsWith("Yesterday "));
  CHECK(ui::formatWhen("2020-07-04T18:05:00-03:00").endsWith("Jul 2020"));
  CHECK(ui::formatWhen("nonsense").isEmpty());
}
