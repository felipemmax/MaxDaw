#include "ui/commands/UiCommands.h"

#include <cstdint>
#include <vector>

#include "core/commands/Schema.h"
#include "core/model/Validation.h"
#include "core/util/Files.h"
#include "ui/MainComponent.h"

namespace maxdaw {

namespace {

json screenshot(const UiCommandHooks& hooks, const CommandContext& context, const json& params) {
  juce::DocumentWindow* window = hooks.window ? hooks.window() : nullptr;
  auto* content = window != nullptr ? dynamic_cast<ui::MainComponent*>(window->getContentComponent()) : nullptr;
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
  juce::Component* component = content->screenshotTarget(target, clip);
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
  return json{{"file", files::toUtf8(path)},
              {"target", target},
              {"width", image.getWidth()},
              {"height", image.getHeight()},
              {"windowVisible", window->isVisible()}};
}

}  // namespace

void registerUiCommands(CommandRegistry& registry, UiCommandHooks hooks) {
  {
    CommandSpec spec;
    spec.name = "ui.screenshot";
    spec.summary = "Write a PNG of the MaxDaw window (or one pane) so an agent can see it";
    spec.details =
        "Works on a headless host too: the window is then created off screen (default 1600x900; width and "
        "height apply only while it is hidden). target=mixer and target=pianoroll switch the lower pane to "
        "that view first; 'clip' opens a MIDI clip in the piano roll. Read the PNG to check the result of "
        "your edits the way the human sees them.";
    spec.params = schema::object({
        schema::path("file", "PNG file to write").required().nonEmpty(),
        schema::str("target", "What to capture").oneOf({"window", "arrange", "mixer", "pianoroll"}).def("window"),
        schema::str("clip", "pianoroll: MIDI clip to open first, e.g. c3"),
        schema::integer("width", "Window width in pixels (hidden window only)").min(960).max(4096),
        schema::integer("height", "Window height in pixels (hidden window only)").min(600).max(4096),
    });
    spec.examples = {"maxdaw ui.screenshot --file shot.png", "maxdaw ui.screenshot --file roll.png --target pianoroll --clip c3",
                     "maxdaw ui.screenshot --file mixer.png --target mixer --width 1280 --height 720"};
    registry.add(std::move(spec), [hooks](CommandContext& context, const json& params) { return screenshot(hooks, context, params); });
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
