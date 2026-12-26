#include "ui/commands/UiCommands.h"

#include <chrono>
#include <cstdint>
#include <optional>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include "core/commands/Schema.h"
#include "core/model/Comments.h"
#include "core/model/Validation.h"
#include "core/util/Files.h"
#include "ui/MainComponent.h"

namespace maxdaw {

namespace {

ui::MainComponent* mainComponent(const UiCommandHooks& hooks, juce::DocumentWindow** windowOut = nullptr) {
  juce::DocumentWindow* window = hooks.window ? hooks.window() : nullptr;
  if (windowOut != nullptr) *windowOut = window;
  return window != nullptr ? dynamic_cast<ui::MainComponent*>(window->getContentComponent()) : nullptr;
}

ui::MainComponent& requireMainComponent(const UiCommandHooks& hooks) {
  ui::MainComponent* content = mainComponent(hooks);
  if (content == nullptr)
    throw CommandError(errc::state, "There is no window in this host",
                       "Open it with host.showWindow (or 'maxdaw host start --gui') and try again.");
  return *content;
}

json showComment(const UiCommandHooks& hooks, const CommandContext& context, const json& params) {
  const std::string id = params.at("id").get<std::string>();
  const Comment& comment = context.project().requireComment(id);  // E_NOT_FOUND with the valid ids
  ui::MainComponent& content = requireMainComponent(hooks);
  const bool thread = params.at("thread").get<bool>();
  content.showComment(id, thread);
  return json{{"id", id}, {"label", comment.label}, {"thread", thread}};
}

json timeSelection(const UiCommandHooks& hooks, const CommandContext& context, const json& params) {
  ui::MainComponent& content = requireMainComponent(hooks);
  if (params.at("clear").get<bool>()) {
    content.clearTimeSelection();
    return json{{"cleared", true}};
  }
  const Project& project = context.project();
  double start = 0;
  double end = 0;
  if (params.contains("bars")) {
    std::tie(start, end) = comments::parseBars(project, params.at("bars").get<std::string>());
  } else if (params.contains("start") && params.contains("end")) {
    start = params.at("start").get<double>();
    end = params.at("end").get<double>();
  } else {
    throw CommandError(errc::invalid, "Say which range to select", "Pass bars (\"5-6\"), or start and end in beats.");
  }
  if (end <= start) throw CommandError(errc::invalid, "end must be after start", "Pass end > start (beats).");
  std::vector<std::string> tracks;
  if (params.contains("tracks"))
    for (const auto& id : params.at("tracks")) tracks.push_back(project.requireTrack(id.get<std::string>()).id);
  content.setTimeSelection(start, end, tracks);
  if (params.at("compose").get<bool>()) content.composeComment();
  json result = {{"start", start}, {"end", end}, {"tracks", tracks}, {"label", comments::positionText(project, start, end)}};
  return result;
}

// A Worker: some dialogs have to ask the disk or Git what to show, and the window must be
// able to receive the answer while this waits for it.
json showDialog(const UiCommandHooks& hooks, const CommandContext& context, const json& params) {
  constexpr auto kPatience = std::chrono::seconds(15);
  const Session& session = context.session();
  const std::string dialog = params.at("dialog").get<std::string>();
  const bool close = params.at("close").get<bool>();
  bool visible = false;
  session.callOnMainThread([&] {
    ui::MainComponent& content = requireMainComponent(hooks);
    visible = hooks.window()->isVisible();
    if (close)
      content.closeDialog(dialog);
    else if (!content.showDialog(dialog))
      throw CommandError(errc::state, "An audio export has the window, so no dialog can be opened",
                         "Wait until it has ended (render.status) and the human has closed the card with its result.");
  });
  if (close) return json{{"dialog", dialog}, {"closed", true}};

  bool loading = true;
  const auto deadline = std::chrono::steady_clock::now() + kPatience;
  while (loading && std::chrono::steady_clock::now() < deadline && !session.commentFeed().isShutdown()) {
    session.callOnMainThread([&] {
      const ui::MainComponent* content = mainComponent(hooks);
      loading = content != nullptr && content->isDialogLoading(dialog);
    });
    if (loading) std::this_thread::sleep_for(std::chrono::milliseconds(30));
  }
  json result = {{"dialog", dialog}, {"windowVisible", visible}};
  if (loading) result["loading"] = true;
  return result;
}

json screenshot(const UiCommandHooks& hooks, const CommandContext& context, const json& params) {
  juce::DocumentWindow* window = nullptr;
  ui::MainComponent* content = mainComponent(hooks, &window);
  if (content == nullptr)
    throw CommandError(errc::state, "There is no window to take a picture of",
                       "Open it with host.showWindow (or 'maxdaw host start --gui') and try again.");

  // A window nobody is looking at may be given any size; a visible one is the user's.
  if (!window->isVisible() && (params.contains("width") || params.contains("height")))
    window->setSize(params.value("width", window->getWidth()), params.value("height", window->getHeight()));

  const std::string target = params.at("target").get<std::string>();
  const std::string clip = params.value("clip", std::string());
  if (!clip.empty()) {
    const auto ref = context.project().requireClip(clip);  // E_NOT_FOUND with the valid ids
    if (ref.clip->type != ClipType::Midi)
      throw CommandError(errc::invalid, "Clip " + clip + " is an audio clip; the piano roll shows MIDI clips",
                         "Pass a MIDI clip, or use target=arrange to see audio clips.");
  }
  const bool fit = params.at("fit").get<bool>();
  std::optional<std::pair<int, int>> rows;
  if (fit || params.contains("bars")) {
    if (target != "window" && target != "arrange")
      throw CommandError(errc::invalid, "fit and bars frame the arrange view; target '" + target + "' does not show it",
                         "Use target=window or target=arrange with them.");
    if (fit && params.contains("bars"))
      throw CommandError(errc::invalid, "Pass fit or bars, not both", "fit shows the whole song; bars (\"9-16\") one stretch.");
    std::optional<std::pair<double, double>> range;
    if (params.contains("bars")) {
      const auto& bars = params.at("bars");
      range = comments::parseBars(context.project(), bars.is_string() ? bars.get<std::string>() : bars.dump());
    }
    rows = content->frameArrange(range);
  }
  juce::Component* component = content->screenshotTarget(target, clip);
  if (component == nullptr && target == "dialog")
    throw CommandError(errc::state, "No dialog is open", "Open one with ui.showDialog, or capture target=window.");
  if (component == nullptr)
    throw CommandError(errc::unsupported, "The '" + target + "' view is not available in this build");
  if (component->getWidth() <= 0 || component->getHeight() <= 0)
    throw CommandError(errc::state, "The '" + target + "' view has no size yet",
                       "Show the window once with host.showWindow, or pass width and height.");

  const juce::Image image = component->createComponentSnapshot(component->getLocalBounds(), true, 1.0f);
  const std::filesystem::path path = files::fromUtf8(params.at("file").get<std::string>());
  if (path.has_parent_path()) files::createDirectories(path.parent_path());
  juce::MemoryOutputStream encoded;
  juce::PNGImageFormat png;
  if (!png.writeImageToStream(image, encoded))
    throw CommandError(errc::io, "Could not encode the screenshot as PNG");
  const auto* bytes = static_cast<const std::uint8_t*>(encoded.getData());
  files::writeBytesAtomic(path, std::vector<std::uint8_t>(bytes, bytes + encoded.getDataSize()));
  json result = {{"file", files::toUtf8(path)},
                 {"target", target},
                 {"width", image.getWidth()},
                 {"height", image.getHeight()},
                 {"windowVisible", window->isVisible()}};
  if (const std::string card = content->exportCard(); target == "window" && !card.empty()) result["exportCard"] = card;
  if (rows) {
    const auto& tracks = context.project().tracks;
    json inView = json::array();
    for (int i = rows->first; i <= rows->second && i < static_cast<int>(tracks.size()); ++i)
      inView.push_back(tracks[static_cast<std::size_t>(i)].id);
    result["allTracksInView"] = inView.size() == tracks.size();
    result["tracksInView"] = std::move(inView);
  }
  return result;
}

}  // namespace

void registerUiCommands(CommandRegistry& registry, UiCommandHooks hooks) {
  {
    CommandSpec spec;
    spec.name = "ui.screenshot";
    spec.summary = "Write a PNG of the MaxDaw window (or one pane) so an agent can see it";
    spec.details =
        "Works on a headless host too: the window is then created off screen (default 1600x900; width and "
        "height apply only while it is hidden). target=mixer, target=pianoroll and target=comments switch the "
        "lower pane to that view first; 'clip' opens a MIDI clip in the piano roll; target=dialog captures the "
        "dialog window opened last (ui.showDialog opens one). fit=true zooms the arrange view to the whole song and bars=\"9-16\" to those "
        "bars, both with track rows as low as needed to show every track, down to their minimum height (this "
        "changes the window's zoom and scroll, as View > Zoom to fit does); the result then lists "
        "'tracksInView' and says 'allTracksInView' (false with more tracks than fit: some 14 in the default "
        "1600x900 window with the mixer open; a taller window shows more). Read the PNG to check the result of "
        "your edits the way the human sees them. 'exportCard' (waiting, running, finished or failed) in the "
        "result says that an export's card covers the window; the other targets show their part of it uncovered.";
    spec.params = schema::object({
        schema::path("file", "PNG file to write").required().nonEmpty(),
        schema::str("target", "What to capture")
            .oneOf({"window", "arrange", "mixer", "pianoroll", "comments", "dialog"})
            .def("window"),
        schema::str("clip", "pianoroll: MIDI clip to open first, e.g. c3"),
        schema::boolean("fit", "window/arrange: zoom to the whole song, every track row that fits in view").def(false),
        schema::any("bars", "window/arrange: zoom to these project bars, e.g. \"9-16\""),
        schema::integer("width", "Window width in pixels (hidden window only)").min(960).max(4096),
        schema::integer("height", "Window height in pixels (hidden window only)").min(600).max(4096),
    });
    spec.examples = {"maxdaw ui.screenshot --file shot.png", "maxdaw ui.screenshot --file song.png --fit",
                     "maxdaw ui.screenshot --file chorus.png --target arrange --bars 9-16",
                     "maxdaw ui.screenshot --file roll.png --target pianoroll --clip c3",
                     "maxdaw ui.screenshot --file mixer.png --target mixer --width 1280 --height 720"};
    registry.add(std::move(spec), [hooks](CommandContext& context, const json& params) { return screenshot(hooks, context, params); });
  }
  {
    CommandSpec spec;
    spec.name = "ui.showComment";
    spec.summary = "Point the human at a comment: jump there in the window and open its thread";
    spec.details =
        "Moves the cursor to the comment's start, scrolls the arrange view to it, selects its clip or track and "
        "(thread=true) opens the thread next to it, where the human can reply, resolve or reopen. Use it after "
        "replying to a human's comment, or to ask them about a place in the song.";
    spec.params = schema::object({
        schema::str("id", "Comment id, e.g. n12").required().nonEmpty(),
        schema::boolean("thread", "Open the thread popover too").def(true),
    });
    spec.examples = {"maxdaw ui.showComment --id n12", "maxdaw ui.showComment --id n12 --thread false"};
    registry.add(std::move(spec), [hooks](CommandContext& context, const json& params) { return showComment(hooks, context, params); });
  }
  {
    CommandSpec spec;
    spec.name = "ui.showDialog";
    spec.summary = "Open one of the window's dialogs for the human (or for a screenshot)";
    spec.details =
        "export: Export audio; versions: the project's versions, saving one and going back to one; media: the media "
        "folder, where audio and exports are kept, and the drives; devices: audio and MIDI devices; plugins: the plugin "
        "browser; log: the command log. Point the human there when the choice is theirs, such as a media folder on "
        "another SSD. Returns once the dialog shows its data, so ui.screenshot target=dialog can follow at once; "
        "windowVisible=false means that nobody sees the window (host.showWindow shows it, with the dialog). "
        "close=true closes the dialog.";
    spec.params = schema::object({
        schema::str("dialog", "Which one").oneOf({"export", "versions", "media", "devices", "plugins", "log"}).required(),
        schema::boolean("close", "Close it instead").def(false),
    });
    spec.thread = CommandThread::Worker;
    spec.examples = {"maxdaw ui.showDialog --dialog media", "maxdaw ui.showDialog --dialog versions --close"};
    registry.add(std::move(spec), [hooks](CommandContext& context, const json& params) { return showDialog(hooks, context, params); });
  }
  {
    CommandSpec spec;
    spec.name = "ui.timeSelection";
    spec.summary = "Highlight a range in the window (the selection a new comment is anchored to)";
    spec.details =
        "The same highlight the human makes by dragging over empty lanes. bars=\"5-6\" covers bars 5 to 6; or pass "
        "start and end in beats. tracks limits it to some tracks (none = the whole project). compose=true then "
        "opens the New comment dialog for it, so the human only has to type. clear=true removes the highlight.";
    spec.params = schema::object({
        schema::str("bars", "Bar range, e.g. \"5-6\" or \"5\""),
        schema::num("start", "Start in beats").min(0),
        schema::num("end", "End in beats").min(0),
        schema::array("tracks", "Track ids the range is on, e.g. [\"t3\"]").items(json{{"type", "string"}}),
        schema::boolean("compose", "Open the New comment dialog for the range").def(false),
        schema::boolean("clear", "Remove the highlight instead").def(false),
    });
    spec.examples = {"maxdaw ui.timeSelection --bars 5-6 --tracks '[\"t3\"]'", "maxdaw ui.timeSelection --start 16 --end 24",
                     "maxdaw ui.timeSelection --clear"};
    registry.add(std::move(spec),
                 [hooks](CommandContext& context, const json& params) { return timeSelection(hooks, context, params); });
  }

  // The mixer's master fader needs a command like every other control. The model has
  // Project::master.volumeDb but no command family owns it yet; when one registers
  // master.set this fallback steps aside.
  if (registry.find("master.set") == nullptr) {
    CommandSpec spec;
    spec.name = "master.set";
    spec.summary = "Set the master fader level";
    spec.params = schema::object({
        schema::num("volumeDb", "Master level in dB").required().min(limits::minVolumeDb).max(limits::maxVolumeDb),
    });
    spec.mutates = true;
    spec.examples = {"maxdaw master.set --volumeDb -3"};
    registry.add(std::move(spec), [](CommandContext& context, const json& params) {
      context.edit().master.volumeDb = params.at("volumeDb").get<double>();
      return json{{"volumeDb", context.project().master.volumeDb}};
    });
  }
}

}  // namespace maxdaw
