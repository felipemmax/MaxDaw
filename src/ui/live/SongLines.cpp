#include "ui/live/SongLines.h"

#include <algorithm>
#include <set>
#include <string_view>
#include <tuple>
#include <utility>

#include "core/model/TempoMap.h"
#include "core/util/Files.h"
#include "ui/Theme.h"
#include "ui/live/LiveLook.h"
#include "ui/util/UiText.h"

namespace maxdaw::ui {

namespace {

constexpr std::size_t kTellingName = 3;  // scripts call every track "k"
constexpr std::size_t kWholeSong = 4;    // tracks with music: fewer are a part of one
constexpr std::string_view kWrittenFor = "midi - ";  // the notes of a track that was turned into audio

bool hasMusic(const Track& track) { return !track.clips.empty(); }

// Nothing is written there: others go through it.
bool isBus(const Project& project, const Track& track) {
  if (hasMusic(track)) return false;
  return std::any_of(project.tracks.begin(), project.tracks.end(), [&](const Track& other) {
    return other.output == track.id || std::any_of(other.sends.begin(), other.sends.end(), [&](const Send& send) { return send.to == track.id; });
  });
}

bool isAudio(const Track& track) {
  return std::any_of(track.clips.begin(), track.clips.end(), [](const Clip& clip) { return clip.type == ClipType::Audio; });
}

// The track whose notes these are: "MIDI - Violas" is what "Violas" was recorded from.
const Track* recordedAs(const Project& project, const Track& track) {
  if (!track.mute || !hasMusic(track) || isAudio(track)) return nullptr;
  const std::string name = files::lowerCase(track.name);
  const std::string meant = name.starts_with(kWrittenFor) ? name.substr(kWrittenFor.size()) : name;
  for (const Track& other : project.tracks)
    if (&other != &track && isAudio(other) && files::lowerCase(other.name) == meant) return &other;
  return nullptr;
}

double endOf(const Project& project) {
  double end = 0;
  for (const Track& track : project.tracks)
    for (const Clip& clip : track.clips) end = std::max(end, beatsToSeconds(project, clip.end()));
  return end;
}

std::size_t tracksWithMusic(const Project& project) {
  return static_cast<std::size_t>(std::count_if(project.tracks.begin(), project.tracks.end(), [&](const Track& track) { return hasMusic(track) && recordedAs(project, track) == nullptr; }));
}

// A state of the song. A section has several tracks too; "Mix" is the name of no instrument.
bool isWhole(const live::HostSeen& host, const Project& project) {
  return tracksWithMusic(project) >= kWholeSong && (host.part.empty() || live::familyOf(host.part) == live::Family::Other);
}

const live::HostSeen* mainHost(const live::Song& song, const LiveModel::Snapshot& snapshot) {
  const auto newest = [&](const auto& counts) {
    const live::HostSeen* found = nullptr;
    for (const live::HostSeen& host : song.hosts) {
      const auto project = snapshot.projects.find(host.pid);
      if (project != snapshot.projects.end() && counts(host, *project->second) && (found == nullptr || host.lastWork > found->lastWork)) found = &host;
    }
    return found;
  };
  if (const live::HostSeen* host = newest(isWhole)) return host;
  // "samuel-piano" can be where all of it is written, when the project says so.
  return newest([&](const live::HostSeen& host, const Project& project) {
    return tracksWithMusic(project) >= kWholeSong && live::isSongItself(host.project, host.song.empty() ? song.title : host.song);
  });
}

}  // namespace

bool SongLine::isFrom(long long pid, const std::string& track) const {
  return std::any_of(sources.begin(), sources.end(), [&](const Source& source) { return source.pid == pid && source.track == track; });
}

bool SongLine::isHeardIn(long long pid, const std::vector<std::string>& sounding) const {
  return std::any_of(sources.begin(), sources.end(), [&](const Source& source) {
    return source.pid == pid && (sounding.empty() || std::find(sounding.begin(), sounding.end(), source.name) != sounding.end());
  });
}

SongLines SongLines::of(const live::Song& song, const LiveModel::Snapshot& snapshot) {
  SongLines out;
  // What there is to hear of an instrument: what the agent has handed over, else the newest
  // recording of all of it, else the newest one.
  const std::vector<live::Take> together = song.together();
  std::map<std::string, std::string> whole;
  std::map<std::string, std::string> tried;
  for (const live::Take& take : together) whole.emplace(files::lowerCase(take.what), take.id);
  for (const live::Take& take : song.recordings)
    if (!take.what.empty()) tried.emplace(files::lowerCase(take.what), take.id);
  const auto takeOf = [&](const std::vector<std::string>& names) {
    for (const auto* takes : {&whole, &tried})
      for (const std::string& name : names)
        if (const auto found = takes->find(files::lowerCase(name)); found != takes->end()) return found->second;
    return std::string();
  };

  // Of two for one instrument: the finished one, all of it before a few bars, the newer one.
  const auto isBetter = [&](const std::string& id, const std::string& than) {
    const live::Take* one = song.findTake(id);
    const live::Take* other = song.findTake(than);
    if (one == nullptr || other == nullptr) return one != nullptr;
    const auto rank = [&](const live::Take& take) {
      const bool all = std::any_of(together.begin(), together.end(), [&](const live::Take& each) { return each.id == take.id; });
      return std::tuple(all, take.handed, take.at);
    };
    return rank(*one) > rank(*other);
  };
  std::set<std::string> known;  // takes of a line that has a better one

  out.main = mainHost(song, snapshot);
  std::vector<const live::HostSeen*> hosts;
  if (out.main != nullptr) hosts.push_back(out.main);
  for (const live::HostSeen* host : hostsToShow(song, snapshot.projects))
    // An earlier state of the song, or another way to mix it.
    if (host != out.main && !isWhole(*host, *snapshot.projects.at(host->pid))) hosts.push_back(host);

  double longest = -1;
  for (const live::HostSeen* host : hosts) {
    const auto project = snapshot.projects.at(host->pid);
    const auto sounds = snapshot.sounds.find(host->pid);
    const bool isMain = host == out.main;
    std::map<const Track*, const Track*> notes;
    for (const Track& track : project->tracks)
      if (const Track* audio = recordedAs(*project, track)) notes[audio] = &track;
    const auto isNotes = [&](const Track& track) { return std::any_of(notes.begin(), notes.end(), [&](const auto& each) { return each.second == &track; }); };
    const auto shown = std::count_if(project->tracks.begin(), project->tracks.end(), [&](const Track& track) { return !isBus(*project, track) && !isNotes(track); });
    for (const Track& track : project->tracks) {
      if (isBus(*project, track)) continue;
      if (isNotes(track)) continue;
      SongLine line;
      std::string name = track.name;
      const bool ofPart = !isMain && !host->part.empty();
      if (ofPart) name = shown > 1 && track.name.size() >= kTellingName ? host->part + ": " + track.name : track.name.size() < kTellingName ? host->part : track.name;
      // A host for one instrument is about that one, whatever its script calls the track.
      line.take = takeOf(ofPart ? std::vector{name, track.name, host->part} : std::vector{name, track.name});
      const SongLine::Source source{host->pid, host->number, track.id, track.name};
      // The same instrument, in the project of its own or in another one.
      const auto alike = [&](const std::string& called) {
        return std::find_if(out.lines.begin(), out.lines.end(), [&](const SongLine& other) {
          const bool here = std::any_of(other.sources.begin(), other.sources.end(), [&](const SongLine::Source& each) { return each.pid == host->pid; });
          return !here && files::lowerCase(toStd(other.name)) == files::lowerCase(called);
        });
      };
      auto same = alike(name);
      // "Trompas" of the mix, in "Metais: Trompas"; "Violas" of the mix, in the track "Violas Legato"
      // of the host for the violas.
      if (same == out.lines.end() && ofPart && track.name.size() >= kTellingName) same = alike(track.name);
      if (same == out.lines.end() && ofPart && shown == 1) same = alike(host->part);
      if (same != out.lines.end()) {
        same->sources.push_back(source);
        if (isBetter(line.take, same->take)) std::swap(same->take, line.take);
        known.insert(line.take);
        continue;
      }
      line.key = (isMain ? std::string("song") : partOf(*host)) + "\n" + track.id;
      line.name = toJuce(name);
      line.family = live::familyOf(track.name.size() < kTellingName ? host->part : track.name);
      if (line.family == live::Family::Other) line.family = live::familyOf(name);
      line.sources = {source};
      line.project = project;
      line.data = &track;
      if (const auto found = notes.find(&track); found != notes.end()) line.sources.push_back({host->pid, host->number, found->second->id, found->second->name});
      if (sounds != snapshot.sounds.end())
        if (const auto sound = sounds->second.find(track.id); sound != sounds->second.end()) line.sound = sound->second;
      // One that somebody has chosen; the first tracks of all projects have the same few.
      bool chosen = !track.color.empty();
      for (std::size_t i = 0; i < project->tracks.size() && chosen; ++i) chosen = track.color != defaultTrackColor(i);
      if (chosen) line.colour = theme::trackColour(toJuce(track.color));
      out.lines.push_back(std::move(line));
    }
    if (const double end = endOf(*project); end > longest && (isMain || out.main == nullptr)) {
      longest = end;
      out.ruler = project;
    }
    out.seconds = std::max(out.seconds, endOf(*project));
  }

  // What the agent has handed over and no project is known of.
  for (const live::Take& take : together) {
    const std::string name = files::lowerCase(take.what);
    if (name.empty()) continue;
    out.seconds = std::max(out.seconds, take.startSec + take.seconds);
    if (known.count(take.id) != 0) continue;
    if (std::any_of(out.lines.begin(), out.lines.end(), [&](const SongLine& line) { return line.take == take.id || files::lowerCase(toStd(line.name)) == name; })) continue;
    // Of a host with several tracks, which each have a line.
    if (std::any_of(out.lines.begin(), out.lines.end(), [&](const SongLine& line) { return files::lowerCase(toStd(line.name)).starts_with(name + ": "); })) continue;
    SongLine line;
    line.key = "take\n" + name;
    line.name = toJuce(take.what);
    line.family = live::familyOf(take.what);
    line.take = take.id;
    out.lines.push_back(std::move(line));
  }

  // As in a score, and each family together.
  std::stable_sort(out.lines.begin(), out.lines.end(), [](const SongLine& a, const SongLine& b) { return a.family < b.family; });
  std::map<live::Family, int> inFamily;
  std::set<std::string> names;
  for (SongLine& line : out.lines) {
    const int which = inFamily[line.family]++;
    if (line.colour.isTransparent()) line.colour = look::familyColour(line.family, which);
    line.line = files::lowerCase(toStd(line.name));
    for (int again = 2; !names.insert(line.line).second; ++again) line.line = files::lowerCase(toStd(line.name)) + " " + std::to_string(again);
  }
  return out;
}

SongLines::Voices SongLines::voice(const live::Song& song, const SongLine& line) const {
  Voices out;
  // In the mix it is what the track of that project says; before there is one, the recording.
  const bool inMix = line.sound != nullptr && (main != nullptr || line.take.empty());
  if (!inMix) {
    const live::Take* take = line.take.empty() ? nullptr : song.findTake(line.take);
    if (take == nullptr) return out;
    out.takes = {*take};
  } else {
    live::Take take;
    take.id = trackId(line);
    take.kind = live::Take::Kind::Part;
    take.what = toStd(line.name);
    take.alone = true;
    take.seconds = line.sound->seconds;
    out.tracks[take.id] = line.sound;
    out.takes = {std::move(take)};
  }
  out.lines = {line.line};
  out.with = {{line.line, line.line}};
  return out;
}

SongLines::Voices SongLines::voices(const live::Song& song, const Rendered& rendered) const {
  const auto isIn = [&](const SongLine::Source& source) {
    if (source.pid != rendered.pid || rendered.tracks.count(source.track) == 0) return false;
    const auto name = rendered.names.find(source.track);
    return source.number == rendered.number || (name != rendered.names.end() && name->second == source.name);
  };
  Voices out;
  std::map<std::string, std::string> there;  // takes, and of which line
  std::set<std::string> whole;  // not a few bars of something, tried out
  for (const live::Take& take : song.together()) whole.insert(take.id);
  for (const SongLine& line : lines) {
    if (line.data != nullptr && line.data->mute) continue;
    Voices one;
    if (rendered.tracks.empty())
      one = voice(song, line);
    else if (const auto source = std::find_if(line.sources.begin(), line.sources.end(), isIn); source != line.sources.end())
      one.takes = {rendered.tracks.at(source->track)};  // else it is not in that version
    if (!one.takes.empty() && one.tracks.empty() && rendered.tracks.empty() && whole.count(one.takes.front().id) == 0) continue;
    if (one.takes.empty()) continue;
    // One recording of several tracks is heard once.
    const auto [first, isNew] = there.try_emplace(one.takes.front().id, line.line);
    out.with[line.line] = first->second;
    if (!isNew) continue;
    out.takes.push_back(std::move(one.takes.front()));
    out.lines.push_back(line.line);
    out.tracks.merge(one.tracks);
  }
  return out;
}

std::vector<const SongLine*> SongLines::called(const std::string& name) const {
  const std::string meant = files::lowerCase(name);
  if (const SongLine* line = find(meant)) return {line};
  std::vector<const SongLine*> out;
  for (const SongLine& line : lines) {
    const bool inPart = line.line.ends_with(": " + meant) || line.line.starts_with(meant + ": ");
    if (inPart || files::lowerCase(toStd(line.name)) == meant) out.push_back(&line);
  }
  return out;
}

const SongLine* SongLines::find(const std::string& line) const {
  const auto found = std::find_if(lines.begin(), lines.end(), [&](const SongLine& each) { return each.line == line; });
  return found == lines.end() ? nullptr : &*found;
}

}  // namespace maxdaw::ui
