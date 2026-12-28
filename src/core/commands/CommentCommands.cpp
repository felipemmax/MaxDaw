#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cmath>
#include <map>
#include <optional>
#include <set>

#include <juce_core/juce_core.h>

#include "core/commands/CoreCommands.h"
#include "core/commands/Schema.h"
#include "core/model/Comments.h"
#include "core/model/ProjectJson.h"
#include "core/model/TempoMap.h"
#include "core/music/CommandSupport.h"
#include "core/music/Theory.h"
#include "core/notation/Notation.h"
#include "core/util/Text.h"

// comment.*: anchored comments, the channel between the human in the window and the
// agents on the CLI/MCP. Comments are not undo steps (Session::editComments); every
// write records who did it (CommandContext::caller) and feeds comment.wait.

namespace maxdaw {

namespace {

constexpr std::size_t kListTextChars = 160;
constexpr std::size_t kMaxTextBytes = 20000;
constexpr std::size_t kMaxContextNotes = 400;
constexpr std::size_t kMaxTagBytes = 32;
constexpr double kEps = 1e-9;

std::string idOf(const json& params) { return params.at("id").get<std::string>(); }

double tidy(double beat) { return std::round(beat * 1e6) / 1e6; }

std::string trimmed(const std::string& value) {
  return juce::String::fromUTF8(value.c_str()).trim().toStdString();
}

// The request text: trimmed, not empty, not absurdly long.
std::string requireText(const json& params, const char* key, const char* command) {
  const std::string value = trimmed(params.at(key).get<std::string>());
  if (value.empty())
    throw CommandError(errc::invalid, std::string(command) + ": '" + key + "' is empty",
                       "Say what should be done (or what was done) in one or two sentences.");
  if (value.size() > kMaxTextBytes)
    throw CommandError(errc::invalid, std::string(command) + ": '" + key + "' is longer than " + std::to_string(kMaxTextBytes) + " bytes",
                       "Keep comments short; split a long request into several anchored comments.");
  return value;
}

struct Author {
  std::string name;
  std::string kind;
};

// The caller, unless the params name someone else explicitly.
Author authorOf(const CommandContext& context, const json& params, const char* command) {
  Author author{context.caller().name, context.caller().kind};
  if (const auto it = params.find("author"); it != params.end()) {
    author.name = trimmed(it->get<std::string>());
    if (author.name.empty())
      throw CommandError(errc::invalid, std::string(command) + ": 'author' is empty", "Omit it to use your own identity.");
  }
  if (const auto it = params.find("authorKind"); it != params.end()) author.kind = it->get<std::string>();
  return author;
}

std::vector<std::string> normaliseTags(const json& tags) {
  std::vector<std::string> out;
  for (const auto& tag : tags) {
    std::string value = juce::String::fromUTF8(tag.get<std::string>().c_str()).trim().toLowerCase().toStdString();
    if (value.empty()) continue;
    if (value.size() > kMaxTagBytes)
      throw CommandError(errc::invalid, "tag '" + value + "' is too long",
                         "Tags are short words: todo, question, idea, mix, arrangement, sound, timing.");
    if (std::find(out.begin(), out.end(), value) == out.end()) out.push_back(std::move(value));
  }
  return out;
}

// --- positions ---------------------------------------------------------------------

struct Position {
  std::optional<double> start;  // project beats
  std::optional<double> end;
  bool given = false;
};

std::string positionTextFromJson(const json& value) {
  if (value.is_string()) return value.get<std::string>();
  if (value.is_number_integer()) return std::to_string(value.get<long long>());
  if (value.is_number()) return text::formatNumber(value.get<double>());
  throw CommandError(errc::invalid, "A bar position must be text such as \"5-6\" or \"5.3\"",
                     "bars: \"5\" or \"5-6\"; at: \"5.3\" (bar 5, beat 3).");
}

// start/end (beats), bars ("5-6"), bar (5) or at ("5.3"), at most one of them.
Position positionFrom(const Project& project, const json& params, const char* command) {
  const bool hasStart = params.contains("start");
  const bool hasEnd = params.contains("end");
  const bool hasBars = params.contains("bars");
  const bool hasBar = params.contains("bar");
  const bool hasAt = params.contains("at");
  const int forms = int(hasStart) + int(hasBars) + int(hasBar) + int(hasAt);
  if (forms > 1)
    throw CommandError(errc::invalid, std::string(command) + ": give the position one way only",
                       "Use start/end (beats), bars (\"5-6\"), bar (5) or at (\"5.3\"), not several.");
  if (hasEnd && !hasStart && !hasAt)
    throw CommandError(errc::invalid, std::string(command) + ": 'end' needs 'start' (or 'at')",
                       "A range is start+end in beats, or bars \"5-6\".");
  Position position;
  position.given = forms > 0;
  if (hasBars) {
    const auto [from, to] = comments::parseBars(project, positionTextFromJson(params.at("bars")));
    position.start = from;
    position.end = to;
  } else if (hasBar) {
    const auto [from, to] = comments::barRange(project, params.at("bar").get<int>());
    position.start = from;
    position.end = to;
  } else if (hasAt) {
    position.start = comments::parseAt(project, positionTextFromJson(params.at("at")));
  } else if (hasStart) {
    position.start = params.at("start").get<double>();
  }
  if (hasEnd) position.end = params.at("end").get<double>();
  if (position.start && position.end && !(*position.end > *position.start + kEps))
    throw CommandError(errc::invalid,
                       std::string(command) + ": end " + text::formatNumber(*position.end) + " is not after start " +
                           text::formatNumber(*position.start),
                       "end is exclusive and must be greater than start; leave it out for a point comment.");
  return position;
}

// --- anchors -------------------------------------------------------------------------

std::string ownerOf(const ConstSlotRef& ref) { return ref.track != nullptr ? ref.track->id : std::string(kMasterId); }

bool clears(const json& params, const char* what) {
  const auto it = params.find("clear");
  if (it == params.end()) return false;
  return std::any_of(it->begin(), it->end(), [&](const json& item) { return item == what; });
}

std::string beatsText(double from, std::optional<double> to) {
  std::string out = "beat";
  if (to) out += "s";
  out += " " + text::formatNumber(tidy(from));
  if (to) out += "-" + text::formatNumber(tidy(*to));
  return out;
}

// A clip comment is about a stretch of that clip. Positions are project bars/beats
// even with a clip (an agent may well read "--bars 1-2" as the clip's first two bars),
// so a place outside the clip is refused rather than stored somewhere nobody meant.
void requireInsideClip(const Project& project, const Clip& clip, double start, std::optional<double> end, const char* command) {
  const bool inside = start > clip.start - kEps && start < clip.end() - kEps && (!end || *end < clip.end() + kEps);
  if (inside) return;
  const std::string span = comments::positionText(project, clip.start, clip.end());
  const auto firstBar = beatToBarPosition(project, clip.start + kEps).bar;
  throw CommandError(errc::invalid,
                     std::string(command) + ": " + comments::positionText(project, start, end) + " (" + beatsText(start, end) +
                         ") is outside clip " + clip.id + " \"" + clip.name + "\", which covers " + span + " (" +
                         beatsText(clip.start, clip.end()) + ")",
                     "Positions are project bars/beats even with --clip: clip " + clip.id + " starts in bar " +
                         std::to_string(firstBar) + ", so its first bar is --bars " + std::to_string(firstBar) +
                         ". Leave the position out to comment on the whole clip, or anchor to the track instead.");
}

// Applies the anchor params present in `params` (positions are project beats) to
// `anchor`, checking that every id exists now. Used by comment.add and comment.set.
void applyAnchor(const Project& project, CommentAnchor& anchor, const json& params, const char* command) {
  // The current position in project beats, so changing the clip keeps the time.
  std::optional<double> start = anchor.start;
  std::optional<double> end = anchor.end;
  if (!anchor.clip.empty()) {
    if (const auto ref = project.findClip(anchor.clip)) {
      if (start) *start += ref.clip->start;
      if (end) *end += ref.clip->start;
    }
  }

  if (clears(params, "track")) anchor.track.clear(), anchor.clip.clear(), anchor.slot.clear(), anchor.param.clear();
  if (clears(params, "clip")) anchor.clip.clear();
  if (clears(params, "slot")) anchor.slot.clear(), anchor.param.clear();
  if (clears(params, "param")) anchor.param.clear();
  if (clears(params, "range")) start.reset(), end.reset();
  if (clears(params, "pitch")) anchor.pitchLow.reset(), anchor.pitchHigh.reset();

  const auto trackIt = params.find("track");
  const auto clipIt = params.find("clip");
  const auto slotIt = params.find("slot");
  if (clipIt != params.end()) {
    const auto ref = project.requireClip(clipIt->get<std::string>());
    anchor.clip = ref.clip->id;
    anchor.track = ref.track->id;
  }
  if (slotIt != params.end()) {
    const auto ref = project.requireSlot(slotIt->get<std::string>());
    anchor.slot = ref.slot->id;
    anchor.track = ownerOf(ref);
  }
  // A comment points at one track: its clip and its slot must agree.
  if (!anchor.clip.empty() && !anchor.slot.empty()) {
    const auto clip = project.findClip(anchor.clip);
    const auto slot = project.findSlot(anchor.slot);
    if (clip && slot && ownerOf(slot) != clip.track->id)
      throw CommandError(errc::invalid,
                         std::string(command) + ": slot " + anchor.slot + " is on " + ownerOf(slot) + " but clip " +
                             anchor.clip + " is on " + clip.track->id,
                         "Anchor the comment to the clip or to the slot, not both (clear [\"slot\"] or [\"clip\"]).");
  }
  if (trackIt != params.end()) {
    const std::string track = trackIt->get<std::string>();
    if (track != kMasterId) project.requireTrack(track);
    const bool clipElsewhere = !anchor.clip.empty() && project.findClip(anchor.clip) && track != anchor.track;
    const bool slotElsewhere = !anchor.slot.empty() && project.findSlot(anchor.slot) && track != anchor.track;
    if (clipElsewhere || slotElsewhere)
      throw CommandError(errc::invalid,
                         std::string(command) + ": " + (clipElsewhere ? "clip " + anchor.clip : "slot " + anchor.slot) +
                             " is on " + anchor.track + ", not " + track,
                         "The clip's (or slot's) track is used automatically; drop 'track', or clear the clip/slot "
                         "with clear [\"clip\"] / [\"slot\"].");
    anchor.track = track;
  }
  if (const auto it = params.find("param"); it != params.end()) {
    if (anchor.slot.empty())
      throw CommandError(errc::invalid, std::string(command) + ": 'param' needs 'slot'",
                         "Name the plugin slot (p<n>) the parameter belongs to; project.overview lists them.");
    anchor.param = trimmed(it->is_string() ? it->get<std::string>() : it->dump());
  }

  const Position position = positionFrom(project, params, command);
  if (position.given) {
    start = position.start;
    end = position.end;
  }
  const ConstClipRef clip = anchor.clip.empty() ? ConstClipRef{} : project.findClip(anchor.clip);
  // Only a position that is being (re)placed is checked: a new position, or the old one
  // moving onto another clip or off it. A text, assignee or tag edit keeps the anchor
  // as it is, even when its clip has moved since.
  const bool placing = position.given || clipIt != params.end() || clears(params, "clip");
  if (placing && start) {
    if (*start < -kEps)
      throw CommandError(errc::invalid, std::string(command) + ": start is before the project start", "Positions are beats >= 0.");
    if (clip) requireInsideClip(project, *clip.clip, *start, end, command);
  }
  const double offset = clip ? clip.clip->start : 0.0;
  anchor.start = start ? std::optional<double>(tidy(*start - offset)) : std::nullopt;
  anchor.end = start && end ? std::optional<double>(tidy(*end - offset)) : std::nullopt;

  const auto lowIt = params.find("pitchLow");
  const auto highIt = params.find("pitchHigh");
  if (lowIt != params.end()) anchor.pitchLow = lowIt->get<int>();
  if (highIt != params.end()) anchor.pitchHigh = highIt->get<int>();
  if (anchor.pitchLow && !anchor.pitchHigh) anchor.pitchHigh = anchor.pitchLow;
  if (anchor.pitchHigh && !anchor.pitchLow) anchor.pitchLow = anchor.pitchHigh;
  if (anchor.pitchLow && *anchor.pitchHigh < *anchor.pitchLow)
    throw CommandError(errc::invalid, std::string(command) + ": pitchHigh is below pitchLow",
                       "Both are MIDI note numbers (C4 = 60), inclusive: pitchLow <= pitchHigh.");
}

// --- output ---------------------------------------------------------------------------

json beatsOf(const Project& project, const Comment& comment) {
  const auto range = comments::extent(project, comment);
  if (!range) return nullptr;
  if (range->second > range->first + kEps) return json::array({tidy(range->first), tidy(range->second)});
  return json::array({tidy(range->first)});
}

// One compact line of comment.list / comment.wait.
json rowOf(const Project& project, const Comment& comment) {
  json row = {{"id", comment.id}, {"where", comment.label}};
  if (const json beats = beatsOf(project, comment); !beats.is_null()) row["beats"] = beats;
  if (!comment.anchor.track.empty()) row["track"] = comment.anchor.track;
  if (!comment.anchor.clip.empty()) row["clip"] = comment.anchor.clip;
  if (!comment.anchor.slot.empty()) row["slot"] = comment.anchor.slot;
  row["assignee"] = comment.assignee;
  row["status"] = comment.status;
  row["author"] = comment.author;
  row["authorKind"] = comment.authorKind;
  row["text"] = comments::truncate(comment.text, kListTextChars);
  row["replies"] = comment.replies.size();
  if (!comment.tags.empty()) row["tags"] = comment.tags;
  if (std::find(comment.tags.begin(), comment.tags.end(), comments::kAnsweredTag) != comment.tags.end() &&
      !comment.replies.empty())
    row["answer"] = comments::truncate(comment.replies.back().text, kListTextChars);
  if (comments::isOrphaned(project, comment)) row["orphaned"] = true;
  return row;
}

std::vector<const Comment*> sortedComments(const Project& project) { return comments::sorted(project); }

// `said`: the reply, resolution or reopen note, so a waiting agent reads it in the
// change itself instead of fetching the comment again.
void publish(Session& session, const Comment& comment, const char* action, const Author& by, std::string_view said = {}) {
  CommentEvent event;
  event.comment = comment.id;
  event.action = action;
  event.by = by.name;
  event.byKind = by.kind;
  event.assignee = comment.assignee;
  if (!said.empty()) event.text = comments::truncate(said, kListTextChars);
  session.publishCommentEvent(std::move(event));
}

// --- comment.add / set / reply / resolve / reopen / remove ------------------------------

json commentAdd(CommandContext& context, const json& params) {
  Session& session = context.session();
  const Author author = authorOf(context, params, "comment.add");
  Comment comment;
  comment.text = requireText(params, "message", "comment.add");
  comment.author = author.name;
  comment.authorKind = author.kind;
  comment.assignee = params.contains("assignee") ? params.at("assignee").get<std::string>()
                                                 : std::string(author.kind == comments::kHuman ? comments::kAgent : comments::kHuman);
  if (const auto it = params.find("tags"); it != params.end()) comment.tags = normaliseTags(*it);
  applyAnchor(session.project(), comment.anchor, params, "comment.add");
  comment.createdAt = comment.updatedAt = comments::nowUtc();

  std::string id;
  session.editComments([&](Project& project) {
    comment.id = id = project.allocId(idPrefix::comment);
    comment.label = comments::makeLabel(project, comment);
    project.comments.push_back(comment);
  });
  const Comment& stored = session.project().requireComment(id);
  publish(session, stored, "added", author);
  json result = {{"id", id}, {"label", stored.label}, {"assignee", stored.assignee}};
  if (const json beats = beatsOf(session.project(), stored); !beats.is_null()) result["beats"] = beats;
  return result;
}

json commentSet(CommandContext& context, const json& params) {
  Session& session = context.session();
  const std::string id = idOf(params);
  Comment updated = session.project().requireComment(id);
  const CommentAnchor anchorBefore = updated.anchor;
  json changed = json::array();
  if (params.contains("message")) {
    updated.text = requireText(params, "message", "comment.set");
    changed.push_back("text");
  }
  if (const auto it = params.find("assignee"); it != params.end()) {
    updated.assignee = it->get<std::string>();
    changed.push_back("assignee");
  }
  if (const auto it = params.find("tags"); it != params.end()) {
    updated.tags = normaliseTags(*it);
    changed.push_back("tags");
  }
  applyAnchor(session.project(), updated.anchor, params, "comment.set");
  if (!(updated.anchor == anchorBefore)) changed.push_back("anchor");
  if (changed.empty())
    throw CommandError(errc::invalid, "comment.set: nothing to change",
                       "Pass message, assignee, tags or anchor fields (track, clip, slot, param, start/end, bars, bar, at, "
                       "pitchLow/pitchHigh, clear).");
  const Author author = authorOf(context, params, "comment.set");
  updated.updatedAt = comments::nowUtc();
  session.editComments([&](Project& project) {
    Comment& target = project.requireComment(id);
    updated.label = comments::isOrphaned(project, updated) ? target.label : comments::makeLabel(project, updated);
    target = updated;
  });
  const Comment& stored = session.project().requireComment(id);
  publish(session, stored, "updated", author);
  return json{{"id", id}, {"changed", changed}, {"label", stored.label}};
}

json commentReply(CommandContext& context, const json& params) {
  Session& session = context.session();
  const std::string id = idOf(params);
  session.project().requireComment(id);
  const Author author = authorOf(context, params, "comment.reply");
  CommentMessage reply{author.name, author.kind, comments::nowUtc(), requireText(params, "message", "comment.reply"), json::object()};
  std::size_t count = 0;
  session.editComments([&](Project& project) {
    Comment& comment = project.requireComment(id);
    comment.replies.push_back(reply);
    comment.updatedAt = reply.at;
    count = comment.replies.size();
  });
  publish(session, session.project().requireComment(id), "replied", author, reply.text);
  return json{{"id", id}, {"replies", count}};
}

json commentResolve(CommandContext& context, const json& params) {
  Session& session = context.session();
  const std::string id = idOf(params);
  const Comment& current = session.project().requireComment(id);
  if (!current.isOpen())
    throw CommandError(errc::state, "Comment " + id + " is already " + current.status + " (by " + current.resolvedBy + ")",
                       "comment.reopen --id " + id + " first if it needs more work, or comment.reply to add a note.");
  const Author author = authorOf(context, params, "comment.resolve");
  const std::string resolution = requireText(params, "resolution", "comment.resolve");
  const std::string status = params.at("status").get<std::string>();

  // Answering someone else's question does not close it: the asker still has to act
  // on the answer. It goes back to them, open, with the answer as a reply.
  const bool question = std::find(current.tags.begin(), current.tags.end(), comments::kQuestionTag) != current.tags.end();
  const bool byAsker = author.name == current.author && author.kind == current.authorKind;
  if (question && !byAsker && status == commentStatus::done && !params.value("close", false)) {
    const std::string now = comments::nowUtc();
    session.editComments([&](Project& project) {
      Comment& comment = project.requireComment(id);
      comment.replies.push_back(CommentMessage{author.name, author.kind, now, resolution, json::object()});
      std::replace(comment.tags.begin(), comment.tags.end(), std::string(comments::kQuestionTag),
                   std::string(comments::kAnsweredTag));
      comment.assignee = comment.authorKind;
      comment.updatedAt = now;
    });
    const Comment& stored = session.project().requireComment(id);
    publish(session, stored, "answered", author, resolution);
    return json{{"id", id}, {"status", stored.status}, {"answered", true}, {"assignee", stored.assignee}};
  }

  session.editComments([&](Project& project) {
    Comment& comment = project.requireComment(id);
    comment.status = status;
    comment.resolution = resolution;
    comment.resolvedBy = author.name;
    comment.updatedAt = comments::nowUtc();
  });
  publish(session, session.project().requireComment(id), "resolved", author, resolution);
  return json{{"id", id}, {"status", status}};
}

json commentReopen(CommandContext& context, const json& params) {
  Session& session = context.session();
  const std::string id = idOf(params);
  const Comment& current = session.project().requireComment(id);
  if (current.isOpen())
    throw CommandError(errc::state, "Comment " + id + " is already open",
                       "Use comment.reply to add to the thread, or comment.set to change it.");
  const Author author = authorOf(context, params, "comment.reopen");
  std::optional<std::string> note;
  if (params.contains("message")) note = requireText(params, "message", "comment.reopen");
  const std::string now = comments::nowUtc();
  session.editComments([&](Project& project) {
    Comment& comment = project.requireComment(id);
    // The old resolution stays readable in the thread.
    if (!comment.resolution.empty()) {
      const std::string verdict = comment.status == commentStatus::wontdo ? "Won't do: " : "Done: ";
      // The resolver's kind is not stored. Requests are normally closed by the other
      // party, unless the resolver is someone we can recognise.
      std::string kind = comment.authorKind == comments::kHuman ? comments::kAgent : comments::kHuman;
      if (comment.resolvedBy == comment.author)
        kind = comment.authorKind;
      else if (comment.resolvedBy == author.name)
        kind = author.kind;
      comment.replies.push_back(
          CommentMessage{comment.resolvedBy, kind, comment.updatedAt, verdict + comment.resolution, json::object()});
    }
    if (note) comment.replies.push_back(CommentMessage{author.name, author.kind, now, *note, json::object()});
    comment.status = commentStatus::open;
    comment.resolution.clear();
    comment.resolvedBy.clear();
    comment.updatedAt = now;
  });
  publish(session, session.project().requireComment(id), "reopened", author, note.value_or(std::string()));
  return json{{"id", id}, {"status", commentStatus::open}, {"replies", session.project().requireComment(id).replies.size()}};
}

json commentRemove(CommandContext& context, const json& params) {
  Session& session = context.session();
  const std::string id = idOf(params);
  Comment removed = session.project().requireComment(id);
  const Author author = authorOf(context, params, "comment.remove");
  session.editComments([&](Project& project) {
    auto& list = project.comments;
    list.erase(std::remove_if(list.begin(), list.end(), [&](const Comment& c) { return c.id == id; }), list.end());
  });
  publish(session, removed, "removed", author);
  return json{{"removed", id}};
}

// --- comment.list ---------------------------------------------------------------------------

json commentList(CommandContext& context, const json& params) {
  const Project& project = context.project();
  const std::string status = params.at("status").get<std::string>();
  const std::optional<std::string> assignee =
      params.contains("assignee") ? std::optional<std::string>(params.at("assignee").get<std::string>()) : std::nullopt;
  const std::optional<std::string> track =
      params.contains("track") ? std::optional<std::string>(params.at("track").get<std::string>()) : std::nullopt;
  const std::optional<std::string> clip =
      params.contains("clip") ? std::optional<std::string>(params.at("clip").get<std::string>()) : std::nullopt;
  const std::optional<std::string> tag =
      params.contains("tag")
          ? std::optional<std::string>(juce::String::fromUTF8(params.at("tag").get<std::string>().c_str()).trim().toLowerCase().toStdString())
          : std::nullopt;
  const std::optional<std::string> author =
      params.contains("author") ? std::optional<std::string>(text::toLower(params.at("author").get<std::string>())) : std::nullopt;
  const std::optional<bool> orphaned =
      params.contains("orphaned") ? std::optional<bool>(params.at("orphaned").get<bool>()) : std::nullopt;
  const Position range = positionFrom(project, params, "comment.list");
  const auto limit = static_cast<std::size_t>(params.at("limit").get<int>());

  json rows = json::array();
  std::size_t matched = 0;
  for (const Comment* comment : sortedComments(project)) {
    if (status != "all" && comment->status != status) continue;
    if (assignee && !comments::matchesAssignee(comment->assignee, *assignee)) continue;
    if (track && comment->anchor.track != *track) continue;
    if (clip && comment->anchor.clip != *clip) continue;
    if (tag && std::find(comment->tags.begin(), comment->tags.end(), *tag) == comment->tags.end()) continue;
    if (author && text::toLower(comment->author) != *author) continue;
    if (orphaned && comments::isOrphaned(project, *comment) != *orphaned) continue;
    if (range.start && (range.end ? !comments::overlaps(project, *comment, *range.start, *range.end)
                                  : !comments::covers(project, *comment, *range.start)))
      continue;
    ++matched;
    if (rows.size() < limit) rows.push_back(rowOf(project, *comment));
  }
  json result = {{"comments", rows}};
  if (matched > rows.size()) result["more"] = matched - rows.size();
  return result;
}

// --- comment.get ------------------------------------------------------------------------------

json slotInfo(const CommandContext& context, const ConstSlotRef& ref) {
  json slot = {{"slot", ref.slot->id}, {"plugin", ref.slot->plugin}, {"owner", ownerOf(ref)}};
  if (!ref.slot->preset.empty()) slot["preset"] = ref.slot->preset;
  if (const PluginService* plugins = context.engine() != nullptr ? context.engine()->plugins() : nullptr)
    if (const std::string program = plugins->programName(ref.slot->id); !program.empty() && program != ref.slot->preset)
      slot["program"] = program;
  if (ref.slot->bypass) slot["bypass"] = true;
  if (ref.isInstrument) slot["instrument"] = true;
  return slot;
}

// Runs a read-only engine command for context; nullopt when it is unavailable or fails.
std::optional<json> engineQuery(CommandContext& context, const char* command, const json& params) {
  if (context.engine() == nullptr || context.registry().find(command) == nullptr) return std::nullopt;
  try {
    return context.registry().run(context, command, params);
  } catch (const CommandError&) {
    return std::nullopt;
  }
}

// Words of the comment's text (and replies) worth looking up among a plugin's
// parameter names: letters only, at least 3 characters, lower case, no duplicates.
std::vector<std::string> searchWords(const Comment& comment) {
  std::string all = comment.text;
  for (const auto& reply : comment.replies) all += " " + reply.text;
  std::vector<std::string> words;
  const juce::String text = juce::String::fromUTF8(all.c_str()).toLowerCase();
  juce::String word;
  const auto flush = [&] {
    if (word.length() >= 3) {
      const std::string w = word.toStdString();
      if (std::find(words.begin(), words.end(), w) == words.end()) words.push_back(w);
    }
    word.clear();
  };
  for (auto it = text.getCharPointer(); !it.isEmpty(); ++it) {
    const juce::juce_wchar c = *it;
    if (juce::CharacterFunctions::isLetter(c))
      word += juce::String::charToString(c);
    else
      flush();
  }
  flush();
  return words;
}

// True when `name` has `word` (lower case) as one of its words.
bool hasWord(const std::string& name, const std::string& word) {
  std::string current;
  for (const char c : name + " ") {
    if (std::isalnum(static_cast<unsigned char>(c))) {
      current += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    } else {
      if (current == word) return true;
      current.clear();
    }
  }
  return false;
}

// A slot's parameters for comment.get: all of a small plugin; of a large one, those
// whose name contains a word of the comment ("glide", "cutoff"), with the total and a
// pointer to plugin.params --query for the rest.
json paramsFor(CommandContext& context, const std::string& slotId, const Comment& comment) {
  constexpr int kAll = 32;
  constexpr std::size_t kMatched = 24;
  const auto first = engineQuery(context, "plugin.params", json{{"slot", slotId}, {"limit", kAll}});
  if (!first) return json::object();
  const int total = first->value("total", 0);
  if (total <= kAll) return json{{"params", first->value("params", json::array())}};

  json matched = json::array();
  std::set<int> seen;
  for (const auto& word : searchWords(comment)) {
    // A three-letter word ("com", "del") counts only as a whole word of the name, so
    // its substring matches are fetched and filtered.
    const bool shortWord = word.size() <= 3;
    const auto found =
        engineQuery(context, "plugin.params", json{{"slot", slotId}, {"query", word}, {"limit", shortWord ? 500 : 8}});
    if (!found) continue;
    json candidates = json::array();
    for (const auto& param : found->value("params", json::array()))
      if (!shortWord || hasWord(param.value("name", std::string()), word)) candidates.push_back(param);
    // A word in most parameter names ("osc", "env") says nothing.
    if ((shortWord ? static_cast<int>(candidates.size()) : found->value("matched", 0)) > 24) continue;
    for (const auto& param : candidates) {
      if (matched.size() >= kMatched) break;
      if (seen.insert(param.value("index", -1)).second) matched.push_back(param);
    }
  }
  json out = {{"paramCount", total},
              {"paramsHint", "The plugin has " + std::to_string(total) + " parameters; " +
                                 (matched.empty() ? std::string("none is named after a word of the comment") :
                                                    "listed are those named after words of the comment") +
                                 ". Search with plugin.params --slot " + slotId + " --query <words>."}};
  if (!matched.empty()) out["params"] = matched;
  return out;
}

// Points and bars the comment's text names ("no 14.1", "bars 12-13", "compasso 9"),
// in project beats: [start, end) of each. bar.beat tokens followed by a unit (2.5 dB,
// 1.2 kHz, 0.5 s) or outside the project's bars are not positions.
std::vector<std::pair<double, double>> mentionedRanges(const Project& project, const std::string& text) {
  std::vector<std::pair<double, double>> out;
  const int bars = std::max(1, beatToBarPosition(project, project.lengthBeats()).bar + 1);
  const std::string lower = text::toLower(text);
  const auto isDigit = [](char c) { return c >= '0' && c <= '9'; };
  const auto barOk = [&](int bar) { return bar >= 1 && bar <= bars; };
  const auto addBars = [&](int from, int to) {
    if (!barOk(from) || !barOk(to) || to < from) return;
    out.emplace_back(comments::barRange(project, from).first, comments::barRange(project, to).second);
  };
  std::size_t i = 0;
  while (i < lower.size()) {
    if (!isDigit(lower[i]) || (i > 0 && (isDigit(lower[i - 1]) || lower[i - 1] == '.' || lower[i - 1] == '-' ||
                                         lower[i - 1] == ','))) {
      ++i;
      continue;
    }
    std::size_t end = i;
    while (end < lower.size() && isDigit(lower[end])) ++end;
    const int number = std::atoi(lower.substr(i, end - i).c_str());
    // The word before the number: bar(s) / compasso(s).
    std::size_t wordEnd = i;
    while (wordEnd > 0 && lower[wordEnd - 1] == ' ') --wordEnd;
    std::size_t wordStart = wordEnd;
    while (wordStart > 0 && std::isalpha(static_cast<unsigned char>(lower[wordStart - 1]))) --wordStart;
    const std::string word = lower.substr(wordStart, wordEnd - wordStart);
    const bool barWord = word == "bar" || word == "bars" || word == "compasso" || word == "compassos";
    if (end + 1 < lower.size() && lower[end] == '.' && isDigit(lower[end + 1])) {
      // bar.beat[.sub]
      std::size_t tail = end + 1;
      while (tail < lower.size() && (isDigit(lower[tail]) || lower[tail] == '.')) ++tail;
      std::size_t unit = tail;
      while (unit < lower.size() && lower[unit] == ' ') ++unit;
      std::size_t unitEnd = unit;
      while (unitEnd < lower.size() && (std::isalpha(static_cast<unsigned char>(lower[unitEnd])) || lower[unitEnd] == '%'))
        ++unitEnd;
      static const std::set<std::string> kUnits = {"%",  "db",   "dbfs", "dbtp", "lufs", "hz",    "khz",  "ms",  "s",
                                                   "sec", "seg", "st",  "ct",   "cents", "bpm", "x",    "k"};
      const bool hasUnit = kUnits.count(lower.substr(unit, unitEnd - unit)) > 0;
      if (!hasUnit && barOk(number)) {
        try {
          const double beat = comments::parseAt(project, lower.substr(i, tail - i));
          out.emplace_back(beat, beat);
        } catch (const CommandError&) {
          // Not a position (beat 7 in 4/4): ignore.
        }
      }
      i = tail;
      continue;
    }
    if (barWord) {
      int to = number;
      std::size_t next = end;
      if (next + 1 < lower.size() && lower[next] == '-') {
        std::size_t k = next + 1;
        while (k < lower.size() && lower[k] == ' ') ++k;
        if (k < lower.size() && isDigit(lower[k])) {
          std::size_t e = k;
          while (e < lower.size() && isDigit(lower[e])) ++e;
          to = std::atoi(lower.substr(k, e - k).c_str());
          next = e;
        }
      }
      addBars(number, to);
      i = next;
      continue;
    }
    i = end;
  }
  return out;
}

// What an agent needs to act on the comment without further reads: who and what is
// there, the notes in the anchored stretch (notation that clip.write accepts back
// with --mode merge --at <at>), audio, markers, tempo, plugin parameters.
json contextOf(CommandContext& context, const Project& project, const Comment& comment) {
  json out = json::object();
  const CommentAnchor& anchor = comment.anchor;
  const auto range = comments::extent(project, comment);

  // The stretch of time to show: the range; a point's whole bar; a clip comment's clip.
  std::optional<std::pair<double, double>> window;
  if (range) {
    if (range->second > range->first + kEps)
      window = range;
    else
      window = std::make_pair(notation::BarGrid::forClip(project, 0).barStart(range->first),
                              nextBarLine(project, range->first + 1e-6));
  }
  // Places the text names just outside the window ("the note on 14.1" on a comment
  // about bars 12-13) widen it, up to kMaxExtraBars bars; farther ones are listed.
  if (window) {
    constexpr int kMaxExtraBars = 4;
    const auto barOf = [&](double beat) { return beatToBarPosition(project, beat + kEps).bar; };
    const auto barsIn = [&](double from, double to) { return barOf(to - 2 * kEps) - barOf(from) + 1; };
    json added = json::array();
    json elsewhere = json::array();
    for (auto [from, to] : mentionedRanges(project, comment.text)) {
      const std::string where = comments::positionText(project, from, to > from + kEps ? std::optional<double>(to) : std::nullopt);
      if (to <= from + kEps) {
        to = nextBarLine(project, from + 1e-6);
        from = notation::BarGrid::forClip(project, 0).barStart(from);
      }
      if (from >= window->first - kEps && to <= window->second + kEps) continue;
      const double first = std::min(window->first, from);
      const double last = std::max(window->second, to);
      if (barsIn(first, last) <= barsIn(window->first, window->second) + kMaxExtraBars) {
        window = std::make_pair(first, last);
        added.push_back(where);
      } else {
        elsewhere.push_back(where);
      }
    }
    if (!added.empty()) out["windowWidenedFor"] = added;
    if (!elsewhere.empty()) out["mentionedElsewhere"] = elsewhere;
  }
  const double focus = range ? range->first : 0.0;
  const TimeSig sig = timeSigAt(project, focus);
  out["tempo"] = json{{"bpm", bpmAt(project, focus)}, {"timeSig", std::to_string(sig.num) + "/" + std::to_string(sig.den)}};
  if (!project.key.empty()) out["key"] = project.key;
  if (window) out["window"] = json::array({tidy(window->first), tidy(window->second)});

  const Track* track = anchor.track.empty() || anchor.track == kMasterId ? nullptr : project.findTrack(anchor.track);
  if (track != nullptr) {
    json info = {{"id", track->id}, {"name", track->name}};
    if (track->instrument) info["instrument"] = slotInfo(context, ConstSlotRef{track, &*track->instrument, true});
    if (!track->fx.empty()) {
      json fx = json::array();
      for (const auto& slot : track->fx) fx.push_back(json{{"slot", slot.id}, {"plugin", slot.plugin}});
      info["fx"] = fx;
    }
    out["track"] = info;
  }

  if (!anchor.slot.empty()) {
    if (const auto ref = project.findSlot(anchor.slot)) {
      json slot = slotInfo(context, ref);
      if (!anchor.param.empty()) {
        json param = anchor.param;
        if (anchor.param.size() <= 6 &&
            std::all_of(anchor.param.begin(), anchor.param.end(), [](char c) { return c >= '0' && c <= '9'; }))
          param = std::stoi(anchor.param);
        if (const auto value = engineQuery(context, "plugin.getParam", json{{"slot", ref.slot->id}, {"param", param}}))
          slot["param"] = *value;
      } else {
        slot.update(paramsFor(context, ref.slot->id, comment));
      }
      out["slot"] = slot;
    }
  }

  // Clips in the window: the anchored clip, else the track's, else every track's.
  std::vector<std::pair<const Track*, const Clip*>> clips;
  if (!anchor.clip.empty()) {
    if (const auto ref = project.findClip(anchor.clip)) {
      clips.emplace_back(ref.track, ref.clip);
      if (!window) window = std::make_pair(ref.clip->start, ref.clip->end());
    }
  } else if (window) {
    for (const auto& candidate : project.tracks) {
      if (track != nullptr && candidate.id != track->id) continue;
      if (anchor.track == kMasterId) break;
      for (const auto& clip : candidate.clips)
        if (clip.start < window->second - kEps && clip.end() > window->first + kEps) clips.emplace_back(&candidate, &clip);
    }
  } else if (track != nullptr) {
    // A remark about a whole track: its clips, without notes.
    json list = json::array();
    for (const auto& clip : track->clips) list.push_back(cmdsupport::clipSummary(*track, clip));
    out["clips"] = list;
  }

  if (window) {
    json midi = json::array();
    json audio = json::array();
    std::size_t budget = kMaxContextNotes;
    for (const auto& [owner, clip] : clips) {
      const double from = std::max(0.0, window->first - clip->start);
      const double to = std::min(clip->length, window->second - clip->start);
      if (clip->type == ClipType::Midi) {
        midi.push_back(cmdsupport::notesWindow(project, *owner, *clip, from, std::max(to, from + kEps), anchor.pitchLow,
                                               anchor.pitchHigh, budget));
      } else {
        audio.push_back(json{{"clip", clip->id}, {"track", owner->id}, {"name", clip->name}, {"start", tidy(clip->start)},
                             {"length", tidy(clip->length)}, {"file", clip->file}});
      }
    }
    if (!midi.empty()) out["midi"] = midi;
    if (!audio.empty()) out["audio"] = audio;
    json markers = json::array();
    for (const auto& marker : project.markers) {
      const double end = marker.beat + marker.length;
      const bool inside = marker.length > 0 ? (marker.beat < window->second && end > window->first)
                                            : (marker.beat >= window->first && marker.beat < window->second);
      if (inside) markers.push_back(json{{"id", marker.id}, {"name", marker.name}, {"beat", marker.beat}, {"length", marker.length}});
    }
    if (!markers.empty()) out["markers"] = markers;
  }
  return out;
}

json commentGet(CommandContext& context, const json& params) {
  const Project& project = context.project();
  const Comment& comment = project.requireComment(idOf(params));
  json result = json(commentToJson(comment));
  if (const json beats = beatsOf(project, comment); !beats.is_null()) result["beats"] = beats;
  if (comments::isOrphaned(project, comment)) result["orphaned"] = true;
  if (params.at("context").get<bool>()) result["context"] = contextOf(context, project, comment);
  return result;
}

// --- comment.wait -------------------------------------------------------------------------------

json openFor(const Project& project, const CallerInfo& caller, const std::optional<std::string>& assignee) {
  json rows = json::array();
  for (const Comment* comment : sortedComments(project)) {
    if (!comment->isOpen()) continue;
    if (!comments::matchesAssignee(comment->assignee, assignee.value_or(caller.kind))) continue;
    rows.push_back(rowOf(project, *comment));
  }
  return rows;
}

// The names the front-ends fall back to when nobody named the caller (no --author,
// MAXDAW_AUTHOR or MCP clientInfo). Two agents, or an agent and a human at a terminal,
// may well both be "cli", so such a name cannot tell "my own change" from someone
// else's.
bool isSharedDefaultName(const std::string& name) {
  return name == "cli" || name == "mcp" || name == "agent" || name == "human";
}

json commentWait(CommandContext& context, const json& params) {
  Session& session = context.session();
  CommentFeed& feed = session.commentFeed();
  const CallerInfo caller = context.caller();
  const std::optional<std::string> assignee =
      params.contains("assignee") ? std::optional<std::string>(params.at("assignee").get<std::string>()) : std::nullopt;
  // With a shared default name every change wakes the caller, its own included
  // ('by' says whose it is): better a spurious wake-up than a missed request.
  const bool sharedName = isSharedDefaultName(caller.name);
  const auto addHint = [&](json& result) {
    if (sharedName)
      result["hint"] = "Your name '" + caller.name +
                       "' is the default others may share, so your own changes wake you too. Set MAXDAW_AUTHOR (or "
                       "--author) to a name of your own, distinct per agent.";
  };

  const auto current = [&](bool reset) {
    const std::uint64_t cursor = feed.revision();
    const auto snapshot = session.snapshotOnMainThread();
    json result = {{"cursor", cursor}, {"changes", json::array()}, {"open", openFor(*snapshot, caller, assignee)}};
    if (reset) result["reset"] = true;
    addHint(result);
    return result;
  };
  if (!params.contains("since")) return current(false);
  const auto since = params.at("since").get<std::uint64_t>();
  // A cursor from before a host restart: start over rather than wait for a count
  // this host has not reached.
  if (since > feed.revision()) return current(true);

  const auto timeout = std::chrono::milliseconds(static_cast<long long>(params.at("timeoutSec").get<double>() * 1000.0));
  const CommentFeed::Filter filter = [&](const CommentEvent& event) {
    if (!sharedName && event.by == caller.name && event.byKind == caller.kind) return false;
    return !assignee || comments::matchesAssignee(event.assignee, *assignee);
  };
  const CommentFeed::WaitResult waited = feed.wait(since, filter, timeout);
  // Another project was opened (or created, or reloaded with other comments) meanwhile.
  if (waited.reset && !waited.shutdown) return current(true);

  json changes = json::array();
  std::vector<std::string> touched;
  for (const auto& event : waited.events) {
    json change = {{"id", event.comment}, {"action", event.action}, {"by", event.by}, {"byKind", event.byKind}};
    if (!event.text.empty()) change["text"] = event.text;
    changes.push_back(std::move(change));
    if (std::find(touched.begin(), touched.end(), event.comment) == touched.end()) touched.push_back(event.comment);
  }
  json result = {{"cursor", waited.cursor}, {"changes", changes}};
  if (!touched.empty() && !waited.shutdown) {
    const auto snapshot = session.snapshotOnMainThread();
    json rows = json::array();
    for (const auto& id : touched)
      if (const Comment* comment = snapshot->findComment(id)) rows.push_back(rowOf(*snapshot, *comment));
    result["comments"] = rows;
  }
  if (waited.timedOut) result["timedOut"] = true;
  if (waited.shutdown) result["shutdown"] = true;
  if (waited.truncated) result["truncated"] = true;
  addHint(result);
  return result;
}

// --- specs ---------------------------------------------------------------------------------------

std::vector<schema::Param> positionParams() {
  return {
      schema::num("start", "Project beat where it starts (with clip: still a project beat)").min(0),
      schema::num("end", "Project beat where it ends (exclusive); omit for a point"),
      schema::any("bars", "Bars instead of beats: \"5\" or \"5-6\" (start of bar 5 to end of bar 6)"),
      schema::integer("bar", "One whole bar (1-based)").min(1).max(100000),
      schema::str("at", "A point as bar.beat: \"5.3\" = bar 5 beat 3; \"5.2.50\" = beat 2.5"),
  };
}

std::vector<schema::Param> anchorParams() {
  std::vector<schema::Param> params = {
      schema::str("track", "Track id, or 'master'"),
      schema::str("clip", "Clip id: the comment moves with the clip"),
      schema::str("slot", "Plugin slot id (instrument or effect) the remark is about"),
      schema::any("param", "Plugin parameter name or index within the slot"),
      schema::integer("pitchLow", "Lowest MIDI note concerned (C4 = 60), e.g. a drum voice").min(0).max(127),
      schema::integer("pitchHigh", "Highest MIDI note concerned").min(0).max(127),
  };
  for (auto& param : positionParams()) params.push_back(param);
  return params;
}

schema::Param authorParam() { return schema::str("author", "Override the author name (default: the caller)"); }
schema::Param authorKindParam() {
  return schema::str("authorKind", "Override the author kind").oneOf({"human", "agent"});
}

// schema::object for a list built at run time (same output).
json objectSchema(const std::vector<schema::Param>& params) {
  json schema = schema::none();
  json required = json::array();
  for (const auto& param : params) {
    schema["properties"][param.name()] = param.schema();
    if (param.isRequired()) required.push_back(param.name());
  }
  if (!required.empty()) schema["required"] = std::move(required);
  return schema;
}

}  // namespace

void registerCommentCommands(CommandRegistry& registry) {
  const auto idParam = [] { return schema::str("id", "Comment id, e.g. n12").required(); };
  const auto assigneeParam = [](const char* description) {
    return schema::str("assignee", description).oneOf({"agent", "human", "any"});
  };
  const auto tagsParam = [] {
    return schema::array("tags", "Short lower-case words: todo, question, idea, mix, arrangement, sound, timing")
        .items(json{{"type", "string"}});
  };

  {
    CommandSpec spec;
    spec.name = "comment.add";
    spec.summary = "Leave a comment at an exact place: track, clip, plugin, bars, notes";
    spec.details =
        "The collaboration channel between the human and agents. Anchor it as precisely as you can: track (or "
        "'master'), clip (it then moves with the clip), slot (+ param) for a plugin, a time (start/end beats, "
        "bars \"5-6\", bar 5 or at \"5.3\") and pitchLow/pitchHigh for notes or a drum voice. Positions are "
        "project beats/bars even when a clip is given, and must then lie inside the clip (a clip at bar 5 is "
        "--bars 5, not --bars 1). No anchor = about the whole project. The assignee "
        "defaults to the other party: a human's comment is for an agent and vice versa. Comments are not "
        "undo steps; they are saved with the project. Result: {id, label, assignee, beats?}.";
    std::vector<schema::Param> params = {schema::str("message", "The request or remark (stored as the comment's text)").required()};
    for (auto& param : anchorParams()) params.push_back(param);
    params.push_back(assigneeParam("Who should act (default: agent when a human writes, human when an agent does)"));
    params.push_back(tagsParam());
    params.push_back(authorParam());
    params.push_back(authorKindParam());
    spec.params = objectSchema(params);
    spec.examples = {
        "maxdaw comment.add --track t3 --bars 5-6 --message \"fill mais agressivo\"",
        "maxdaw comment.add --clip c4 --at 12.1 --pitchLow 48 --pitchHigh 60 --message \"voicing embolado aqui\"",
        "maxdaw comment.add --slot p7 --message \"BBC SO strings: too much reverb\" --tags '[\"mix\"]'",
        "maxdaw comment.add --assignee human --tags '[\"question\"]' --message \"Kontakt Studio Drummer ok, or a "
        "different kit?\" --track t3"};
    registry.add(std::move(spec), commentAdd);
  }
  {
    CommandSpec spec;
    spec.name = "comment.list";
    spec.summary = "Comments as compact rows sorted by position (default: open ones)";
    spec.details =
        "Filters: status (open by default, or done, wontdo, all), assignee (comments for 'any' match every "
        "assignee), track, clip, a time range (start/end, bars, bar or at; comments about no particular time "
        "always match), tag, author, orphaned (target deleted). Rows: {id, where, beats?, track?, clip?, slot?, "
        "assignee, status, author, authorKind, text (cut at 160 chars), replies, tags?, answer?, orphaned?}; "
        "'answer' is the last reply of an answered question (tag 'answered', see comment.resolve). In 'where', "
        "\"bar 6\" is all of bar 6 and \"bar 6.1\" a point on its first beat. comment.get gives the whole thread "
        "and the musical context.";
    std::vector<schema::Param> params = {
        schema::str("status", "Which comments").oneOf({"open", "done", "wontdo", "all"}).def("open"),
        assigneeParam("Only comments for this party (and those for 'any')"),
        schema::str("track", "Only comments on this track (or 'master')"),
        schema::str("clip", "Only comments on this clip"),
        schema::str("tag", "Only comments with this tag"),
        schema::str("author", "Only comments written by this name"),
        schema::boolean("orphaned", "true: only comments whose track/clip/slot was deleted; false: none of them"),
        schema::integer("limit", "Maximum rows").min(1).max(1000).def(100),
    };
    for (auto& param : positionParams()) params.push_back(param);
    spec.params = objectSchema(params);
    spec.examples = {"maxdaw comment.list --assignee agent", "maxdaw comment.list --status all --track t3 --bars 5-8",
                     "maxdaw comment.list --tag question --assignee human"};
    registry.add(std::move(spec), commentList);
  }
  {
    CommandSpec spec;
    spec.name = "comment.get";
    spec.summary = "One comment with its thread and the music at its anchor (call before acting)";
    spec.details =
        "Returns the stored comment (anchor positions are clip-relative when it has a clip), 'beats' in "
        "project beats, 'orphaned' when its target is gone, and with context (default) what is there: tempo "
        "and time signature, the track with its instrument and effects, the plugin slot (and its parameters "
        "when the engine runs), markers, audio clips, and for each MIDI clip in the window the notes that start "
        "there in notation, with the window start 'at' (clip beat) and the clip note 'indices'; notes that "
        "started earlier and still sound in the window (held chords, ties) are listed in 'held' [{index, note, "
        "start, length, velocity}] (clip beats), not in 'notes'. To rewrite the passage: note.remove --clip "
        "<clip> --indices <indices>, then clip.write --clip <clip> --mode merge --at <at> --notes <new notation> "
        "(the notation shown reads back to the same notes). A point comment's window is its bar; places the "
        "text names (\"14.1\", \"bars 12-13\", \"compasso 9\") within 4 bars of it widen the window "
        "('windowWidenedFor'), farther ones are listed in 'mentionedElsewhere'. pitchLow/pitchHigh limit the "
        "notes shown; 'outsideBand' counts the window's other notes. For a plugin slot: its parameters when it "
        "has at most 32; for a larger plugin those named after words of the comment, with paramCount (query "
        "the rest with plugin.params). 'program' is the plugin's current factory program.";
    spec.params = schema::object({idParam(), schema::boolean("context", "Include the musical context").def(true)});
    spec.examples = {"maxdaw comment.get --id n12", "maxdaw comment.get --id n12 --no-context"};
    registry.add(std::move(spec), commentGet);
  }
  {
    CommandSpec spec;
    spec.name = "comment.reply";
    spec.summary = "Add a reply to a comment's thread";
    spec.details = "Replying does not change the status; use comment.resolve when the request is done.";
    spec.params = schema::object({idParam(), schema::str("message", "The reply").required(), authorParam(), authorKindParam()});
    spec.examples = {"maxdaw comment.reply --id n12 --message \"Which bar exactly, 6 or 7?\""};
    registry.add(std::move(spec), commentReply);
  }
  {
    CommandSpec spec;
    spec.name = "comment.resolve";
    spec.summary = "Close a comment: done (or wontdo) with one sentence saying what changed";
    spec.details =
        "resolution is required: say what you changed and where (\"Rewrote the fill in bars 5-6 of c4 with 16th "
        "toms and a crash on 7.1\"), or why not, for wontdo. The human sees it in the window. Fails with "
        "E_STATE when the comment is not open. Answering a question: resolving (done) a comment tagged "
        "'question' that someone else asked does not close it; the resolution becomes a reply, the tag "
        "becomes 'answered' and the comment goes back, still open, to the asker's kind, who acts on the answer "
        "and resolves it (result {id, status: open, answered: true, assignee}; comment.wait reports action "
        "'answered'). close=true closes it anyway.";
    spec.params = schema::object({
        idParam(),
        schema::str("resolution", "What was done (or why not), one sentence; for a question, the answer").required(),
        schema::str("status", "done or wontdo").oneOf({"done", "wontdo"}).def("done"),
        schema::boolean("close", "Close an answered question instead of handing it back to the asker").def(false),
        authorParam(),
        authorKindParam(),
    });
    spec.examples = {"maxdaw comment.resolve --id n12 --resolution \"Fill in bars 5-6 now uses 16th toms and ends on a crash\"",
                     "maxdaw comment.resolve --id n9 --status wontdo --resolution \"Kept the reverb: the human asked for it in n4\"",
                     "maxdaw comment.resolve --id n14 --resolution \"Rhodes\"   # answers the agent's question n14"};
    registry.add(std::move(spec), commentResolve);
  }
  {
    CommandSpec spec;
    spec.name = "comment.reopen";
    spec.summary = "Reopen a resolved comment, optionally saying why";
    spec.details = "The previous resolution is kept in the thread as a reply.";
    spec.params = schema::object({idParam(), schema::str("message", "Why it needs more work (added as a reply)"), authorParam(), authorKindParam()});
    spec.examples = {"maxdaw comment.reopen --id n12 --message \"Still too timid at 6.3\""};
    registry.add(std::move(spec), commentReopen);
  }
  {
    CommandSpec spec;
    spec.name = "comment.set";
    spec.summary = "Edit a comment: text, assignee, tags or its anchor";
    spec.details =
        "Only what you pass changes. Anchor fields work as in comment.add (positions in project beats/bars, "
        "inside the clip when there is one; attaching to a clip keeps the comment's time, which must then be "
        "inside that clip); 'clear' removes parts of the anchor: \"range\", \"pitch\", \"clip\", \"slot\", "
        "\"param\", \"track\".";
    std::vector<schema::Param> params = {idParam(), schema::str("message", "New text"),
                                         assigneeParam("Who should act"), tagsParam()};
    for (auto& param : anchorParams()) params.push_back(param);
    params.push_back(schema::array("clear", "Anchor parts to remove: range, pitch, clip, slot, param, track")
                         .items(json{{"type", "string"}, {"enum", {"range", "pitch", "clip", "slot", "param", "track"}}}));
    params.push_back(authorParam());
    params.push_back(authorKindParam());
    spec.params = objectSchema(params);
    spec.examples = {"maxdaw comment.set --id n12 --assignee human", "maxdaw comment.set --id n12 --bars 7-8",
                     "maxdaw comment.set --id n12 --clear '[\"range\"]'"};
    registry.add(std::move(spec), commentSet);
  }
  {
    CommandSpec spec;
    spec.name = "comment.remove";
    spec.summary = "Delete a comment and its thread (prefer comment.resolve)";
    spec.params = schema::object({idParam(), authorParam(), authorKindParam()});
    spec.examples = {"maxdaw comment.remove --id n12"};
    registry.add(std::move(spec), commentRemove);
  }
  {
    CommandSpec spec;
    spec.name = "comment.wait";
    spec.summary = "Wait until someone else adds, replies to or resolves a comment";
    spec.details =
        "Long poll. Without 'since': returns at once {cursor, changes: [], open: [rows of open comments for "
        "you]}. With since=<cursor>: returns as soon as a comment was added/updated/replied/resolved/answered/"
        "reopened/removed by someone OTHER than you after that cursor: {cursor, changes: [{id, action, by, byKind, "
        "text?}], comments: [rows]} ('text' is the reply, the resolution, the answer or the reopen note); or {cursor, "
        "changes: [], timedOut: true} after timeoutSec, or at once when the human writes to you in MaxDaw Live (their "
        "words come with the result). Pass the returned cursor to the next call. 'assignee' "
        "limits it to comments for that party. {cursor, changes: [], open: [rows], reset: true} means the cursor "
        "is from an earlier host, or another project was opened, created or reloaded with other comments since: "
        "work from 'open' and wait with the new cursor. \"You\" is your name (MAXDAW_AUTHOR / --author / the MCP client's name); under a "
        "default name (cli, mcp) your own changes wake you too and the result has a 'hint'. Runs off the main "
        "thread; does not block the window.";
    spec.params = schema::object({
        schema::integer("since", "Cursor from the previous comment.wait (omit for the current state)")
            .min(0)
            .max(9007199254740991.0),
        assigneeParam("Only changes to comments for this party (default: any)"),
        schema::num("timeoutSec", "Give up after this many seconds").min(0).max(600).def(60),
    });
    spec.thread = CommandThread::Worker;
    spec.examples = {"maxdaw comment.wait", "maxdaw comment.wait --since 42 --timeoutSec 300 --assignee agent"};
    registry.add(std::move(spec), commentWait);
  }
}

}  // namespace maxdaw
