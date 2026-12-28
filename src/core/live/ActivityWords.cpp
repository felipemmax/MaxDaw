#include "core/live/ActivityWords.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <map>
#include <set>
#include <utility>
#include <vector>

#include "core/live/Language.h"
#include "core/live/LiveFolder.h"
#include "core/model/Comments.h"
#include "core/model/TempoMap.h"
#include "core/util/Files.h"
#include "core/util/Text.h"

namespace maxdaw::live {

namespace {

constexpr std::size_t kMaxParts = 3;  // of one event: "New track Violas; tempo 92 BPM; ..."

// Scripts that record one instrument after the other call every project and track "k". What
// such a host is about is in its own name then.
constexpr std::size_t kTellingName = 3;

std::string trackName(const Track& track) {
  if (track.name.size() < kTellingName)
    if (const std::string part = identity().part; !part.empty()) return part;
  return track.name.empty() ? say("Track ", "Pista ") + track.id : track.name;
}

std::string projectName(const Project& project) {
  if (project.name.size() < kTellingName)
    if (const std::string part = identity().part; !part.empty()) return part;
  return project.name;
}

std::string count(std::size_t number, const std::string& one, const std::string& many) {
  return std::to_string(number) + " " + (number == 1 ? one : many);
}

std::string soundOf(const PluginSlot& slot) { return slot.preset.empty() ? pluginName(slot.plugin) : slot.preset; }

std::string dbText(double db) { return db <= -120 ? std::string(say("off", "mudo")) : text::formatNumber(db, 1) + " dB"; }

// The stretch of time that clips cover, and what is in them.
struct Stretch {
  std::optional<double> start, end;
  std::size_t notes = 0;
  std::size_t clips = 0;
  std::size_t audio = 0;
  void add(const Clip& clip) {
    start = std::min(start.value_or(clip.start), clip.start);
    end = std::max(end.value_or(clip.end()), clip.end());
    notes += clip.notes.size();
    ++clips;
    if (clip.type == ClipType::Audio) ++audio;
  }
  std::string where(const Project& project) const {
    if (!start) return {};
    const std::string bars = barsText(project, *start, end.value_or(*start));
    if (!speaksPortuguese()) return bars;
    return (bars.rfind("compassos", 0) == 0 ? "os " : "o ") + bars;
  }
  std::string what() const {
    if (audio == clips) return clips == 1 ? say("an audio clip", "um áudio") : count(clips, say("audio clip", "áudio"), say("audio clips", "áudios"));
    return count(notes, say("note", "nota"), say("notes", "notas"));
  }
};

std::string panText(double pan) {
  const std::string amount = text::formatNumber(std::abs(pan) * 100, 0) + "%";
  if (std::abs(pan) < 0.005) return say("centre", "no centro");
  return pan < 0 ? amount + say(" left", " à esquerda") : amount + say(" right", " à direita");
}

struct Words {
  std::vector<std::string> parts;
  std::vector<std::string> tracks;
  std::vector<std::string> clips;
  Stretch where;

  void track(const std::string& id) {
    if (std::find(tracks.begin(), tracks.end(), id) == tracks.end()) tracks.push_back(id);
  }
};

void describeTracks(const Project& before, const Project& after, Words& words) {
  std::vector<std::string> added, removed;
  const Track* only = nullptr;
  for (const Track& track : after.tracks) {
    if (before.findTrack(track.id) != nullptr) continue;
    added.push_back(trackName(track));
    words.track(track.id);
    only = &track;
  }
  for (const Track& track : before.tracks)
    if (after.findTrack(track.id) == nullptr) removed.push_back(trackName(track));
  if (added.size() == 1)
    words.parts.push_back(say("new track ", "nova pista ") + added.front() + (only->instrument ? " (" + soundOf(*only->instrument) + ")" : std::string()));
  else if (!added.empty())
    words.parts.push_back(std::to_string(added.size()) + say(" new tracks: ", " pistas novas: ") + nameList(added));
  if (!removed.empty()) words.parts.push_back(say("removed ", "removeu ") + nameList(removed));
}

void describeClips(const Project& before, const Project& after, Words& words) {
  std::map<std::string, const Clip*> old;
  for (const Track& track : before.tracks)
    for (const Clip& clip : track.clips) old[clip.id] = &clip;

  struct Kind {
    Stretch stretch;
    std::vector<std::string> names;
  };
  Kind fresh, changed, moved, gone;
  std::set<std::string> alive;
  for (const Track& track : after.tracks) {
    const auto into = [&](Kind& kind, const Clip& clip) {
      kind.stretch.add(clip);
      if (kind.names.empty() || kind.names.back() != trackName(track)) kind.names.push_back(trackName(track));
      words.track(track.id);
      words.clips.push_back(clip.id);
      words.where.add(clip);
    };
    for (const Clip& clip : track.clips) {
      alive.insert(clip.id);
      const auto it = old.find(clip.id);
      if (it == old.end()) {
        into(fresh, clip);
        continue;
      }
      const Clip& was = *it->second;
      const Track* owner = before.findTrack(track.id);
      const bool sameTrack = owner != nullptr && owner->findClip(clip.id) != nullptr;
      if (was.notes != clip.notes || was.cc != clip.cc || was.bend != clip.bend || was.file != clip.file || was.offsetSec != clip.offsetSec ||
          was.gainDb != clip.gainDb || was.fadeIn != clip.fadeIn || was.fadeOut != clip.fadeOut)
        into(changed, clip);
      else if (!sameTrack || was.start != clip.start || was.length != clip.length)
        into(moved, clip);
    }
  }
  for (const Track& track : before.tracks) {
    if (after.findTrack(track.id) == nullptr) continue;  // said with the track
    for (const Clip& clip : track.clips) {
      if (alive.count(clip.id) > 0) continue;
      gone.stretch.add(clip);
      if (gone.names.empty() || gone.names.back() != trackName(track)) gone.names.push_back(trackName(track));
      words.track(track.id);
    }
  }
  if (fresh.stretch.clips > 0)
    words.parts.push_back(nameList(fresh.names) + ": " + fresh.stretch.what() + say(" in ", " n") + fresh.stretch.where(after));
  if (changed.stretch.clips > 0)
    words.parts.push_back(nameList(changed.names) + say(": changed ", ": mudou ") + changed.stretch.where(after) +
                          (changed.stretch.notes > 0 ? ", " + changed.stretch.what() : std::string()));
  if (moved.stretch.clips > 0) words.parts.push_back(nameList(moved.names) + say(": moved to ", ": foi para ") + moved.stretch.where(after));
  if (gone.stretch.clips > 0) words.parts.push_back(nameList(gone.names) + say(": cleared ", ": limpou ") + gone.stretch.where(before));
}

void describeEffects(const std::vector<PluginSlot>& before, const std::vector<PluginSlot>& after, const std::string& owner, Words& words) {
  const auto missingIn = [](const std::vector<PluginSlot>& all, const PluginSlot& slot) {
    return std::none_of(all.begin(), all.end(), [&](const PluginSlot& other) { return other.id == slot.id; });
  };
  std::vector<std::string> added, removed;
  for (const PluginSlot& slot : after)
    if (missingIn(before, slot)) added.push_back(soundOf(slot));
  for (const PluginSlot& slot : before)
    if (missingIn(after, slot)) removed.push_back(soundOf(slot));
  if (!added.empty()) words.parts.push_back(owner + say(": added ", ": entrou ") + nameList(added));
  if (!removed.empty()) words.parts.push_back(owner + say(": took out ", ": saiu ") + nameList(removed));
  if (added.empty() && removed.empty() && before != after) words.parts.push_back(owner + say(": effects changed", ": efeitos alterados"));
}

void describeSound(const Project& before, const Project& after, Words& words) {
  std::vector<std::string> levels;     // tracks whose fader or pan moved
  std::vector<std::string> automated;  // or whose automation changed
  std::vector<std::string> routed;
  std::string level;
  for (const Track& track : after.tracks) {
    const Track* old = before.findTrack(track.id);
    if (old == nullptr) continue;
    const std::string name = trackName(track);
    const std::size_t said = words.parts.size() + levels.size() + automated.size() + routed.size();
    if (track.instrument != old->instrument) {
      const bool same = track.instrument && old->instrument && track.instrument->plugin == old->instrument->plugin &&
                        track.instrument->preset == old->instrument->preset;
      if (!track.instrument)
        words.parts.push_back(name + say(": no instrument", ": sem instrumento"));
      else if (!same)
        words.parts.push_back(name + say(" plays ", " toca com ") + soundOf(*track.instrument));
      else if (track.instrument->bypass != old->instrument->bypass)
        words.parts.push_back(name + (track.instrument->bypass ? say(": instrument off", ": instrumento desligado") : say(": instrument on", ": instrumento ligado")));
      else
        routed.push_back(name);
    }
    describeEffects(old->fx, track.fx, name, words);
    if (track.name != old->name) words.parts.push_back(trackName(*old) + say(" is now called ", " agora se chama ") + name);
    if (track.volumeDb != old->volumeDb || track.pan != old->pan) {
      levels.push_back(name);
      level = track.volumeDb != old->volumeDb ? "volume " + dbText(track.volumeDb) : panText(track.pan);
    }
    if (track.mute != old->mute) words.parts.push_back(name + (track.mute ? say(" muted", " em silêncio") : say(" unmuted", " de volta")));
    if (track.solo != old->solo) words.parts.push_back(name + (track.solo ? say(" alone (solo)", " sozinha (solo)") : say(" no longer alone", ": fim do solo")));
    if (track.automation != old->automation) automated.push_back(name);
    if (track.sends != old->sends || track.output != old->output) routed.push_back(name);
    if (words.parts.size() + levels.size() + automated.size() + routed.size() > said) words.track(track.id);
  }
  if (levels.size() == 1)
    words.parts.push_back(levels.front() + ": " + level);
  else if (!levels.empty())
    words.parts.push_back(say("mix: levels of ", "mixagem: volumes de ") + nameList(levels));
  if (!automated.empty()) words.parts.push_back(say("automation of ", "automação de ") + nameList(automated));
  if (!routed.empty()) words.parts.push_back(say("routing of ", "caminho do som de ") + nameList(routed));
  describeEffects(before.master.fx, after.master.fx, "Master", words);
  if (before.master.volumeDb != after.master.volumeDb) words.parts.push_back("Master: volume " + dbText(after.master.volumeDb));
}

void describeSong(const Project& before, const Project& after, Words& words) {
  if (before.tempo != after.tempo)
    words.parts.push_back(after.tempo.size() == 1 ? say("tempo ", "andamento ") + text::formatNumber(after.tempo.front().bpm, 2) + " BPM"
                                                  : std::to_string(after.tempo.size()) + say(" tempos along the song", " andamentos ao longo da música"));
  if (before.timeSig != after.timeSig && !after.timeSig.empty())
    words.parts.push_back(say("time signature ", "compasso ") + std::to_string(after.timeSig.front().num) + "/" + std::to_string(after.timeSig.front().den) +
                          (after.timeSig.size() > 1 ? say(" and changes", " e mudanças") : ""));
  if (before.key != after.key && !after.key.empty()) words.parts.push_back(say("key ", "tom ") + after.key);
  if (before.name != after.name) words.parts.push_back(say("the song is called ", "a música se chama ") + after.name);
  if (before.markers != after.markers) {
    std::vector<std::string> names;
    for (const Marker& marker : after.markers)
      if (before.findMarker(marker.id) == nullptr) names.push_back(marker.name.empty() ? marker.id : marker.name);
    words.parts.push_back(names.empty() ? std::string(say("markers changed", "marcadores alterados")) : say("section ", "seção ") + nameList(names));
  }
}

void describeComments(const Project& before, const Project& after, Words& words) {
  for (const Comment& comment : after.comments) {
    const Comment* old = before.findComment(comment.id);
    if (old != nullptr && *old == comment) continue;
    const std::string where = comment.label.empty() ? std::string() : " (" + comment.label + ")";
    if (old == nullptr)
      words.parts.push_back(say("comment", "comentário") + where + ": " + comment.text);
    else if (old->isOpen() && !comment.isOpen())
      words.parts.push_back(say("comment done", "comentário resolvido") + where + (comment.resolution.empty() ? "" : ": " + comment.resolution));
    else if (comment.replies.size() > old->replies.size())
      words.parts.push_back(say("reply", "resposta") + where + ": " + comment.replies.back().text);
  }
}

std::string capitalised(std::string text) {
  if (!text.empty() && text.front() >= 'a' && text.front() <= 'z') text.front() = static_cast<char>(text.front() - 'a' + 'A');
  return text;
}

// "violinos" for ".../est/violinos.state": often the only musical name there is.
std::string soundName(const std::string& path) { return files::toUtf8(files::fromUtf8(path).stem()); }
std::string fileName(const std::string& path) {
  const std::filesystem::path file = files::fromUtf8(path);
  return files::toUtf8(file.has_filename() ? file.filename() : file.parent_path().filename());
}

std::string stringOf(const json& object, const char* key) {
  const auto it = object.is_object() ? object.find(key) : object.end();
  return it != object.end() && it->is_string() ? it->get<std::string>() : std::string();
}

std::optional<double> numberOf(const json& object, const char* key) {
  if (!object.is_object()) return std::nullopt;
  const auto it = object.find(key);
  return it != object.end() && it->is_number() ? std::optional<double>(it->get<double>()) : std::nullopt;
}

}  // namespace

std::string pluginName(std::string_view pluginId) {
  const auto colon = pluginId.find(':');
  return std::string(colon == std::string_view::npos ? pluginId : pluginId.substr(colon + 1));
}

std::string nameList(const std::vector<std::string>& names) {
  if (names.empty()) return {};
  if (names.size() == 1) return names[0];
  if (names.size() == 2) return names[0] + say(" and ", " e ") + names[1];
  if (names.size() == 3) return names[0] + ", " + names[1] + say(" and ", " e ") + names[2];
  return names[0] + ", " + names[1] + say(" and ", " e mais ") + std::to_string(names.size() - 2) + say(" more", "");
}

std::string barsText(const Project& project, double start, double end) {
  const int first = beatToBarPosition(project, start + 1e-6).bar;
  const int last = std::max(first, beatToBarPosition(project, end - 1e-6).bar);
  if (first == last) return say("bar ", "compasso ") + std::to_string(first);
  return say("bars ", "compassos ") + std::to_string(first) + "-" + std::to_string(last);
}

std::string clockText(double seconds) {
  const long long total = std::max(0LL, std::llround(seconds));
  const std::string rest = std::to_string(total % 60);
  return std::to_string(total / 60) + (rest.size() < 2 ? ":0" : ":") + rest;
}

std::optional<ActivityEvent> describeEdit(const Project& before, const Project& after, const ChangeSet& changes) {
  ActivityEvent event;
  event.kind = "edit";
  if (changes.reset) {
    event.kind = "project";
    event.text = after.tracks.empty() ? say("New project ", "Projeto novo: ") + projectName(after)
                                      : say("Opened ", "Abriu ") + projectName(after) + " (" + count(after.tracks.size(), say("track", "pista"), say("tracks", "pistas")) + ")";
    return event;
  }
  Words words;
  describeTracks(before, after, words);
  describeClips(before, after, words);
  describeSound(before, after, words);
  describeSong(before, after, words);
  if (changes.comments) {
    if (words.parts.empty()) event.kind = "comment";
    describeComments(before, after, words);
  }
  if (words.parts.empty()) return std::nullopt;
  const std::size_t more = words.parts.size() > kMaxParts ? words.parts.size() - kMaxParts : 0;
  words.parts.resize(words.parts.size() - more);
  event.text = capitalised(text::join(words.parts, "; ")) + (more > 0 ? say("; and more", "; e mais") : "");
  event.tracks = std::move(words.tracks);
  event.clips = std::move(words.clips);
  event.start = words.where.start;
  event.end = words.where.end;
  // Mixing is a dozen edits per track; writing music is not repeated, each clip is news.
  if (changes.clips.empty() && event.tracks.size() == 1 && before.tracks.size() == after.tracks.size() && !changes.comments) {
    const Track* track = after.findTrack(event.tracks.front());
    event.key = "mix:" + event.tracks.front();
    event.repeatedText = trackName(*track) + say(": volume, effects and sound", ": volume, efeitos e som");
  }
  return event;
}

std::string workText(std::string_view command, const json& params) {
  if (command == "render") return say("recording", "gravando");
  if (command == "analyze") return say("measuring the sound", "medindo o som");
  if (command == "plugin.scan") return say("looking for plugins", "procurando plugins");
  if (command == "selftest.plugins") return say("testing plugins", "testando plugins");
  if (command == "project.open") return say("opening ", "abrindo ") + fileName(stringOf(params, "dir"));
  if (command == "project.save") return say("saving", "salvando");
  if (command == "version.save") return say("saving a version", "guardando uma versão");
  if (command == "version.restore") return say("going back to a version", "voltando a uma versão");
  if (command == "media.move") return say("moving the audio files", "movendo os áudios");
  if (command == "track.setInstrument" || command == "fx.add") {
    std::string name = stringOf(params, "instrument");
    if (name.empty()) name = pluginName(stringOf(params, "plugin"));
    return name.empty() ? std::string(say("loading a plugin", "carregando um plugin")) : say("loading ", "carregando ") + name;
  }
  if (command == "plugin.loadState") return say("loading the sound ", "carregando o som ") + soundName(stringOf(params, "file"));
  if (command == "plugin.setProgram") return say("choosing a sound", "escolhendo um som");
  if (command == "plugin.setParam") return say("adjusting a sound", "ajustando um som");
  if (command == "midi.import") return say("importing ", "importando ") + fileName(stringOf(params, "file"));
  if (command == "audio.import") return say("importing ", "importando ") + fileName(stringOf(params, "file"));
  if (command == "batch") return say("writing", "escrevendo");
  return {};
}

bool tellsOfResult(std::string_view command) {
  constexpr std::string_view kThose[] = {"render", "analyze", "plugin.setParam", "plugin.setProgram", "plugin.loadState", "project.save", "version.save"};
  return std::find(std::begin(kThose), std::end(kThose), command) != std::end(kThose);
}

std::optional<ActivityEvent> describeResult(std::string_view command, const json& params, const json& result, const Project& project) {
  ActivityEvent event;
  const auto ownerOf = [&](const std::string& slotId) -> std::string {
    const ConstSlotRef slot = project.findSlot(slotId);
    if (!slot) return say("a plugin", "um plugin");
    if (slot.track == nullptr) return "Master";
    event.tracks = {slot.track->id};
    return trackName(*slot.track);
  };
  if (command == "render") {
    event.kind = "recording";
    event.file = stringOf(result, "file");
    event.start = numberOf(result, "startBeat");
    event.end = numberOf(result, "endBeat");
    const double seconds = numberOf(result, "durationSec").value_or(0);
    const std::string part = identity().part;
    event.text = (part.empty() ? std::string(say("Recorded ", "Gravou ")) : part + say(": recorded ", ": gravou ")) + clockText(seconds);
    event.silent = result.value("silent", false);
    if (event.silent)
      event.text += say(": silence", ": silêncio");
    else if (const auto lufs = numberOf(result, "lufs"))
      event.text += ", " + text::formatNumber(*lufs, 1) + " LUFS";
    return event;
  }
  if (command == "analyze") {
    event.kind = "measure";
    const std::string id = stringOf(params, "track");
    const Track* track = id.empty() ? nullptr : project.findTrack(id);
    if (track != nullptr) event.tracks = {id};
    event.text = say("Measured ", "Mediu ") + (track != nullptr ? trackName(*track) : fileName(stringOf(params, "file")));
    if (const auto lufs = numberOf(result, "lufs")) event.text += ": " + text::formatNumber(*lufs, 1) + " LUFS";
    event.key = "analyze:" + (id.empty() ? stringOf(params, "file") : id);
    return event;
  }
  event.kind = "sound";
  if (command == "plugin.setParam" || command == "plugin.setProgram" || command == "plugin.loadState") {
    // The result has it whatever the param was called.
    const std::string slot = stringOf(stringOf(result, "slot").empty() ? params : result, "slot");
    const std::string owner = ownerOf(slot);
    event.key = "sound:" + slot;
    event.repeatedText = owner + say(": adjusting the sound", ": ajustando o som");
    if (command == "plugin.setProgram")
      event.text = owner + say(": sound ", ": som ") + (stringOf(result, "name").empty() ? say("changed", "trocado") : stringOf(result, "name"));
    else if (command == "plugin.loadState")
      event.text = owner + say(": sound ", ": som ") + soundName(stringOf(params, "file"));
    else
      event.text = owner + ": " + (stringOf(result, "name").empty() ? std::string(say("sound adjusted", "som ajustado")) : stringOf(result, "name") + " " + stringOf(result, "text"));
    return event;
  }
  event.kind = "project";
  if (command == "project.save") {
    event.text = say("Saved ", "Salvou ") + projectName(project);
    event.key = "save";
    return event;
  }
  if (command == "version.save" && !stringOf(params, "message").empty()) {
    event.text = say("Version kept: ", "Versão guardada: ") + stringOf(params, "message");
    return event;
  }
  return std::nullopt;
}

}  // namespace maxdaw::live
