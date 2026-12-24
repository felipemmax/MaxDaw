#include "core/model/Validation.h"

#include <cctype>
#include <cmath>
#include <map>
#include <set>

#include "core/commands/CommandError.h"
#include "core/util/Text.h"

namespace maxdaw {

namespace {

using text::formatNumber;

long long idNumber(std::string_view id) {
  long long n = 0;
  for (std::size_t i = 1; i < id.size(); ++i) n = n * 10 + (id[i] - '0');
  return n;
}

bool isPowerOfTwo(int n) { return n > 0 && (n & (n - 1)) == 0; }

bool isColor(const std::string& s) {
  if (s.size() != 7 || s[0] != '#') return false;
  for (std::size_t i = 1; i < s.size(); ++i)
    if (!std::isxdigit(static_cast<unsigned char>(s[i]))) return false;
  return true;
}

class Checker {
 public:
  explicit Checker(const Project& project) : project_(project) {}

  std::vector<std::string> run() {
    checkGlobals();
    checkTempo();
    checkTimeSig();
    for (const auto& marker : project_.markers) {
      checkId(marker.id, idPrefix::marker, "marker");
      finite("marker " + marker.id, "beat", marker.beat);
      if (!(marker.length >= 0)) add("marker " + marker.id + ": length must be >= 0");
    }
    for (const auto& slot : project_.master.fx) {
      checkSlot(slot, "master");
      checkEffectRouting(slot, "master", kMasterId);
    }
    range("master", "volumeDb", project_.master.volumeDb, limits::minVolumeDb, limits::maxVolumeDb);
    for (const auto& track : project_.tracks) checkTrack(track);
    checkRouting();
    for (const auto& comment : project_.comments) checkComment(comment);
    return std::move(problems_);
  }

 private:
  void add(std::string problem) { problems_.push_back(std::move(problem)); }

  bool finite(const std::string& where, const char* field, double value) {
    if (std::isfinite(value)) return true;
    add(where + ": " + field + " is not a finite number");
    return false;
  }

  void range(const std::string& where, const char* field, double value, double lo, double hi) {
    if (!finite(where, field, value)) return;
    if (value < lo || value > hi)
      add(where + ": " + field + " " + formatNumber(value) + " is outside " + formatNumber(lo) + ".." +
          formatNumber(hi));
  }

  void checkId(const std::string& id, char prefix, const char* kind) {
    if (!isWellFormedId(id, prefix)) {
      add(std::string(kind) + " id '" + id + "' must be '" + std::string(1, prefix) + "<number>'");
      return;
    }
    if (!ids_.insert(id).second) add("duplicate id '" + id + "'");
    if (idNumber(id) >= project_.nextId)
      add("id '" + id + "' is not below nextId " + std::to_string(project_.nextId));
  }

  void checkGlobals() {
    if (project_.nextId < 1) add("nextId must be >= 1");
    range("project", "sampleRate", project_.sampleRate, limits::minSampleRate, limits::maxSampleRate);
    finite("loop", "start", project_.loop.start);
    finite("loop", "end", project_.loop.end);
    if (project_.loop.start < 0) add("loop: start must be >= 0");
    if (project_.loop.end < project_.loop.start) add("loop: end is before start");
    if (project_.loop.enabled && !(project_.loop.end > project_.loop.start))
      add("loop: an enabled loop needs end > start");
  }

  void checkTempo() {
    if (project_.tempo.empty()) {
      add("tempo: at least one point is required");
      return;
    }
    if (project_.tempo.front().beat != 0) add("tempo: the first point must be at beat 0");
    for (std::size_t i = 0; i < project_.tempo.size(); ++i) {
      const auto& point = project_.tempo[i];
      const std::string where = "tempo[" + std::to_string(i) + "]";
      finite(where, "beat", point.beat);
      range(where, "bpm", point.bpm, limits::minBpm, limits::maxBpm);
      if (i > 0 && !(point.beat > project_.tempo[i - 1].beat))
        add(where + ": points must be sorted by strictly increasing beat");
    }
  }

  void checkTimeSig() {
    if (project_.timeSig.empty()) {
      add("timeSig: at least one point is required");
      return;
    }
    if (project_.timeSig.front().beat != 0) add("timeSig: the first point must be at beat 0");
    for (std::size_t i = 0; i < project_.timeSig.size(); ++i) {
      const auto& point = project_.timeSig[i];
      const std::string where = "timeSig[" + std::to_string(i) + "]";
      finite(where, "beat", point.beat);
      if (point.num < 1 || point.num > limits::maxTimeSigNum)
        add(where + ": num " + std::to_string(point.num) + " is outside 1.." +
            std::to_string(limits::maxTimeSigNum));
      if (!isPowerOfTwo(point.den) || point.den > limits::maxTimeSigDen)
        add(where + ": den " + std::to_string(point.den) + " must be a power of two up to " +
            std::to_string(limits::maxTimeSigDen));
      if (i > 0 && !(point.beat > project_.timeSig[i - 1].beat))
        add(where + ": points must be sorted by strictly increasing beat");
    }
  }

  void checkSlot(const PluginSlot& slot, const std::string& owner) {
    checkId(slot.id, idPrefix::pluginSlot, "plugin slot");
    if (slot.plugin.empty()) add(owner + " slot " + slot.id + ": plugin is empty");
  }

  // `where` names the owner in messages; `ownerId` is its track id, or "master".
  void checkEffectRouting(const PluginSlot& slot, const std::string& where, const std::string& ownerId) {
    if (!slot.outputs.empty()) add(where + " slot " + slot.id + ": only an instrument can route extra outputs");
    if (slot.sidechain.empty()) return;
    if (slot.sidechain == ownerId)
      add(where + " slot " + slot.id + ": the sidechain source cannot be the track the effect is on");
    else if (project_.findTrack(slot.sidechain) == nullptr)
      add(where + " slot " + slot.id + ": sidechain '" + slot.sidechain + "' is not a track id");
  }

  void checkInstrumentRouting(const PluginSlot& slot, const std::string& where, const std::string& ownerId) {
    if (!slot.sidechain.empty()) add(where + " slot " + slot.id + ": only an effect can have a sidechain source");
    std::set<int> seen;
    for (const auto& route : slot.outputs) {
      const std::string label = where + " slot " + slot.id + " output " + std::to_string(route.output);
      if (route.output < 2 || route.output > limits::maxPluginOutputs)
        add(label + ": an extra output is numbered 2.." + std::to_string(limits::maxPluginOutputs) + " (1 is the main output)");
      if (!seen.insert(route.output).second) add(label + ": routed twice; an output plays into one track");
      if (route.to == ownerId)
        add(label + ": cannot play into the instrument's own track");
      else if (project_.findTrack(route.to) == nullptr)
        add(label + ": destination '" + route.to + "' is not a track id");
    }
  }

  void checkClip(const Clip& clip, const std::string& trackId) {
    checkId(clip.id, idPrefix::clip, "clip");
    const std::string where = "clip " + clip.id + " (track " + trackId + ")";
    if (finite(where, "start", clip.start) && clip.start < 0) add(where + ": start must be >= 0");
    if (finite(where, "length", clip.length) && !(clip.length > 0)) add(where + ": length must be > 0");

    if (clip.type == ClipType::Audio) {
      if (clip.file.empty()) add(where + ": audio clip has no file");
      if (finite(where, "offsetSec", clip.offsetSec) && clip.offsetSec < 0)
        add(where + ": offsetSec must be >= 0");
      range(where, "gainDb", clip.gainDb, limits::minVolumeDb, limits::maxVolumeDb);
      if (finite(where, "fadeIn", clip.fadeIn) && clip.fadeIn < 0) add(where + ": fadeIn must be >= 0");
      if (finite(where, "fadeOut", clip.fadeOut) && clip.fadeOut < 0) add(where + ": fadeOut must be >= 0");
      if (!clip.notes.empty() || !clip.cc.empty() || !clip.bend.empty())
        add(where + ": audio clip must not contain MIDI events");
      return;
    }

    // One message per kind of problem keeps the report short for clips with many events.
    std::size_t badNotes = 0, badCc = 0, badBend = 0;
    for (const auto& note : clip.notes) {
      const bool ok = std::isfinite(note.start) && std::isfinite(note.length) && note.start >= 0 &&
                      note.length > 0 && note.pitch >= 0 && note.pitch <= 127 && note.velocity >= 1 &&
                      note.velocity <= 127;
      if (!ok) ++badNotes;
    }
    for (const auto& event : clip.cc) {
      const bool ok = std::isfinite(event.beat) && event.beat >= 0 && event.controller >= 0 &&
                      event.controller <= 127 && event.value >= 0 && event.value <= 127;
      if (!ok) ++badCc;
    }
    for (const auto& event : clip.bend) {
      const bool ok = std::isfinite(event.beat) && event.beat >= 0 && event.value >= -8192 && event.value <= 8191;
      if (!ok) ++badBend;
    }
    if (badNotes > 0)
      add(where + ": " + std::to_string(badNotes) +
          " note(s) out of range (need start >= 0, length > 0, pitch 0..127, velocity 1..127)");
    if (badCc > 0)
      add(where + ": " + std::to_string(badCc) + " cc event(s) out of range (need beat >= 0, controller and value 0..127)");
    if (badBend > 0)
      add(where + ": " + std::to_string(badBend) + " bend event(s) out of range (need beat >= 0, value -8192..8191)");
  }

  void checkTrack(const Track& track) {
    checkId(track.id, idPrefix::track, "track");
    const std::string where = "track " + track.id;
    range(where, "volumeDb", track.volumeDb, limits::minVolumeDb, limits::maxVolumeDb);
    range(where, "pan", track.pan, -1, 1);
    if (!track.color.empty() && !isColor(track.color))
      add(where + ": color '" + track.color + "' must be '#RRGGBB'");

    if (track.output != kMasterId) {
      if (track.output == track.id)
        add(where + ": output cannot be the track itself");
      else if (project_.findTrack(track.output) == nullptr)
        add(where + ": output '" + track.output + "' is neither 'master' nor a track id");
    }
    for (const auto& send : track.sends) {
      checkId(send.id, idPrefix::send, "send");
      range(where + " send " + send.id, "gainDb", send.gainDb, limits::minVolumeDb, limits::maxVolumeDb);
      if (send.to == track.id)
        add(where + " send " + send.id + ": cannot send to the track itself");
      else if (project_.findTrack(send.to) == nullptr)
        add(where + " send " + send.id + ": destination '" + send.to + "' is not a track id");
    }
    if (track.instrument) {
      checkSlot(*track.instrument, where);
      checkInstrumentRouting(*track.instrument, where, track.id);
    }
    for (const auto& slot : track.fx) {
      checkSlot(slot, where);
      checkEffectRouting(slot, where, track.id);
    }
    for (const auto& lane : track.automation) {
      checkId(lane.id, idPrefix::automation, "automation lane");
      if (lane.target.empty()) add(where + " automation " + lane.id + ": target is empty");
      for (std::size_t i = 0; i < lane.points.size(); ++i) {
        const auto& point = lane.points[i];
        if (!std::isfinite(point.beat) || !std::isfinite(point.value) ||
            (i > 0 && point.beat < lane.points[i - 1].beat)) {
          add(where + " automation " + lane.id + ": points must be finite and sorted by beat");
          break;
        }
      }
    }
    for (const auto& clip : track.clips) checkClip(clip, track.id);
  }

  // Anchor targets are deliberately not checked: a comment whose track, clip or slot
  // was deleted stays (orphaned) so nobody's request silently disappears.
  void checkComment(const Comment& comment) {
    checkId(comment.id, idPrefix::comment, "comment");
    const std::string where = "comment " + comment.id;
    const auto& anchor = comment.anchor;
    // Clip-relative positions may sit before the clip start (after a left trim).
    if (anchor.start && finite(where, "start", *anchor.start) && anchor.clip.empty() && *anchor.start < 0)
      add(where + ": start must be >= 0");
    if (anchor.end) {
      if (!anchor.start)
        add(where + ": end needs a start");
      else if (finite(where, "end", *anchor.end) && !(*anchor.end > *anchor.start))
        add(where + ": end must be after start");
    }
    if (anchor.pitchLow && (*anchor.pitchLow < 0 || *anchor.pitchLow > 127))
      add(where + ": pitchLow must be 0..127");
    if (anchor.pitchHigh && (*anchor.pitchHigh < 0 || *anchor.pitchHigh > 127))
      add(where + ": pitchHigh must be 0..127");
    if (anchor.pitchLow && anchor.pitchHigh && *anchor.pitchHigh < *anchor.pitchLow)
      add(where + ": pitchHigh is below pitchLow");
    if (!anchor.param.empty() && anchor.slot.empty()) add(where + ": param needs a slot");
    if (comment.status != commentStatus::open && comment.status != commentStatus::done &&
        comment.status != commentStatus::wontdo)
      add(where + ": status '" + comment.status + "' must be open, done or wontdo");
    if (comment.assignee != "agent" && comment.assignee != "human" && comment.assignee != "any")
      add(where + ": assignee '" + comment.assignee + "' must be agent, human or any");
    if (comment.authorKind != "agent" && comment.authorKind != "human")
      add(where + ": authorKind '" + comment.authorKind + "' must be agent or human");
  }

  void checkRouting() {
    if (!routingOrder(project_))
      add("routing: outputs, sends, sidechains and extra plugin outputs form a cycle; a track may not feed itself");
  }

  const Project& project_;
  std::vector<std::string> problems_;
  std::set<std::string> ids_;
};

}  // namespace

bool isWellFormedId(std::string_view id, char prefix) {
  if (id.size() < 2 || id.size() > 18 || id[0] != prefix || id[1] == '0') return false;
  for (std::size_t i = 1; i < id.size(); ++i)
    if (id[i] < '0' || id[i] > '9') return false;
  return true;
}

std::vector<std::string> validateProject(const Project& project) { return Checker(project).run(); }

void requireValidProject(const Project& project) {
  const auto problems = validateProject(project);
  if (problems.empty()) return;
  constexpr std::size_t maxShown = 5;
  std::string message = "Invalid project: ";
  for (std::size_t i = 0; i < problems.size() && i < maxShown; ++i) {
    if (i > 0) message += "; ";
    message += problems[i];
  }
  if (problems.size() > maxShown)
    message += "; and " + std::to_string(problems.size() - maxShown) + " more problem(s)";
  throw CommandError(errc::invalid, message, "Nothing was changed. Fix the values and retry.");
}

std::optional<std::vector<std::string>> routingOrder(const Project& project) {
  // Kahn's algorithm over edges source -> destination. Ties keep project order so
  // the result is deterministic.
  std::map<std::string, std::size_t> indexOf;
  for (std::size_t i = 0; i < project.tracks.size(); ++i) indexOf.emplace(project.tracks[i].id, i);

  const std::size_t count = project.tracks.size();
  std::vector<std::vector<std::size_t>> feeds(count);
  std::vector<int> incoming(count, 0);
  const auto addEdge = [&](std::size_t from, const std::string& to) {
    const auto it = indexOf.find(to);
    if (it == indexOf.end()) return;  // dangling targets are reported by validateProject
    if (it->second == from) {
      ++incoming[from];  // self-loop: can never be scheduled
      return;
    }
    feeds[from].push_back(it->second);
    ++incoming[it->second];
  };
  for (std::size_t i = 0; i < count; ++i) {
    const auto& track = project.tracks[i];
    if (track.output != kMasterId) addEdge(i, track.output);
    for (const auto& send : track.sends) addEdge(i, send.to);
    if (track.instrument)
      for (const auto& route : track.instrument->outputs) addEdge(i, route.to);
    for (const auto& slot : track.fx) {
      const auto source = slot.sidechain.empty() ? indexOf.end() : indexOf.find(slot.sidechain);
      if (source != indexOf.end()) addEdge(source->second, track.id);
    }
  }

  std::vector<std::string> order;
  std::vector<bool> done(count, false);
  for (std::size_t emitted = 0; emitted < count; ++emitted) {
    std::size_t next = count;
    for (std::size_t i = 0; i < count; ++i) {
      if (!done[i] && incoming[i] == 0) {
        next = i;
        break;
      }
    }
    if (next == count) return std::nullopt;
    done[next] = true;
    order.push_back(project.tracks[next].id);
    for (const std::size_t target : feeds[next]) --incoming[target];
  }
  return order;
}

}  // namespace maxdaw
