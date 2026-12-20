#include "ui/pianoroll/PianoRollDebug.h"

#include "core/commands/Schema.h"
#include "core/util/Files.h"
#include "ui/pianoroll/PianoRoll.h"

namespace maxdaw {

juce::Image renderPianoRollSnapshot(const UiContext& context, const std::string& clipId, int width, int height) {
  const std::unique_ptr<PianoRoll> editor = createPianoRoll(context);
  editor->setSize(width, height);
  editor->setClip(clipId);
  // A plain memory image: the native (GPU) image type costs a device round trip per
  // snapshot and is not available to a host without a display.
  juce::Image image(juce::Image::ARGB, width, height, true, juce::SoftwareImageType());
  juce::Graphics g(image);
  editor->paintEntireComponent(g, true);
  return image;
}

void registerPianoRollDebugCommands(CommandRegistry& registry, const UiContext& context) {
  CommandSpec spec;
  spec.name = "ui.pianoroll.snapshot";
  spec.summary = "Write a PNG of the piano roll showing a MIDI clip (works without a window)";
  spec.details =
      "Renders the clip editor off screen exactly as the window would paint it when the clip is opened: "
      "keyboard, grid, notes, ruler and velocity lane. For checking by eye what a clip looks like.";
  spec.params = schema::object({
      schema::str("clip", "MIDI clip id").required(),
      schema::path("file", "PNG file to write").required(),
      schema::integer("width", "Image width in pixels").min(300).max(8000).def(1400),
      schema::integer("height", "Image height in pixels").min(200).max(4000).def(500),
  });
  spec.examples = {"maxdaw ui.pianoroll.snapshot --clip c1 --file roll.png", "maxdaw ui.pianoroll.snapshot --clip c1 --file roll.png --width 900 --height 300"};
  // The context is a bundle of references; the copy stays valid as long as they do.
  registry.add(std::move(spec), [context](CommandContext& commands, const json& params) {
    const std::string clipId = params.at("clip").get<std::string>();
    const ConstClipRef ref = commands.project().requireClip(clipId);
    if (ref.clip->type != ClipType::Midi)
      throw CommandError(errc::invalid, "Clip " + clipId + " is an audio clip", "The piano roll shows MIDI clips.");
    const int width = params.at("width").get<int>();
    const int height = params.at("height").get<int>();
    const juce::Image image = renderPianoRollSnapshot(context, clipId, width, height);

    const std::string path = params.at("file").get<std::string>();
    const juce::File file(juce::String::fromUTF8(path.c_str()));
    file.getParentDirectory().createDirectory();
    file.deleteFile();
    juce::FileOutputStream stream(file);
    juce::PNGImageFormat png;
    if (!stream.openedOk() || !png.writeImageToStream(image, stream))
      throw CommandError(errc::io, "Could not write " + path, "Check that the directory exists and is writable.");
    return json{{"file", path}, {"width", width}, {"height", height}, {"notes", ref.clip->notes.size()}};
  });
}

}  // namespace maxdaw
