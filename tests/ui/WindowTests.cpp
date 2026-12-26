#include <fstream>

#include "UiTestSupport.h"
#include "core/commands/Schema.h"
#include "ui/arrange/ClipCanvas.h"
#include "ui/arrange/TrackHeader.h"
#include "ui/mixer/MixerStrip.h"

// The window itself: what it asks before anything is lost, and how it behaves around an
// audio export, its own or somebody else's.

using namespace maxdaw;
using namespace maxdaw::test;

namespace fs = std::filesystem;

namespace {

struct ShellFixture : WindowFixture {
  fs::path song = folder.path() / files::fromUtf8("Músicas") / files::fromUtf8("Refrão");
  std::string track;

  explicit ShellFixture(bool closeEndsHost = true) : WindowFixture(closeEndsHost) {
    agent("project.new", {{"name", "Refrão"}, {"dir", files::toUtf8(song)}});
  }

  // `bars` of a built-in synth, so that a render of it takes as long as a test needs.
  void compose(int bars) {
    track = agent("track.add", {{"name", "Pad"}}).at("id").get<std::string>();
    agent("track.setInstrument", {{"track", track}, {"instrument", "Warm Pad"}});
    const auto clip = agent("clip.write", {{"track", track}, {"notes", "[D3 F3 A3]:w"}}).at("clip").get<std::string>();
    for (int written = 1; written < bars;) {
      const int more = std::min(999, bars - written);
      agent("clip.duplicate", {{"clip", clip}, {"start", written * 4}, {"count", more}});
      written += more;
    }
    agent("project.save");
  }

  const RenderService& renderer() { return *engine.renderer(); }
  std::string card() { return content().exportCard(); }
  void waitForCard(const std::string& name) {
    INFO("card " << name);
    waitFor([&] { return card() == name; });
  }
  void exportFromDialog() { click(openDialog("export"), "Export"); }
  ui::ExportOverlay& overlay() { return *find<ui::ExportOverlay>(content()); }
  void answerChooserWith(const fs::path& path) {
    content().chooserForTests = [path](const juce::String&, const std::function<void(const juce::File&)>& chosen) {
      chosen(juce::File(ui::toJuce(files::toUtf8(path))));
    };
  }
  json onDisk(const fs::path& directory) { return json::parse(files::readText(directory / "project.json")); }

  // host.quit belongs to the host.
  void addQuitCommand() {
    CommandSpec spec;
    spec.name = "host.quit";
    spec.summary = "Ends the host";
    spec.params = schema::object({schema::boolean("discard", "Drop unsaved changes")});
    registry.add(std::move(spec), [this](CommandContext&, const json& params) -> json {
      REQUIRE(params.at("discard") == true);
      ++quits;
      return json::object();
    });
  }
  int quits = 0;
};

// A tenth of a second of sound.
fs::path writeTake(const fs::path& file) {
  std::unique_ptr<juce::OutputStream> stream = juce::File(ui::toJuce(files::toUtf8(file))).createOutputStream();
  auto writer = juce::WavAudioFormat().createWriterFor(
      stream, juce::AudioFormatWriterOptions().withSampleRate(48000).withNumChannels(1).withBitsPerSample(16));
  REQUIRE(writer != nullptr);
  juce::AudioBuffer<float> sound(1, 4800);
  for (int i = 0; i < sound.getNumSamples(); ++i) sound.setSample(0, i, static_cast<float>(i % 100) * 0.005f);
  writer->writeFromAudioSampleBuffer(sound, 0, sound.getNumSamples());
  return file;
}

// Bars of music, by how long their export takes.
constexpr int kAMoment = 60;    // long enough to be seen under way
constexpr int kAWhile = 240;    // seconds: time to do something meanwhile
constexpr int kForever = 1800;  // an hour of music: it is cancelled when it has been looked at

}  // namespace

TEST_CASE("closing a window whose host goes on asks about unsaved changes too", "[ui][close]") {
  ShellFixture f(/*closeEndsHost=*/false);
  f.content().requestClose();
  CHECK(f.closed == 1);  // nothing to ask
  CHECK(f.message() == nullptr);

  f.agent("track.add", {{"name", "Bateria"}});
  f.content().requestClose();
  auto text = f.answer("Unsaved changes", "Cancel");
  CHECK(text.contains(juce::String::fromUTF8("'Refrão' has unsaved changes")));
  CHECK(text.contains("in the background"));
  CHECK(f.closed == 1);

  f.content().requestClose();
  f.answer("Unsaved changes", "Close without saving");
  f.waitFor([&] { return f.closed == 2; });
  CHECK(f.session.isDirty());
  CHECK(f.onDisk(f.song).at("tracks").empty());

  f.content().requestClose();
  f.answer("Unsaved changes", "Save");
  f.waitFor([&] { return f.closed == 3; });
  CHECK_FALSE(f.session.isDirty());
  CHECK(f.onDisk(f.song).at("tracks").size() == 1);
}

TEST_CASE("closing the window of a host that ends with it can drop the changes", "[ui][close]") {
  ShellFixture f;
  f.agent("track.add");
  f.content().requestClose();
  const auto text = f.answer("Unsaved changes", "Don't save");
  CHECK_FALSE(text.contains("background"));
  f.waitFor([&] { return f.closed == 1; });
}

TEST_CASE("a log-off waits for unsaved changes that a human could have seen", "[ui][close]") {
  ShellFixture f(/*closeEndsHost=*/false);
  f.addQuitCommand();
  f.agent("track.add");
  CHECK_FALSE(deferQuit(f.window()));  // a window made for a screenshot: there is nobody to ask

  f.window().setVisible(true);
  f.window().setVisible(false);
  REQUIRE(deferQuit(f.window()));
  CHECK(f.window().isVisible());
  f.waitFor([&] { return f.message() != nullptr; });
  auto* question = f.message();
  // Windows asks more than once.
  CHECK(deferQuit(f.window()));
  CHECK(f.message() == question);
  CHECK(juce::ModalComponentManager::getInstance()->getNumModalComponents() == 1);
  f.answer("Unsaved changes", "Cancel");
  CHECK(f.quits == 0);

  // The question about closing the window is another one: this one ends the host.
  f.content().requestClose();
  f.waitFor([&] { return f.message() != nullptr; });
  REQUIRE(deferQuit(f.window()));
  f.waitFor([&] { return juce::ModalComponentManager::getInstance()->getNumModalComponents() == 1; });
  CHECK(f.answer("Unsaved changes", "Don't save").contains("quitting"));
  f.waitFor([&] { return f.quits == 1; });
  CHECK(f.closed == 0);

  f.agent("project.save");
  CHECK_FALSE(deferQuit(f.window()));
}

TEST_CASE("a log-off asks its question in front of an export's result", "[ui][close][export]") {
  ShellFixture f;
  f.addQuitCommand();
  f.compose(1);
  f.window().setVisible(true);
  f.exportFromDialog();
  f.waitForCard("finished");
  CHECK_FALSE(deferQuit(f.window()));  // all is saved
  f.agent("track.add");
  REQUIRE(deferQuit(f.window()));
  CHECK(f.card().empty());
  f.answer("Unsaved changes", "Save");
  f.waitFor([&] { return f.quits == 1; });
  CHECK(f.onDisk(f.song).at("tracks").size() == 2);
}

TEST_CASE("a log-off waits for the human's export, also when all is saved", "[ui][close][export]") {
  ShellFixture f;
  f.addQuitCommand();
  f.compose(kForever);
  f.window().setVisible(true);
  auto& dialog = f.openDialog("export");
  // Somebody else's is not the human's to lose.
  const auto agent = f.startAgent("render", {{"file", files::toUtf8(f.folder.path() / "agent.wav")}});
  f.waitFor([&] { return f.renderer().exportStatus().active; });
  CHECK_FALSE(deferQuit(f.window()));

  f.click(dialog, "Export");
  f.waitForCard("waiting");
  CHECK(deferQuit(f.window()));
  f.engine.renderer()->cancelExport();  // the agent's
  f.waitForCard("running");
  f.window().setVisible(false);
  CHECK(deferQuit(f.window()));
  CHECK(f.window().isVisible());
  CHECK(f.message() == nullptr);  // the card says what there is to say
  CHECK(f.card() == "running");
  CHECK_FALSE(f.renderer().exportStatus().cancelling);

  f.click(f.overlay(), "Cancel");
  f.waitForCard("");
  CHECK_FALSE(deferQuit(f.window()));
  CHECK(f.quits == 0);
}

TEST_CASE("the result of the human's export is shown although another was waiting", "[ui][export]") {
  ShellFixture f;
  f.compose(kAMoment);
  f.exportFromDialog();
  f.waitForCard("running");
  const auto agent = f.startAgent("render", {{"file", files::toUtf8(f.folder.path() / "agent.wav")}});
  f.waitFor([&] { return agent->ended.load(); });
  CHECK(agent->result.has_value());
  f.waitForCard("finished");
  CHECK(f.renderer().exportStatus().byKind == "agent");  // the newest export is the other one
  f.overlay().dismiss();
  CHECK(f.card().empty());
  CHECK(f.commandLog().contains("exported agent.wav"));
}

TEST_CASE("the human's export has the window while it waits for an analysis", "[ui][export]") {
  ShellFixture f;
  f.compose(kAWhile);
  const auto analysis = f.startAgent("analyze", {{"track", f.track}});
  f.waitFor([&] { return analysis->working.load(); });
  f.exportFromDialog();
  f.waitForCard("waiting");
  CHECK(f.title().startsWith("Waiting to export - "));
  CHECK_FALSE(f.renderer().exportStatus().active);
  // Agents can still change the project, so the card promises nothing else.
  CHECK_FALSE(f.overlay().footnote().contains("locked"));
  f.agent("track.set", {{"id", f.track}, {"pan", 0.5}});
  f.agent("project.save");
  CHECK(f.button(f.overlay(), "Cancel").isEnabled());

  // Locked like during the export itself: for the human, not for agents.
  f.menu("Track", "Add track");
  CHECK(f.session.project().tracks.size() == 1);
  f.content().requestClose();
  CHECK(f.closed == 0);
  CHECK_FALSE(f.content().showDialog("media"));

  f.click(f.overlay(), "Cancel");
  f.waitForCard("");
  CHECK_FALSE(analysis->ended.load());
  f.content().requestClose();
  CHECK(f.closed == 1);
}

TEST_CASE("Cancel stops the human's waiting export, not the one it waits for", "[ui][export]") {
  ShellFixture f;
  f.compose(kForever);
  auto& dialog = f.openDialog("export");
  const auto agent = f.startAgent("render", {{"file", files::toUtf8(f.folder.path() / "agent.wav")}});
  f.waitFor([&] { return f.renderer().exportStatus().active; });
  f.click(dialog, "Export");  // in the moment in which the agent's is not on the screen yet
  f.waitForCard("waiting");
  f.click(f.overlay(), "Cancel");
  f.waitForCard("running");
  CHECK(f.overlay().footnote().contains("locked"));
  CHECK_FALSE(f.renderer().exportStatus().cancelling);
  CHECK_FALSE(agent->ended.load());
  f.click(f.overlay(), "Cancel");
  f.waitForCard("");
  f.waitFor([&] { return agent->ended.load(); });
  CHECK(agent->failure.starts_with("E_CANCELLED"));
}

TEST_CASE("a control moved when an export has just begun goes back to what the project has", "[ui][export]") {
  ShellFixture f;
  f.compose(kForever);
  auto* strip = f.find<ui::MixerStrip>(f.content(), [&](ui::MixerStrip& each) { return each.id() == f.track; });
  auto* master = f.find<ui::MixerStrip>(f.content(), [](ui::MixerStrip& each) { return each.isMaster(); });
  auto* header = f.find<ui::TrackHeader>(f.content());
  REQUIRE((strip != nullptr && master != nullptr && header != nullptr));
  std::vector<juce::Slider*> sliders;
  for (juce::Component* owner : {static_cast<juce::Component*>(strip), static_cast<juce::Component*>(master), static_cast<juce::Component*>(header)})
    for (auto* child : owner->getChildren())
      if (auto* slider = dynamic_cast<juce::Slider*>(child); slider != nullptr && slider->isVisible()) sliders.push_back(slider);
  REQUIRE(sliders.size() == 5);  // pan and volume twice, and the master
  std::vector<double> before;
  for (auto* slider : sliders) before.push_back(slider->getValue());

  const auto agent = f.startAgent("render");
  f.waitFor([&] { return f.renderer().exportStatus().active; });
  CHECK(f.card().empty());  // too early for the card
  for (std::size_t i = 0; i < sliders.size(); ++i) {
    INFO(i);
    sliders[i]->setValue(sliders[i]->getMinimum() + 0.2 * sliders[i]->getRange().getLength(), juce::sendNotificationSync);
    CHECK(sliders[i]->getValue() == before[i]);
    // In a drag the mouse still holds it when it is refused: then the end of the drag does it.
    sliders[i]->setValue(sliders[i]->getMinimum() + 0.2 * sliders[i]->getRange().getLength(), juce::dontSendNotification);
    sliders[i]->onDragStart();
    sliders[i]->onDragEnd();
    CHECK(sliders[i]->getValue() == before[i]);
  }
  CHECK_FALSE(f.session.isDirty());
  // And the card says why, without waiting for its moment.
  f.waitForCard("running");
  CHECK(f.renderer().exportStatus().elapsedSec < 0.6);
  f.engine.renderer()->cancelExport();
  f.waitForCard("");
}

TEST_CASE("a file chosen while somebody exports is not lost without a word", "[ui][export]") {
  ShellFixture f;
  f.compose(kForever);
  std::ofstream(f.folder.path() / "riff.mid", std::ios::binary) << "x";
  // The export begins while the chooser is open: its window is the system's, so nothing holds it back.
  std::unique_ptr<WindowFixture::Client> agent;
  const auto chooseDuringExport = [&](const fs::path& path) {
    f.content().chooserForTests = [&, path](const juce::String&, const std::function<void(const juce::File&)>& chosen) {
      agent = f.startAgent("render");
      f.waitFor([&] { return f.renderer().exportStatus().active; });
      chosen(juce::File(ui::toJuce(files::toUtf8(path))));
    };
  };
  const auto endExport = [&] {
    // Nothing comes in front of the card, where it could not be clicked.
    f.waitFor([round = 0]() mutable { return ++round > 20; });
    CHECK(f.message() == nullptr);
    CHECK(f.card() == "running");
    f.engine.renderer()->cancelExport();
    f.waitFor([&] { return agent->ended.load(); });
  };
  for (const char* item : {"Import MIDI file...", "Import audio file..."}) {
    INFO(item);
    chooseDuringExport(f.folder.path() / "riff.mid");
    f.menu("File", item);
    endExport();
    const auto text = f.answer("'riff.mid' was not imported", "OK");
    CHECK(text.contains("An audio export was running"));
    CHECK_FALSE(text.contains("render."));
    CHECK_FALSE(text.contains("E_"));
    f.waitForCard("");
  }
  chooseDuringExport(f.song);
  f.menu("File", "Open project...");
  endExport();
  const auto text = f.answer("The project was not opened", "OK");
  CHECK(text.contains("An audio export was running"));
  CHECK_FALSE(text.contains("render."));
}

TEST_CASE("files dropped on the arrangement that do not come in are named", "[ui][export]") {
  ShellFixture f;
  f.compose(kForever);
  auto& canvas = *f.find<ui::ClipCanvas>(f.content());
  const auto drop = [&](std::initializer_list<const char*> names) {
    juce::StringArray paths;
    for (const char* name : names) paths.add(ui::toJuce(files::toUtf8(f.folder.path() / files::fromUtf8(name))));
    canvas.filesDropped(paths, 40, 10);
  };
  for (const char* name : {"refrão.mid", "voz.wav", "baixo.wav"})
    std::ofstream(f.folder.path() / files::fromUtf8(name), std::ios::binary) << "x";
  drop({"refrão.mid"});
  CHECK_FALSE(f.answer(juce::String::fromUTF8("'refrão.mid' was not imported"), "OK").contains("E_"));
  drop({"voz.wav", "refrão.mid", "baixo.wav"});
  f.answer("'voz.wav' and 2 more were not imported", "OK");

  // In the first moments of somebody's export, when its card is not there yet.
  const auto agent = f.startAgent("render");
  f.waitFor([&] { return f.renderer().exportStatus().active; });
  CHECK(f.card().empty());
  drop({"voz.wav"});
  f.waitForCard("running");
  CHECK(f.message() == nullptr);
  f.engine.renderer()->cancelExport();
  CHECK(f.answer("'voz.wav' was not imported", "OK").contains("An audio export was running"));
}

TEST_CASE("the export dialog offers what a format can do, and speaks plainly when it fails", "[ui][export]") {
  ShellFixture f;
  f.compose(1);
  auto& dialog = f.openDialog("export");
  const auto combo = [&](const juce::String& item) {
    return f.find<juce::ComboBox>(dialog, [&](juce::ComboBox& each) {
      for (int i = 0; i < each.getNumItems(); ++i)
        if (each.getItemText(i) == item) return true;
      return false;
    });
  };
  auto& format = *combo("flac");
  auto& depth = *combo("32");
  depth.setSelectedId(32, juce::sendNotificationSync);
  format.setText("flac", juce::sendNotificationSync);
  CHECK(depth.getSelectedId() == 24);
  CHECK_FALSE(depth.isItemEnabled(32));
  format.setText("wav", juce::sendNotificationSync);
  CHECK(depth.isItemEnabled(32));

  auto& results = *f.find<juce::TextEditor>(dialog, [](juce::TextEditor& each) { return each.isMultiLine(); });
  auto& file = *f.find<juce::TextEditor>(dialog, [](juce::TextEditor& each) { return each.getTooltip().startsWith("Output file"); });
  file.setText(ui::toJuce(files::toUtf8(f.song / "project.json" / "mix.wav")));
  f.click(dialog, "Export");
  f.waitFor([&] { return results.getText().startsWith("Nothing was exported."); });
  CHECK_FALSE(results.getText().contains("E_"));
  f.waitForCard("failed");
}

TEST_CASE("an export without a file yet leaves no hole for its name", "[ui][export]") {
  ShellFixture f;
  f.compose(kAWhile);
  auto& dialog = f.openDialog("export");
  auto& file = *f.find<juce::TextEditor>(dialog, [](juce::TextEditor& each) { return each.getTooltip().startsWith("Output file"); });
  constexpr int kNameAndFolder = 20 + 18;

  // Waiting: it gets its file when its turn comes, unless the human chose one.
  const auto analysis = f.startAgent("analyze", {{"track", f.track}});
  f.waitFor([&] { return analysis->working.load(); });
  const auto heightOfWaiting = [&] {
    f.click(dialog, "Export");
    f.waitForCard("waiting");
    const int height = f.overlay().cardArea().getHeight();
    f.click(f.overlay(), "Cancel");
    f.waitForCard("");
    f.waitFor([&] { return f.button(dialog, "Export").isEnabled(); });
    return height;
  };
  const int unnamed = heightOfWaiting();
  file.setText(ui::toJuce(files::toUtf8(f.folder.path() / "mix.wav")));
  CHECK(heightOfWaiting() - unnamed == kNameAndFolder + 14);
  f.waitFor([&] { return analysis->ended.load(); });

  // Failed: refused before it had one.
  file.setText({});
  const fs::path drive = f.folder.path() / "drive";
  f.agent("media.set", {{"root", files::toUtf8(drive)}});
  f.agent("project.save");
  f.waitFor([&] {
    std::error_code ec;
    fs::remove_all(drive, ec);
    return !fs::exists(drive, ec);
  });
  f.click(dialog, "Export");
  f.waitForCard("failed");
  CHECK(f.overlay().cardArea().getHeight() < 200);

  // What to do about it, for somebody who does not type commands.
  f.overlay().dismiss();
  auto& results = *f.find<juce::TextEditor>(dialog, [](juce::TextEditor& each) { return each.isMultiLine(); });
  INFO(results.getText());
  CHECK(results.getText().contains("choose another folder: File > Media folder..."));
  CHECK_FALSE(results.getText().contains("media."));
}

TEST_CASE("the project's name gains and loses its star everywhere", "[ui]") {
  ShellFixture f;
  const auto shownInBar = [&](const char* text) {
    return f.find<juce::Label>(f.content(), [&](juce::Label& label) { return label.getText() == juce::String::fromUTF8(text); }) != nullptr;
  };
  const std::string picture = files::toUtf8(f.folder.path() / "window.png");
  // A picture taken at once is right too.
  f.agent("ui.screenshot", {{"file", picture}});
  CHECK(shownInBar("Refrão"));
  f.agent("comment.add", {{"message", "mais alto"}});
  f.agent("ui.screenshot", {{"file", picture}});
  CHECK(shownInBar("Refrão *"));
  f.agent("project.save");
  f.agent("ui.screenshot", {{"file", picture}});
  CHECK(shownInBar("Refrão"));
  f.agent("track.add");
  f.agent("ui.screenshot", {{"file", picture}});
  CHECK(shownInBar("Refrão *"));
  f.agent("project.undo");
  f.agent("ui.screenshot", {{"file", picture}});
  CHECK(shownInBar("Refrão"));
}

TEST_CASE("saving over what something else wrote is the human's decision", "[ui][save]") {
  ShellFixture f;
  const auto writeFromOutside = [&](const char* name) {
    json project = f.onDisk(f.song);
    project["key"] = name;
    files::writeTextAtomic(f.song / "project.json", project.dump(2));
  };
  f.agent("track.add", {{"name", "Minha"}});
  writeFromOutside("D minor");
  f.menu("File", "Save project");
  auto text = f.answer("The project on disk has changed", "Cancel");
  CHECK_FALSE(text.contains("overwrite"));
  CHECK(f.session.isDirty());
  CHECK(f.onDisk(f.song).at("key") == "D minor");

  f.menu("File", "Save project");
  f.answer("The project on disk has changed", "Replace it");
  f.waitFor([&] { return !f.session.isDirty(); });
  CHECK(f.onDisk(f.song).at("tracks").size() == 1);
  CHECK_FALSE(f.onDisk(f.song).contains("key"));

  f.agent("track.add", {{"name", "Outra"}});
  writeFromOutside("G major");
  // Closing: reloading is a reason to look at the project again, not to go.
  f.content().requestClose();
  f.answer("Unsaved changes", "Save");
  f.answer("The project on disk has changed", "Reload it");
  f.waitFor([&] { return f.session.project().key == "G major"; });
  CHECK(f.session.project().tracks.size() == 1);
  CHECK(f.closed == 0);
}

TEST_CASE("saving into the folder of another project asks before it replaces that one", "[ui][save]") {
  ShellFixture f;
  const fs::path other = f.folder.path() / "songs" / "Victim";
  f.agent("project.save");
  f.agent("project.new", {{"name", "Precious"}, {"dir", files::toUtf8(other)}});
  f.agent("project.open", {{"dir", files::toUtf8(f.song)}});

  f.answerChooserWith(other);
  f.menu("File", "Save project as...");
  const auto text = f.answer("Replace a project?", "Cancel");
  CHECK(text.contains("'Precious'"));
  CHECK(f.onDisk(other).at("name") == "Precious");
  CHECK(fs::equivalent(f.session.directory(), f.song));

  f.menu("File", "Save project as...");
  f.answer("Replace a project?", "Replace it");
  f.waitFor([&] { return fs::equivalent(f.session.directory(), other); });
  CHECK(f.onDisk(other).at("name") == "Refrão");

  // Into its own folder it is an ordinary save.
  f.menu("File", "Save project as...");
  CHECK(f.message() == nullptr);
}

TEST_CASE("the window says once what could not be written next to the project", "[ui][save]") {
  ShellFixture f;
  // In the way of the launcher, which every save looks after.
  const auto block = [&](const char* name) {
    fs::remove(f.song / name);
    files::createDirectories(f.song / (std::string(name) + ".tmp") / "in the way");
  };
  block(".gitignore");
  f.menu("File", "Save project");
  const auto text = f.answer("Saved, with a problem", "OK");
  CHECK(text.contains(ui::toJuce(files::toUtf8(f.song))));
  CHECK(text.contains(".gitignore: "));
  CHECK_FALSE(text.contains("audio files"));
  // Saved it is, and the next save has nothing new to say.
  CHECK_FALSE(f.session.isDirty());
  f.menu("File", "Save project");
  CHECK(f.message() == nullptr);

  // Another one is news, and only that one.
  block(".gitattributes");
  f.menu("File", "Save project");
  const auto second = f.answer("Saved, with a problem", "OK");
  CHECK(second.contains(".gitattributes: "));
  CHECK_FALSE(second.contains(".gitignore: "));

  // An agent's save does not stop the human for it.
  showAgentResult(f.window(), f.agent("project.save"));
  CHECK(f.message() == nullptr);
  CHECK(f.commandLog().contains("saved, with a problem: .gitignore: "));
}

TEST_CASE("the window tells the host what the human saved", "[ui][save]") {
  ShellFixture f;
  const auto saves = [&] { return std::count(f.done.begin(), f.done.end(), "project.save"); };
  f.agent("project.save");
  CHECK(saves() == 0);
  f.menu("File", "Save project");
  CHECK(saves() == 1);
}

TEST_CASE("the window tells the host that the human listens", "[ui]") {
  ShellFixture f;
  const auto plays = [&] { return std::count(f.done.begin(), f.done.end(), "transport.play"); };
  f.agent("transport.play");
  f.agent("transport.stop");
  CHECK(plays() == 0);
  f.click(f.content(), "Play / stop (Space)");
  f.waitFor([&] { return plays() == 1; });
  f.agent("transport.stop");
}

TEST_CASE("a project that an agent saves is announced with the name of its folder", "[ui][save]") {
  ShellFixture f;
  f.agent("project.new");
  f.agent("track.add", {{"name", "Violão"}});
  f.agent("project.save", {{"dir", files::toUtf8(f.folder.path() / files::fromUtf8("Minha Idéia"))}});
  f.waitFor([&] { return f.title() == juce::String::fromUTF8("MaxDaw - Minha Idéia"); });
  const auto log = f.commandLog();
  CHECK(log.contains(juce::String::fromUTF8("the project is now called 'Minha Idéia'")));
  // The track is announced once, by the edit.
  CHECK(log.indexOf(juce::String::fromUTF8("Violão")) == log.lastIndexOf(juce::String::fromUTF8("Violão")));
}

TEST_CASE("opening a project says which of its recordings are not there", "[ui][open]") {
  ShellFixture f;
  f.compose(1);
  const auto lose = [&](const char* name) {
    f.agent("audio.import", {{"file", files::toUtf8(writeTake(f.folder.path() / name))}, {"track", f.track}, {"start", 0}});
    f.agent("project.save");
    const fs::path recording = f.session.resolvePath(std::string("audio/") + name);
    f.agent("project.new");  // an open project keeps its files open
    // The window may still be reading one for its waveform.
    f.waitFor([&] {
      std::error_code ec;
      return fs::remove(recording, ec);
    });
  };
  lose("voz.wav");
  const char* title = "Some sounds are missing";

  // Opened here.
  f.window().setVisible(true);
  f.answerChooserWith(f.song);
  f.menu("File", "Open project...");
  CHECK(f.answer(title, "OK").contains("audio/voz.wav"));
  std::this_thread::sleep_for(std::chrono::milliseconds(600));
  f.waitFor([] { return true; });
  CHECK(f.message() == nullptr);  // once
  f.menu("File", "Reload from disk");
  CHECK(f.answer(title, "OK").contains("audio/voz.wav"));

  // By an agent that goes on in this window: in the status line.
  f.agent("project.new");
  f.agent("project.open", {{"dir", files::toUtf8(f.song)}});
  f.waitFor([&] { return f.commandLog().contains("sounds are missing: 1 clip is silent: audio/voz.wav"); });
  CHECK(f.message() == nullptr);

  // By a double-click, which comes from outside, and first opens and then shows the window.
  f.window().setVisible(false);
  f.agent("project.new");
  f.agent("project.open", {{"dir", files::toUtf8(f.song)}});
  std::this_thread::sleep_for(std::chrono::milliseconds(600));
  f.waitFor([] { return true; });
  CHECK(f.message() == nullptr);
  f.session.setHeldByHuman(true);
  f.window().setVisible(true);
  CHECK(f.answer(title, "OK").contains("audio/voz.wav"));
}

TEST_CASE("a copy without all of its audio says so", "[ui][save]") {
  ShellFixture f;
  const auto importTake = [&](const char* name) {
    f.agent("audio.import", {{"file", files::toUtf8(writeTake(f.folder.path() / name))}, {"track", f.track}, {"start", 0}});
  };
  f.compose(1);
  const fs::path first = f.folder.path() / "drive1";
  const fs::path second = f.folder.path() / "drive2";
  f.agent("media.set", {{"root", files::toUtf8(first)}});
  importTake("voz.wav");
  f.agent("project.save");
  const fs::path voice = f.session.resolvePath("audio/voz.wav");

  // Somebody deleted the file: the copy is made, and says what it lacks.
  const auto whileClosed = [&](const fs::path& from, const fs::path& to) {
    f.agent("project.new");  // an open project keeps its files open
    // The window may still be reading one for its waveform.
    f.waitFor([&] {
      std::error_code ec;
      fs::rename(from, to, ec);
      return !ec;
    });
    f.agent("project.open", {{"dir", files::toUtf8(f.song)}});
  };
  whileClosed(voice, f.folder.path() / "elsewhere.wav");
  f.answerChooserWith(f.folder.path() / "songs" / "Copy");
  f.menu("File", "Save project as...");
  CHECK(f.answer("Audio files are missing", "OK").contains("voz.wav"));
  CHECK(fs::exists(f.folder.path() / "songs" / "Copy" / "project.json"));
  whileClosed(f.folder.path() / "elsewhere.wav", voice);

  // The drive it is on is not connected: it can be connected, so this is a question.
  f.agent("media.set", {{"root", files::toUtf8(second)}});
  whileClosed(first, f.folder.path() / "unplugged");
  f.answerChooserWith(f.folder.path() / "songs" / "Archive");
  f.menu("File", "Save project as...");
  auto text = f.answer("Audio files are missing", "Cancel");
  CHECK(text.contains("voz.wav"));
  CHECK_FALSE(text.contains("allowMissing"));
  CHECK_FALSE(fs::exists(f.folder.path() / "songs" / "Archive" / "project.json"));
  f.menu("File", "Save project as...");
  f.answer("Audio files are missing", "Save without them");
  CHECK(f.answer("Audio files are missing", "OK").contains("voz.wav"));
  CHECK(fs::exists(f.folder.path() / "songs" / "Archive" / "project.json"));
}
