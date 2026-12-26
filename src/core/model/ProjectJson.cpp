#include "core/model/ProjectJson.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <set>

#include "core/Version.h"
#include "core/commands/CommandError.h"
#include "core/model/JsonWriter.h"
#include "core/session/MediaFolder.h"
#include "core/util/Files.h"

namespace maxdaw {

namespace {

const char* typeName(const json& value) {
  switch (value.type()) {
    case json::value_t::null: return "null";
    case json::value_t::object: return "object";
    case json::value_t::array: return "array";
    case json::value_t::string: return "string";
    case json::value_t::boolean: return "boolean";
    case json::value_t::number_integer:
    case json::value_t::number_unsigned:
    case json::value_t::number_float: return "number";
    default: return "binary";
  }
}

[[noreturn]] void typeError(const std::string& path, const char* expected, const json& actual) {
  throw CommandError(errc::invalid,
                     "project.json: " + path + ": expected " + expected + ", got " + typeName(actual),
                     "Fix the value in project.json and run project.reload.");
}

// Reads typed members of one JSON object, remembers which keys were consumed and
// hands back the rest as `extra`.
class ObjectReader {
 public:
  ObjectReader(const json& value, std::string path) : value_(value), path_(std::move(path)) {
    if (!value_.is_object()) typeError(path_, "object", value_);
  }

  const std::string& path() const { return path_; }
  std::string child(const char* key) const { return path_.empty() ? key : path_ + "." + key; }

  double number(const char* key, double fallback) {
    const json* found = take(key);
    if (found == nullptr) return fallback;
    if (!found->is_number()) typeError(child(key), "number", *found);
    return found->get<double>();
  }

  long long integer(const char* key, long long fallback) {
    const json* found = take(key);
    if (found == nullptr) return fallback;
    return toInteger(*found, child(key));
  }

  // An integer that must fit in an int: a larger value is an error, never wrapped into
  // a valid-looking one.
  int smallInteger(const char* key, int fallback) {
    const json* found = take(key);
    if (found == nullptr) return fallback;
    return toInt(*found, child(key));
  }

  bool boolean(const char* key, bool fallback) {
    const json* found = take(key);
    if (found == nullptr) return fallback;
    if (!found->is_boolean()) typeError(child(key), "boolean", *found);
    return found->get<bool>();
  }

  std::string string(const char* key, const std::string& fallback = {}) {
    const json* found = take(key);
    if (found == nullptr) return fallback;
    if (!found->is_string()) typeError(child(key), "string", *found);
    return found->get<std::string>();
  }

  // nullptr when the key is absent (or null).
  const json* array(const char* key) {
    const json* found = take(key);
    if (found != nullptr && !found->is_array()) typeError(child(key), "array", *found);
    return found;
  }

  const json* object(const char* key) {
    const json* found = take(key);
    if (found != nullptr && !found->is_object()) typeError(child(key), "object", *found);
    return found;
  }

  // Everything that was not read through the accessors above.
  json extra() const {
    json rest = json::object();
    for (const auto& item : value_.items())
      if (seen_.count(item.key()) == 0) rest[item.key()] = item.value();
    return rest;
  }

  static long long toInteger(const json& value, const std::string& path) {
    if (value.is_number_integer()) return value.get<long long>();
    if (value.is_number_float()) {
      const double d = value.get<double>();
      if (std::isfinite(d) && d == std::floor(d) && std::fabs(d) < 9.0e15) return static_cast<long long>(d);
    }
    typeError(path, "integer", value);
  }

  static int toInt(const json& value, const std::string& path) {
    const long long number = toInteger(value, path);
    if (number < std::numeric_limits<int>::min() || number > std::numeric_limits<int>::max())
      throw CommandError(errc::invalid, "project.json: " + path + ": value " + std::to_string(number) + " is out of range",
                         "Fix the value in project.json and run project.reload.");
    return static_cast<int>(number);
  }

 private:
  const json* take(const char* key) {
    seen_.insert(key);
    const auto it = value_.find(key);
    if (it == value_.end() || it->is_null()) return nullptr;
    return &*it;
  }

  const json& value_;
  std::string path_;
  std::set<std::string> seen_;
};

std::string indexPath(const std::string& base, std::size_t index) {
  return base + "[" + std::to_string(index) + "]";
}

// A "[n, n, ...]" row with between minSize and maxSize numbers.
const json& numberRow(const json& row, const std::string& path, std::size_t minSize, std::size_t maxSize,
                      const char* shape) {
  if (!row.is_array()) typeError(path, shape, row);
  if (row.size() < minSize || row.size() > maxSize)
    throw CommandError(errc::invalid,
                       "project.json: " + path + ": expected " + shape + ", got an array of " +
                           std::to_string(row.size()),
                       "Fix the value in project.json and run project.reload.");
  for (std::size_t i = 0; i < row.size(); ++i)
    if (!row[i].is_number()) typeError(indexPath(path, i), "number", row[i]);
  return row;
}

int rowInt(const json& row, std::size_t index, const std::string& path) {
  return ObjectReader::toInt(row[index], indexPath(path, index));
}

template <typename T, typename Fn>
std::vector<T> readArray(const json* array, const std::string& path, Fn&& readElement) {
  std::vector<T> out;
  if (array == nullptr) return out;
  out.reserve(array->size());
  for (std::size_t i = 0; i < array->size(); ++i) out.push_back(readElement((*array)[i], indexPath(path, i)));
  return out;
}

PluginSlot readSlot(const json& value, const std::string& path) {
  ObjectReader reader(value, path);
  PluginSlot slot;
  slot.id = reader.string("id");
  slot.plugin = reader.string("plugin");
  slot.bypass = reader.boolean("bypass", false);
  slot.state = reader.string("state");
  if (!files::staysInside(slot.state)) slot.state.clear();  // it is read from and copied: only ever below the project
  slot.preset = reader.string("preset");
  slot.sidechain = reader.string("sidechain");
  slot.outputs = readArray<OutputRoute>(reader.array("outputs"), reader.child("outputs"),
                                        [](const json& element, const std::string& elementPath) {
                                          ObjectReader routeReader(element, elementPath);
                                          OutputRoute route;
                                          route.output = routeReader.smallInteger("output", 0);
                                          route.to = routeReader.string("to");
                                          route.extra = routeReader.extra();
                                          return route;
                                        });
  slot.extra = reader.extra();
  return slot;
}

Clip readClip(const json& value, const std::string& path) {
  ObjectReader reader(value, path);
  Clip clip;
  clip.id = reader.string("id");
  const std::string type = reader.string("type", "midi");
  if (type == "midi")
    clip.type = ClipType::Midi;
  else if (type == "audio")
    clip.type = ClipType::Audio;
  else
    throw CommandError(errc::invalid,
                       "project.json: " + reader.child("type") + ": '" + type + "' is not 'midi' or 'audio'",
                       "Fix the value in project.json and run project.reload.");
  clip.name = reader.string("name");
  clip.start = reader.number("start", 0);
  clip.length = reader.number("length", 4);

  clip.notes = readArray<Note>(reader.array("notes"), reader.child("notes"),
                               [](const json& row, const std::string& rowPath) {
                                 numberRow(row, rowPath, 3, 4, "[start, length, pitch, velocity]");
                                 Note note;
                                 note.start = row[0].get<double>();
                                 note.length = row[1].get<double>();
                                 note.pitch = rowInt(row, 2, rowPath);
                                 note.velocity = row.size() > 3 ? rowInt(row, 3, rowPath) : 100;
                                 return note;
                               });
  clip.cc = readArray<CcEvent>(reader.array("cc"), reader.child("cc"),
                               [](const json& row, const std::string& rowPath) {
                                 numberRow(row, rowPath, 3, 3, "[beat, controller, value]");
                                 return CcEvent{row[0].get<double>(), rowInt(row, 1, rowPath),
                                                rowInt(row, 2, rowPath)};
                               });
  clip.bend = readArray<BendEvent>(reader.array("bend"), reader.child("bend"),
                                   [](const json& row, const std::string& rowPath) {
                                     numberRow(row, rowPath, 2, 2, "[beat, value]");
                                     return BendEvent{row[0].get<double>(), rowInt(row, 1, rowPath)};
                                   });

  clip.file = reader.string("file");
  clip.offsetSec = reader.number("offsetSec", 0);
  clip.gainDb = reader.number("gainDb", 0);
  clip.fadeIn = reader.number("fadeIn", 0);
  clip.fadeOut = reader.number("fadeOut", 0);
  clip.extra = reader.extra();
  return clip;
}

Track readTrack(const json& value, const std::string& path, std::size_t index) {
  ObjectReader reader(value, path);
  Track track;
  track.id = reader.string("id");
  track.name = reader.string("name");
  track.color = reader.string("color", defaultTrackColor(index));
  track.volumeDb = reader.number("volumeDb", 0);
  track.pan = reader.number("pan", 0);
  track.mute = reader.boolean("mute", false);
  track.solo = reader.boolean("solo", false);
  track.arm = reader.boolean("arm", false);
  track.output = reader.string("output", kMasterId);
  track.sends = readArray<Send>(reader.array("sends"), reader.child("sends"),
                                [](const json& element, const std::string& elementPath) {
                                  ObjectReader sendReader(element, elementPath);
                                  Send send;
                                  send.id = sendReader.string("id");
                                  send.to = sendReader.string("to");
                                  send.gainDb = sendReader.number("gainDb", 0);
                                  send.pre = sendReader.boolean("pre", false);
                                  send.extra = sendReader.extra();
                                  return send;
                                });
  if (const json* instrument = reader.object("instrument"))
    track.instrument = readSlot(*instrument, reader.child("instrument"));
  track.fx = readArray<PluginSlot>(reader.array("fx"), reader.child("fx"), readSlot);
  track.automation = readArray<AutomationLane>(
      reader.array("automation"), reader.child("automation"),
      [](const json& element, const std::string& elementPath) {
        ObjectReader laneReader(element, elementPath);
        AutomationLane lane;
        lane.id = laneReader.string("id");
        lane.target = laneReader.string("target");
        lane.points = readArray<AutomationPoint>(
            laneReader.array("points"), laneReader.child("points"),
            [](const json& row, const std::string& rowPath) {
              numberRow(row, rowPath, 2, 2, "[beat, value]");
              return AutomationPoint{row[0].get<double>(), row[1].get<double>()};
            });
        lane.extra = laneReader.extra();
        return lane;
      });
  track.clips = readArray<Clip>(reader.array("clips"), reader.child("clips"), readClip);
  track.extra = reader.extra();
  return track;
}

std::optional<int> optionalInt(ObjectReader& reader, const char* key) {
  const long long missing = std::numeric_limits<long long>::min();
  const long long value = reader.integer(key, missing);
  if (value == missing) return std::nullopt;
  return static_cast<int>(std::clamp<long long>(value, -1000000, 1000000));
}

std::optional<double> optionalNumber(ObjectReader& reader, const char* key) {
  const double value = reader.number(key, std::numeric_limits<double>::quiet_NaN());
  if (std::isnan(value)) return std::nullopt;
  return value;
}

std::vector<std::string> readStrings(const json* array, const std::string& path) {
  return readArray<std::string>(array, path, [](const json& element, const std::string& elementPath) {
    if (!element.is_string()) typeError(elementPath, "string", element);
    return element.get<std::string>();
  });
}

Comment readComment(const json& value, const std::string& path) {
  ObjectReader reader(value, path);
  Comment comment;
  comment.id = reader.string("id");
  if (const json* anchor = reader.object("anchor")) {
    ObjectReader anchorReader(*anchor, reader.child("anchor"));
    comment.anchor.track = anchorReader.string("track");
    comment.anchor.clip = anchorReader.string("clip");
    comment.anchor.slot = anchorReader.string("slot");
    comment.anchor.param = anchorReader.string("param");
    comment.anchor.start = optionalNumber(anchorReader, "start");
    comment.anchor.end = optionalNumber(anchorReader, "end");
    comment.anchor.pitchLow = optionalInt(anchorReader, "pitchLow");
    comment.anchor.pitchHigh = optionalInt(anchorReader, "pitchHigh");
  }
  comment.text = reader.string("text");
  comment.author = reader.string("author");
  comment.authorKind = reader.string("authorKind", "agent");
  comment.createdAt = reader.string("createdAt");
  comment.updatedAt = reader.string("updatedAt", comment.createdAt);
  comment.status = reader.string("status", commentStatus::open);
  comment.assignee = reader.string("assignee", "agent");
  comment.tags = readStrings(reader.array("tags"), reader.child("tags"));
  comment.replies = readArray<CommentMessage>(
      reader.array("replies"), reader.child("replies"), [](const json& element, const std::string& elementPath) {
        ObjectReader replyReader(element, elementPath);
        CommentMessage reply;
        reply.author = replyReader.string("author");
        reply.authorKind = replyReader.string("authorKind", "agent");
        reply.at = replyReader.string("at");
        reply.text = replyReader.string("text");
        reply.extra = replyReader.extra();
        return reply;
      });
  comment.resolution = reader.string("resolution");
  comment.resolvedBy = reader.string("resolvedBy");
  comment.label = reader.string("label");
  comment.extra = reader.extra();
  return comment;
}

// Appends keys the model does not know after the known ones.
void appendExtra(ordered_json& target, const json& extra) {
  if (!extra.is_object()) return;
  for (const auto& item : extra.items())
    if (!target.contains(item.key())) target[item.key()] = ordered_json(item.value());
}

long long numericSuffix(const std::string& id) {
  if (id.size() < 2 || id.size() > 18) return 0;
  long long n = 0;
  for (std::size_t i = 1; i < id.size(); ++i) {
    if (id[i] < '0' || id[i] > '9') return 0;
    n = n * 10 + (id[i] - '0');
  }
  return n;
}

// Highest id number in use; lets a hand-edited file add ids without bumping nextId.
long long highestIdNumber(const Project& project) {
  long long highest = 0;
  const auto see = [&](const std::string& id) { highest = std::max(highest, numericSuffix(id)); };
  for (const auto& marker : project.markers) see(marker.id);
  for (const auto& comment : project.comments) see(comment.id);
  project.forEachSlot([&](const PluginSlot& slot) { see(slot.id); });
  for (const auto& track : project.tracks) {
    see(track.id);
    for (const auto& send : track.sends) see(send.id);
    for (const auto& lane : track.automation) see(lane.id);
    for (const auto& clip : track.clips) see(clip.id);
  }
  return highest;
}

}  // namespace

const char* clipTypeName(ClipType type) { return type == ClipType::Audio ? "audio" : "midi"; }

ordered_json slotToJson(const PluginSlot& slot) {
  ordered_json j;
  j["id"] = slot.id;
  j["plugin"] = slot.plugin;
  j["bypass"] = slot.bypass;
  if (!slot.state.empty()) j["state"] = slot.state;
  if (!slot.preset.empty()) j["preset"] = slot.preset;
  if (!slot.sidechain.empty()) j["sidechain"] = slot.sidechain;
  if (!slot.outputs.empty()) {
    ordered_json outputs = ordered_json::array();
    for (const auto& route : slot.outputs) {
      ordered_json r;
      r["output"] = route.output;
      r["to"] = route.to;
      appendExtra(r, route.extra);
      outputs.push_back(std::move(r));
    }
    j["outputs"] = std::move(outputs);
  }
  appendExtra(j, slot.extra);
  return j;
}

ordered_json commentAnchorToJson(const CommentAnchor& anchor) {
  ordered_json j = ordered_json::object();
  if (!anchor.track.empty()) j["track"] = anchor.track;
  if (!anchor.clip.empty()) j["clip"] = anchor.clip;
  if (!anchor.slot.empty()) j["slot"] = anchor.slot;
  if (!anchor.param.empty()) j["param"] = anchor.param;
  if (anchor.start) j["start"] = *anchor.start;
  if (anchor.end) j["end"] = *anchor.end;
  if (anchor.pitchLow) j["pitchLow"] = *anchor.pitchLow;
  if (anchor.pitchHigh) j["pitchHigh"] = *anchor.pitchHigh;
  return j;
}

ordered_json commentMessageToJson(const CommentMessage& message) {
  ordered_json j;
  j["author"] = message.author;
  j["authorKind"] = message.authorKind;
  j["at"] = message.at;
  j["text"] = message.text;
  appendExtra(j, message.extra);
  return j;
}

ordered_json commentToJson(const Comment& comment) {
  ordered_json j;
  j["id"] = comment.id;
  j["anchor"] = commentAnchorToJson(comment.anchor);
  j["label"] = comment.label;
  j["text"] = comment.text;
  j["author"] = comment.author;
  j["authorKind"] = comment.authorKind;
  j["assignee"] = comment.assignee;
  j["status"] = comment.status;
  if (!comment.tags.empty()) j["tags"] = comment.tags;
  j["createdAt"] = comment.createdAt;
  j["updatedAt"] = comment.updatedAt;
  if (!comment.replies.empty()) {
    ordered_json replies = ordered_json::array();
    for (const auto& reply : comment.replies) replies.push_back(commentMessageToJson(reply));
    j["replies"] = std::move(replies);
  }
  if (!comment.resolution.empty()) j["resolution"] = comment.resolution;
  if (!comment.resolvedBy.empty()) j["resolvedBy"] = comment.resolvedBy;
  appendExtra(j, comment.extra);
  return j;
}

ordered_json clipToJson(const Clip& clip, bool withEvents) {
  ordered_json j;
  j["id"] = clip.id;
  j["type"] = clipTypeName(clip.type);
  j["name"] = clip.name;
  j["start"] = clip.start;
  j["length"] = clip.length;
  if (clip.type == ClipType::Midi) {
    if (withEvents) {
      ordered_json notes = ordered_json::array();
      for (const auto& note : clip.notes)
        notes.push_back(ordered_json::array({note.start, note.length, note.pitch, note.velocity}));
      j["notes"] = std::move(notes);
      if (!clip.cc.empty()) {
        ordered_json cc = ordered_json::array();
        for (const auto& event : clip.cc)
          cc.push_back(ordered_json::array({event.beat, event.controller, event.value}));
        j["cc"] = std::move(cc);
      }
      if (!clip.bend.empty()) {
        ordered_json bend = ordered_json::array();
        for (const auto& event : clip.bend) bend.push_back(ordered_json::array({event.beat, event.value}));
        j["bend"] = std::move(bend);
      }
    } else {
      j["notes"] = clip.notes.size();
      if (!clip.cc.empty()) j["cc"] = clip.cc.size();
      if (!clip.bend.empty()) j["bend"] = clip.bend.size();
    }
  } else {
    j["file"] = clip.file;
    j["offsetSec"] = clip.offsetSec;
    j["gainDb"] = clip.gainDb;
    j["fadeIn"] = clip.fadeIn;
    j["fadeOut"] = clip.fadeOut;
  }
  appendExtra(j, clip.extra);
  return j;
}

ordered_json trackToJson(const Track& track, bool withEvents) {
  ordered_json j;
  j["id"] = track.id;
  j["name"] = track.name;
  j["color"] = track.color;
  j["volumeDb"] = track.volumeDb;
  j["pan"] = track.pan;
  j["mute"] = track.mute;
  j["solo"] = track.solo;
  j["arm"] = track.arm;
  j["output"] = track.output;
  ordered_json sends = ordered_json::array();
  for (const auto& send : track.sends) {
    ordered_json s;
    s["id"] = send.id;
    s["to"] = send.to;
    s["gainDb"] = send.gainDb;
    s["pre"] = send.pre;
    appendExtra(s, send.extra);
    sends.push_back(std::move(s));
  }
  j["sends"] = std::move(sends);
  if (track.instrument) j["instrument"] = slotToJson(*track.instrument);
  ordered_json fx = ordered_json::array();
  for (const auto& slot : track.fx) fx.push_back(slotToJson(slot));
  j["fx"] = std::move(fx);
  ordered_json automation = ordered_json::array();
  for (const auto& lane : track.automation) {
    ordered_json a;
    a["id"] = lane.id;
    a["target"] = lane.target;
    ordered_json points = ordered_json::array();
    for (const auto& point : lane.points) points.push_back(ordered_json::array({point.beat, point.value}));
    a["points"] = std::move(points);
    appendExtra(a, lane.extra);
    automation.push_back(std::move(a));
  }
  j["automation"] = std::move(automation);
  ordered_json clips = ordered_json::array();
  for (const auto& clip : track.clips) clips.push_back(clipToJson(clip, withEvents));
  j["clips"] = std::move(clips);
  appendExtra(j, track.extra);
  return j;
}

ordered_json projectToJson(const Project& project) {
  ordered_json j;
  j["format"] = kProjectFormat;
  j["version"] = kProjectFormatVersion;
  j["name"] = project.name;
  j["sampleRate"] = project.sampleRate;
  if (!project.key.empty()) j["key"] = project.key;
  if (!project.media.empty()) j["media"] = project.media;

  ordered_json tempo = ordered_json::array();
  for (const auto& point : project.tempo) {
    ordered_json t;
    t["beat"] = point.beat;
    t["bpm"] = point.bpm;
    tempo.push_back(std::move(t));
  }
  j["tempo"] = std::move(tempo);

  ordered_json timeSig = ordered_json::array();
  for (const auto& point : project.timeSig) {
    ordered_json t;
    t["beat"] = point.beat;
    t["num"] = point.num;
    t["den"] = point.den;
    timeSig.push_back(std::move(t));
  }
  j["timeSig"] = std::move(timeSig);

  ordered_json loop;
  loop["start"] = project.loop.start;
  loop["end"] = project.loop.end;
  loop["enabled"] = project.loop.enabled;
  j["loop"] = std::move(loop);

  ordered_json markers = ordered_json::array();
  for (const auto& marker : project.markers) {
    ordered_json m;
    m["id"] = marker.id;
    m["beat"] = marker.beat;
    m["name"] = marker.name;
    m["length"] = marker.length;
    appendExtra(m, marker.extra);
    markers.push_back(std::move(m));
  }
  j["markers"] = std::move(markers);

  ordered_json master;
  master["volumeDb"] = project.master.volumeDb;
  ordered_json masterFx = ordered_json::array();
  for (const auto& slot : project.master.fx) masterFx.push_back(slotToJson(slot));
  master["fx"] = std::move(masterFx);
  appendExtra(master, project.master.extra);
  j["master"] = std::move(master);

  ordered_json tracks = ordered_json::array();
  for (const auto& track : project.tracks) tracks.push_back(trackToJson(track, true));
  j["tracks"] = std::move(tracks);

  if (!project.comments.empty()) {
    ordered_json comments = ordered_json::array();
    for (const auto& comment : project.comments) comments.push_back(commentToJson(comment));
    j["comments"] = std::move(comments);
  }

  j["nextId"] = project.nextId;
  appendExtra(j, project.extra);
  return j;
}

Project projectFromJson(const json& value) {
  ObjectReader reader(value, "");
  const std::string format = reader.string("format");
  if (format != kProjectFormat)
    throw CommandError(errc::invalid,
                       "Not a MaxDaw project: \"format\" is '" + format + "', expected '" + kProjectFormat + "'",
                       "A project is a directory containing project.json; create one with project.new.");
  const long long version = reader.integer("version", kProjectFormatVersion);
  if (version > kProjectFormatVersion)
    throw CommandError(errc::unsupported,
                       "project.json has format version " + std::to_string(version) + "; this build reads up to " +
                           std::to_string(kProjectFormatVersion),
                       "Open the project with a newer MaxDaw.");

  Project project;
  project.name = reader.string("name", "Untitled");
  project.sampleRate = reader.number("sampleRate", 48000);
  project.key = reader.string("key");
  // It becomes a folder name: anything else in a file from somewhere else is dropped.
  project.media = reader.string("media");
  if (!media::isValidId(project.media)) project.media.clear();

  if (const json* tempo = reader.array("tempo")) {
    project.tempo = readArray<TempoPoint>(tempo, "tempo", [](const json& element, const std::string& path) {
      ObjectReader pointReader(element, path);
      return TempoPoint{pointReader.number("beat", 0), pointReader.number("bpm", 120)};
    });
  }
  if (const json* timeSig = reader.array("timeSig")) {
    project.timeSig =
        readArray<TimeSigPoint>(timeSig, "timeSig", [](const json& element, const std::string& path) {
          ObjectReader pointReader(element, path);
          TimeSigPoint point;
          point.beat = pointReader.number("beat", 0);
          point.num = pointReader.smallInteger("num", 4);
          point.den = pointReader.smallInteger("den", 4);
          return point;
        });
  }
  if (const json* loop = reader.object("loop")) {
    ObjectReader loopReader(*loop, "loop");
    project.loop.start = loopReader.number("start", 0);
    project.loop.end = loopReader.number("end", 16);
    project.loop.enabled = loopReader.boolean("enabled", false);
  }
  project.markers =
      readArray<Marker>(reader.array("markers"), "markers", [](const json& element, const std::string& path) {
        ObjectReader markerReader(element, path);
        Marker marker;
        marker.id = markerReader.string("id");
        marker.beat = markerReader.number("beat", 0);
        marker.name = markerReader.string("name");
        marker.length = markerReader.number("length", 0);
        marker.extra = markerReader.extra();
        return marker;
      });
  if (const json* master = reader.object("master")) {
    ObjectReader masterReader(*master, "master");
    project.master.volumeDb = masterReader.number("volumeDb", 0);
    project.master.fx = readArray<PluginSlot>(masterReader.array("fx"), "master.fx", readSlot);
    project.master.extra = masterReader.extra();
  }
  if (const json* tracks = reader.array("tracks")) {
    project.tracks.reserve(tracks->size());
    for (std::size_t i = 0; i < tracks->size(); ++i)
      project.tracks.push_back(readTrack((*tracks)[i], indexPath("tracks", i), i));
  }
  project.comments = readArray<Comment>(reader.array("comments"), "comments", readComment);
  project.nextId = std::max<long long>({1, reader.integer("nextId", 1), highestIdNumber(project) + 1});
  project.extra = reader.extra();
  return project;
}

std::string serializeProject(const Project& project) { return writeDiffableJson(projectToJson(project)) + "\n"; }

Project parseProject(std::string_view text) {
  json parsed;
  try {
    parsed = json::parse(text, nullptr, true, /*ignore_comments=*/true);
  } catch (const json::parse_error& e) {
    throw CommandError(errc::invalid, std::string("project.json is not valid JSON: ") + e.what(),
                       "Fix the syntax error at the reported position and run project.reload.");
  }
  return projectFromJson(parsed);
}

}  // namespace maxdaw
