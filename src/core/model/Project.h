#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/Json.h"

// The project model: plain value types, copyable (undo is a copy per step) and
// comparable (change detection is a diff). No behaviour beyond id allocation and
// lookup lives here; see TempoMap.h, Validation.h and ProjectJson.h.
//
// Time unit: every musical position/length is a double in quarter-note beats from
// project start. Positions inside a clip are relative to the clip start.
//
// `extra` members hold JSON keys this version does not know, so a file written by a
// newer build (or annotated by an agent) survives a load/save round-trip.

namespace maxdaw {

// Id prefixes. Ids are "<prefix><n>", n taken from Project::nextId, never reused.
namespace idPrefix {
inline constexpr char track = 't';
inline constexpr char clip = 'c';
inline constexpr char pluginSlot = 'p';
inline constexpr char send = 's';
inline constexpr char automation = 'a';
inline constexpr char marker = 'm';
inline constexpr char comment = 'n';
}  // namespace idPrefix

inline constexpr const char* kMasterId = "master";

struct Note {
  double start = 0;   // beats from clip start
  double length = 1;  // beats
  int pitch = 60;     // MIDI note number, C4 = 60
  int velocity = 100; // 1..127
  bool operator==(const Note&) const = default;
};

struct CcEvent {
  double beat = 0;  // beats from clip start
  int controller = 0;
  int value = 0;
  bool operator==(const CcEvent&) const = default;
};

struct BendEvent {
  double beat = 0;  // beats from clip start
  int value = 0;    // -8192..8191
  bool operator==(const BendEvent&) const = default;
};

enum class ClipType { Midi, Audio };

struct Clip {
  std::string id;
  ClipType type = ClipType::Midi;
  std::string name;
  double start = 0;   // beats from project start
  double length = 4;  // beats

  // MIDI clips
  std::vector<Note> notes;
  std::vector<CcEvent> cc;
  std::vector<BendEvent> bend;

  // Audio clips
  std::string file;      // path relative to the project directory (or absolute)
  double offsetSec = 0;  // where in the file the clip starts
  double gainDb = 0;
  double fadeIn = 0;   // beats
  double fadeOut = 0;  // beats

  json extra = json::object();

  double end() const { return start + length; }
  bool operator==(const Clip&) const = default;
};

// An instrument's output beyond the main one, playing into another track: "output 3 of
// the sampler goes to track t5".
struct OutputRoute {
  int output = 2;  // the plugin's output number; 1 is the main output, which stays on the track
  std::string to;  // destination track id
  json extra = json::object();
  bool operator==(const OutputRoute&) const = default;
};

struct PluginSlot {
  std::string id;
  std::string plugin;  // "builtin:<name>", "vst3:<name>" or "vst2:<name>"
  bool bypass = false;
  std::string state;   // "plugin-state/<id>.bin" relative to the project dir; empty = default state
  std::string preset;  // instrument-library preset name, informational
  json extra = json::object();
  // Effects only: id of the track whose signal feeds the plugin's sidechain input; empty = none.
  std::string sidechain;
  std::vector<OutputRoute> outputs;  // instruments only, sorted by output number
  bool operator==(const PluginSlot&) const = default;
};

struct Send {
  std::string id;
  std::string to;  // destination track id
  double gainDb = 0;
  bool pre = false;  // pre-fader
  json extra = json::object();
  bool operator==(const Send&) const = default;
};

struct AutomationPoint {
  double beat = 0;  // beats from project start
  double value = 0;
  bool operator==(const AutomationPoint&) const = default;
};

struct AutomationLane {
  std::string id;
  std::string target;  // "volume", "pan", or "<slotId>:<param>"
  std::vector<AutomationPoint> points;
  json extra = json::object();
  bool operator==(const AutomationLane&) const = default;
};

struct Marker {
  std::string id;
  double beat = 0;
  std::string name;
  double length = 0;  // 0 = point marker, > 0 = region
  json extra = json::object();
  bool operator==(const Marker&) const = default;
};

struct TempoPoint {
  double beat = 0;
  double bpm = 120;  // quarter notes per minute, constant until the next point
  bool operator==(const TempoPoint&) const = default;
};

struct TimeSigPoint {
  double beat = 0;  // a new bar always starts here
  int num = 4;
  int den = 4;
  bool operator==(const TimeSigPoint&) const = default;
};

// --- comments ---------------------------------------------------------------
// Anchored remarks between humans and agents ("bars 5-6, drums: fill more
// aggressive"). They are project data (saved in project.json under "comments") but
// NOT part of the undo history; see Session. Helpers: core/model/Comments.h.

// Where a comment points. Every field is optional; an empty anchor is a remark about
// the whole project. Ids are checked when a comment is written; a target deleted
// later leaves the comment "orphaned" (computed, never stored, never auto-deleted).
struct CommentAnchor {
  std::string track;  // "" = no track; a track id or "master"
  // "" = no clip. When set, start/end are CLIP-RELATIVE beats, so the comment moves
  // with the clip; the clip's current track is authoritative (`track` is kept in sync).
  std::string clip;
  std::string slot;   // plugin slot (instrument or FX) the remark is about; "" = none
  std::string param;  // optional plugin parameter (name or index as text) within `slot`
  std::optional<double> start;  // beats (project-absolute unless `clip` is set); absent = whole scope
  std::optional<double> end;    // beats, > start; absent while start is present = point comment
  std::optional<int> pitchLow;  // optional note range (piano-roll region, drum voice), 0..127, inclusive
  std::optional<int> pitchHigh;
  bool operator==(const CommentAnchor&) const = default;
};

struct CommentMessage {
  std::string author;
  std::string authorKind;  // "human" | "agent"
  std::string at;          // ISO-8601 UTC, e.g. 2026-12-20T18:04:05Z
  std::string text;
  json extra = json::object();
  bool operator==(const CommentMessage&) const = default;
};

namespace commentStatus {
inline constexpr const char* open = "open";
inline constexpr const char* done = "done";
inline constexpr const char* wontdo = "wontdo";
}  // namespace commentStatus

struct Comment {
  std::string id;  // "n<number>"
  CommentAnchor anchor;
  std::string text;                  // the request / remark
  std::string author;                // who created it
  std::string authorKind = "agent";  // "human" | "agent"
  std::string createdAt;             // ISO-8601 UTC
  std::string updatedAt;
  std::string status = commentStatus::open;  // "open" | "done" | "wontdo"
  std::string assignee = "agent";            // who should act: "agent" | "human" | "any"
  std::vector<std::string> tags;             // free, lower-case: "todo", "question", "mix", ...
  std::vector<CommentMessage> replies;
  std::string resolution;  // set when resolved: what was done (or why not)
  std::string resolvedBy;  // author name that resolved it
  std::string label;       // cached human-readable location, e.g. "Bateria (t3) · bars 5-6"
  json extra = json::object();

  bool isOpen() const { return status == commentStatus::open; }
  bool operator==(const Comment&) const = default;
};

struct LoopRegion {
  double start = 0;
  double end = 16;
  bool enabled = false;
  bool operator==(const LoopRegion&) const = default;
};

struct Master {
  double volumeDb = 0;
  std::vector<PluginSlot> fx;
  json extra = json::object();
  bool operator==(const Master&) const = default;
};

struct Track {
  std::string id;
  std::string name;
  std::string color;  // "#RRGGBB"
  double volumeDb = 0;
  double pan = 0;  // -1 (left) .. 1 (right)
  bool mute = false;
  bool solo = false;
  bool arm = false;
  std::string output = kMasterId;  // "master" or the id of another track (bus)
  std::vector<Send> sends;
  std::optional<PluginSlot> instrument;
  std::vector<PluginSlot> fx;
  std::vector<AutomationLane> automation;
  std::vector<Clip> clips;
  json extra = json::object();

  Clip* findClip(std::string_view clipId);
  const Clip* findClip(std::string_view clipId) const;
  bool operator==(const Track&) const = default;
};

// Result of a lookup that also needs the owner. `track` is nullptr for master FX.
struct ClipRef {
  Track* track = nullptr;
  Clip* clip = nullptr;
  explicit operator bool() const { return clip != nullptr; }
};
struct ConstClipRef {
  const Track* track = nullptr;
  const Clip* clip = nullptr;
  explicit operator bool() const { return clip != nullptr; }
};
struct SlotRef {
  Track* track = nullptr;  // nullptr = master
  PluginSlot* slot = nullptr;
  bool isInstrument = false;
  explicit operator bool() const { return slot != nullptr; }
};
struct ConstSlotRef {
  const Track* track = nullptr;
  const PluginSlot* slot = nullptr;
  bool isInstrument = false;
  explicit operator bool() const { return slot != nullptr; }
};

struct Project {
  std::string name = "Untitled";
  double sampleRate = 48000;
  std::string key;  // free-text hint for agents, e.g. "D minor"
  // Name of this project's folder below the media root (session/MediaFolder.h); empty
  // until its first save. Not part of the undo history (Session).
  std::string media;
  std::vector<TempoPoint> tempo{TempoPoint{}};
  std::vector<TimeSigPoint> timeSig{TimeSigPoint{}};
  LoopRegion loop;
  std::vector<Marker> markers;
  Master master;
  std::vector<Track> tracks;
  long long nextId = 1;  // single counter shared by all id prefixes
  json extra = json::object();
  // Anchored comments, in creation order. Not part of the undo history (Session).
  std::vector<Comment> comments;

  bool operator==(const Project&) const = default;

  // --- ids -----------------------------------------------------------------
  // Returns "<prefix><nextId>" and increments the counter.
  std::string allocId(char prefix);

  // --- lookup: find* return nullptr / empty ref when the id is unknown --------
  Track* findTrack(std::string_view id);
  const Track* findTrack(std::string_view id) const;
  int trackIndex(std::string_view id) const;  // -1 when unknown

  ClipRef findClip(std::string_view id);
  ConstClipRef findClip(std::string_view id) const;

  // Searches track instruments, track FX and master FX.
  SlotRef findSlot(std::string_view id);
  ConstSlotRef findSlot(std::string_view id) const;

  Marker* findMarker(std::string_view id);
  const Marker* findMarker(std::string_view id) const;

  // --- lookup: require* throw CommandError E_NOT_FOUND with a hint listing the
  //     valid ids ----------------------------------------------------------------
  Track& requireTrack(std::string_view id);
  const Track& requireTrack(std::string_view id) const;
  ClipRef requireClip(std::string_view id);
  ConstClipRef requireClip(std::string_view id) const;
  SlotRef requireSlot(std::string_view id);
  ConstSlotRef requireSlot(std::string_view id) const;
  Marker& requireMarker(std::string_view id);
  const Marker& requireMarker(std::string_view id) const;
  Comment& requireComment(std::string_view id);
  const Comment& requireComment(std::string_view id) const;

  Comment* findComment(std::string_view id);
  const Comment* findComment(std::string_view id) const;

  // --- queries -------------------------------------------------------------
  std::vector<std::string> trackIds() const;
  std::vector<std::string> clipIds() const;
  std::vector<std::string> slotIds() const;
  std::vector<std::string> commentIds() const;

  // Visits every plugin slot: track instruments, track FX, then master FX.
  template <typename Fn>
  void forEachSlot(Fn&& fn) {
    for (auto& track : tracks) {
      if (track.instrument) fn(*track.instrument);
      for (auto& slot : track.fx) fn(slot);
    }
    for (auto& slot : master.fx) fn(slot);
  }
  template <typename Fn>
  void forEachSlot(Fn&& fn) const {
    for (const auto& track : tracks) {
      if (track.instrument) fn(*track.instrument);
      for (const auto& slot : track.fx) fn(slot);
    }
    for (const auto& slot : master.fx) fn(slot);
  }

  // End of the last clip / marker region in beats (0 for an empty project).
  double lengthBeats() const;
};

// "#RRGGBB" colour for the n-th track (cycles through a fixed palette).
std::string defaultTrackColor(std::size_t index);

}  // namespace maxdaw
