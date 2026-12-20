#include <cmath>

#include <juce_audio_formats/juce_audio_formats.h>

#include "core/commands/Schema.h"
#include "core/model/TempoMap.h"
#include "core/util/Files.h"
#include "engine/Engine.h"

namespace maxdaw {

namespace {

bool sameContent(const std::filesystem::path& a, const std::filesystem::path& b) {
  std::error_code ec;
  if (std::filesystem::file_size(a, ec) != std::filesystem::file_size(b, ec) || ec) return false;
  return files::readBytes(a) == files::readBytes(b);
}

json audioImport(CommandContext& context, const json& params) {
  Session& session = context.session();
  if (!session.hasDirectory())
    throw CommandError(errc::state, "The project has no directory to copy the audio into yet",
                       "Save it first: project.save --dir <directory>.");
  const std::filesystem::path source = files::fromUtf8(params.at("file").get<std::string>());
  std::error_code ec;
  if (!std::filesystem::is_regular_file(source, ec))
    throw CommandError(errc::notFound, "No such file: " + files::toUtf8(source), "Pass the path of an audio file.");

  juce::AudioFormatManager formats;
  formats.registerBasicFormats();
  double seconds = 0;
  double sampleRate = 0;
  int channels = 0;
  {
    const juce::File file(juce::String::fromUTF8(files::toUtf8(std::filesystem::absolute(source)).c_str()));
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
    if (reader == nullptr || reader->sampleRate <= 0 || reader->lengthInSamples <= 0)
      throw CommandError(errc::invalid, files::toUtf8(source) + " is not a readable audio file",
                         "Supported: WAV, AIFF, FLAC, OGG, MP3.");
    sampleRate = reader->sampleRate;
    channels = static_cast<int>(reader->numChannels);
    seconds = static_cast<double>(reader->lengthInSamples) / sampleRate;
  }

  // Copy into <project>/audio unless it is there already; never overwrite a different file.
  const std::filesystem::path audioDir = session.directory() / Session::kAudioDir;
  files::createDirectories(audioDir);
  std::filesystem::path target = audioDir / source.filename();
  const bool inPlace = std::filesystem::equivalent(source.parent_path(), audioDir, ec) && !ec;
  if (!inPlace) {
    for (int n = 2; std::filesystem::exists(target, ec) && !sameContent(source, target); ++n) {
      target = audioDir / source.stem();
      target += files::fromUtf8("-" + std::to_string(n));
      target += source.extension();
    }
    if (!std::filesystem::exists(target, ec)) {
      std::filesystem::copy_file(source, target, ec);
      if (ec)
        throw CommandError(errc::io, "Could not copy " + files::toUtf8(source) + " into the project: " + ec.message(),
                           "Check the free disk space and that the project directory is writable.");
    }
  }

  Project& project = context.edit();
  const double start = params.value("start", 0.0);
  Clip clip;
  clip.id = project.allocId(idPrefix::clip);
  clip.type = ClipType::Audio;
  clip.name = params.value("name", files::toUtf8(source.stem()));
  clip.start = start;
  // The clip is as long as the file at the tempo(s) it plays through.
  const double end = secondsToBeats(project, beatsToSeconds(project, start) + seconds);
  clip.length = std::max(1e-3, std::round((end - start) * 1e6) / 1e6);
  clip.file = std::string(Session::kAudioDir) + "/" + files::toUtf8(target.filename());

  json result = {{"clip", clip.id}, {"file", clip.file}, {"start", clip.start}, {"length", clip.length},
                 {"seconds", std::round(seconds * 1000.0) / 1000.0}, {"sampleRate", sampleRate}, {"channels", channels}};
  if (params.contains("track")) {
    Track& track = project.requireTrack(params["track"].get<std::string>());
    result["track"] = track.id;
    track.clips.push_back(std::move(clip));
  } else {
    Track track;
    track.id = project.allocId(idPrefix::track);
    track.name = clip.name;
    track.color = defaultTrackColor(project.tracks.size());
    result["track"] = track.id;
    result["newTrack"] = true;
    track.clips.push_back(std::move(clip));
    project.tracks.push_back(std::move(track));
  }
  return result;
}

}  // namespace

void registerAudioCommands(CommandRegistry& registry, Engine&) {
  CommandSpec spec;
  spec.name = "audio.import";
  spec.summary = "Copy an audio file into the project and place it as an audio clip";
  spec.details =
      "The file is copied to <project>/audio (the project must have been saved once). The clip is as long as "
      "the file at the project tempo; it plays at its original speed and pitch, resampled to the engine rate "
      "when needed. Trim, fade and gain with clip.set.";
  spec.params = schema::object({
      schema::path("file", "Audio file to import (WAV, AIFF, FLAC, OGG, MP3)").required(),
      schema::str("track", "Track to put the clip on (default: a new track named after the file)"),
      schema::num("start", "Beat where the clip starts").min(0).def(0),
      schema::str("name", "Clip name (default: the file name)"),
  });
  spec.mutates = true;
  spec.examples = {"maxdaw audio.import --file C:/Samples/loop.wav --track t3 --start 8"};
  registry.add(std::move(spec), audioImport);
}

}  // namespace maxdaw
