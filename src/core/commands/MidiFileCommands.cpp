#include <algorithm>
#include <filesystem>

#include "core/commands/CoreCommands.h"
#include "core/commands/Schema.h"
#include "core/midi/MidiFile.h"
#include "core/model/TempoMap.h"
#include "core/music/ClipOps.h"
#include "core/music/CommandSupport.h"
#include "core/music/Theory.h"
#include "core/util/Files.h"

// midi.import / midi.export: Standard MIDI Files in and out of the project.

namespace maxdaw {

namespace {

bool hasClips(const Project& project) {
  return std::any_of(project.tracks.begin(), project.tracks.end(), [](const Track& track) { return !track.clips.empty(); });
}

json midiImport(CommandContext& context, const json& params) {
  Project& project = context.edit();
  const std::string fileName = params.at("file").get<std::string>();
  const std::filesystem::path path = files::fromUtf8(fileName);
  midifile::Imported imported = midifile::readFile(path);
  if (imported.tracks.empty())
    throw CommandError(errc::invalid, "midi.import: " + fileName + " contains no notes or controller data",
                       "Nothing was imported.");

  const double start = params.at("start").get<double>();
  // A file's tempo map describes the whole song, so it is only taken over when the
  // file becomes the song: imported at beat 0 into a project without clips.
  const bool fitsAsSong = start == 0 && !hasClips(project);
  bool takeTempo = fitsAsSong && !params.contains("track");
  if (const auto it = params.find("tempo"); it != params.end()) {
    takeTempo = it->get<bool>();
    if (takeTempo && start != 0)
      throw CommandError(errc::invalid, "midi.import: the file's tempo map can only be applied when importing at beat 0",
                         "Drop --tempo, or import with --start 0.");
  }
  if (takeTempo) {
    if (imported.hasTempo) project.tempo = imported.tempo;
    if (imported.hasTimeSig) project.timeSig = imported.timeSig;
  }

  const auto clipLength = [&](double contentEnd) {
    const double bar = timeSigAt(project, start).barLength();
    const double end = nextBarLine(project, start + std::max(contentEnd, 1e-6)) - start;
    return std::max(end, bar);
  };
  const std::string stem = files::toUtf8(path.stem());

  json trackIds = json::array(), clipIds = json::array(), details = json::array();
  std::size_t noteTotal = 0;

  if (const auto it = params.find("track"); it != params.end()) {
    Track& track = project.requireTrack(it->get<std::string>());
    Clip clip;
    clip.id = project.allocId(idPrefix::clip);
    clip.name = stem;
    clip.start = start;
    for (const auto& source : imported.tracks) {
      clip.notes.insert(clip.notes.end(), source.notes.begin(), source.notes.end());
      clip.cc.insert(clip.cc.end(), source.cc.begin(), source.cc.end());
      clip.bend.insert(clip.bend.end(), source.bend.begin(), source.bend.end());
    }
    clipops::sortNotes(clip.notes);
    std::stable_sort(clip.cc.begin(), clip.cc.end(), [](const CcEvent& a, const CcEvent& b) { return a.beat < b.beat; });
    std::stable_sort(clip.bend.begin(), clip.bend.end(), [](const BendEvent& a, const BendEvent& b) { return a.beat < b.beat; });
    clip.length = clipLength(std::max(imported.lengthBeats, clipops::contentEnd(clip)));
    noteTotal = clip.notes.size();
    trackIds.push_back(track.id);
    clipIds.push_back(clip.id);
    details.push_back({{"track", track.id}, {"clip", clip.id}, {"name", clip.name}, {"notes", clip.notes.size()}});
    track.clips.push_back(std::move(clip));
  } else {
    for (auto& source : imported.tracks) {
      Track track;
      track.id = project.allocId(idPrefix::track);
      track.name = source.name.empty() ? stem : source.name;
      track.color = defaultTrackColor(project.tracks.size());
      // Hints for whoever picks the instrument, and for midi.export.
      if (source.drums) track.extra[midifile::kExtraChannel] = source.channel;
      if (source.program >= 0 && !source.drums) track.extra[midifile::kExtraProgram] = source.program;

      Clip clip;
      clip.id = project.allocId(idPrefix::clip);
      clip.name = track.name;
      clip.start = start;
      clip.notes = std::move(source.notes);
      clip.cc = std::move(source.cc);
      clip.bend = std::move(source.bend);
      clip.length = clipLength(std::max(imported.lengthBeats, clipops::contentEnd(clip)));
      noteTotal += clip.notes.size();

      json detail = {{"track", track.id}, {"clip", clip.id}, {"name", track.name}, {"notes", clip.notes.size()},
                     {"channel", source.channel}};
      if (source.drums) detail["drums"] = true;
      else if (const char* program = music::gmProgramName(source.program)) detail["program"] = program;
      details.push_back(std::move(detail));
      trackIds.push_back(track.id);
      clipIds.push_back(clip.id);
      track.clips.push_back(std::move(clip));
      project.tracks.push_back(std::move(track));
    }
  }

  return json{{"tracks", trackIds},   {"clips", clipIds},        {"notes", noteTotal},
              {"lengthBeats", imported.lengthBeats}, {"tempoImported", takeTempo && (imported.hasTempo || imported.hasTimeSig)},
              {"imported", details}};
}

json midiExport(CommandContext& context, const json& params) {
  const Project& project = context.project();
  midifile::ExportOptions options;
  if (const auto it = params.find("tracks"); it != params.end())
    for (const auto& id : *it) options.tracks.push_back(id.get<std::string>());
  if (const auto it = params.find("range"); it != params.end()) {
    if (it->size() != 2)
      throw CommandError(errc::invalid, "midi.export: range must have two numbers, [start, end]",
                         "Example: --range '[0,16]' exports the first 16 beats.");
    options.range = std::make_pair(it->at(0).get<double>(), it->at(1).get<double>());
  }

  midifile::ExportSummary summary;
  const std::vector<std::uint8_t> bytes = midifile::write(project, options, &summary);
  if (summary.tracks == 0)
    throw CommandError(errc::state, "midi.export: there is no MIDI clip to export",
                       "Write some notes first (clip.write), or name the tracks to export.");
  const std::string fileName = params.at("file").get<std::string>();
  const std::filesystem::path path = files::fromUtf8(fileName);
  if (path.has_parent_path()) files::createDirectories(path.parent_path());
  files::writeBytesAtomic(path, bytes);
  return json{{"file", files::toUtf8(path)}, {"tracks", summary.tracks}, {"notes", summary.notes},
              {"lengthBeats", summary.lengthBeats}, {"bytes", bytes.size()}};
}

}  // namespace

void registerMidiFileCommands(CommandRegistry& registry) {
  {
    CommandSpec spec;
    spec.name = "midi.import";
    spec.summary = "Import a Standard MIDI File (.mid) as new tracks, or into one track";
    spec.details =
        "Without 'track' every MIDI track/channel of the file with events becomes a new track holding one clip "
        "at 'start' (names from the file; channel 10 is marked as drums, and the General MIDI program is "
        "reported so an instrument can be chosen). With 'track' all notes are merged into one new clip on that "
        "track. The file's tempo and time-signature maps replace the project's when the import is at beat 0 "
        "into a project without clips and without 'track'; 'tempo' forces that on or off. Notes, controllers "
        "and pitch bend are imported; lyrics, sysex and other meta events are ignored. Types 0 and 1.";
    spec.params = schema::object({
        schema::path("file", "The .mid file").required(),
        schema::str("track", "Merge everything into one new clip on this track instead of creating tracks"),
        schema::num("start", "Project beat where the imported clips start").min(0).def(0),
        schema::boolean("tempo", "Take over the file's tempo and time signatures (default: see details)"),
    });
    spec.mutates = true;
    spec.examples = {"maxdaw midi.import --file song.mid", "maxdaw midi.import --file riff.mid --track t2 --start 16"};
    registry.add(std::move(spec), midiImport);
  }
  {
    CommandSpec spec;
    spec.name = "midi.export";
    spec.summary = "Export MIDI clips to a Standard MIDI File (type 1, 480 PPQ)";
    spec.details =
        "One file track per project track with MIDI clips (or per id in 'tracks'), plus tempo, time signatures "
        "and markers. Notes are written as they play: cut at the clip end, clips merged per track. 'range' "
        "[start, end] in project beats exports that window only, starting at tick 0.";
    spec.params = schema::object({
        schema::path("file", "Where to write the .mid file").required(),
        schema::array("tracks", "Track ids to export (default: every track with MIDI clips)").items(json{{"type", "string"}}),
        schema::array("range", "[start, end] in project beats").items(json{{"type", "number"}, {"minimum", 0}}),
    });
    spec.examples = {"maxdaw midi.export --file out/song.mid", "maxdaw midi.export --file verse.mid --tracks '[\"t1\"]' --range '[0,16]'"};
    registry.add(std::move(spec), midiExport);
  }
}

}  // namespace maxdaw
