#include "core/model/Project.h"

#include <algorithm>
#include <array>
#include <utility>

#include "core/commands/CommandError.h"
#include "core/util/Text.h"

namespace maxdaw {

namespace {

// Builds the E_NOT_FOUND error shared by all require* helpers.
[[noreturn]] void throwNotFound(std::string_view kind, std::string_view id,
                                const std::vector<std::string>& validIds,
                                std::string_view listCommand) {
  // No "did you mean": short ids are all within one edit of each other, so a guess
  // would only repeat part of the list below.
  std::string hint;
  if (validIds.empty()) {
    hint += "The project has no " + std::string(kind) + "s yet.";
  } else {
    constexpr std::size_t maxListed = 40;
    std::vector<std::string> shown(validIds.begin(),
                                   validIds.begin() + static_cast<std::ptrdiff_t>(std::min(validIds.size(), maxListed)));
    hint += "Valid " + std::string(kind) + " ids: " + text::join(shown, ", ");
    if (validIds.size() > maxListed)
      hint += ", ... (" + std::to_string(validIds.size()) + " total; run '" + std::string(listCommand) + "')";
    hint += ".";
  }
  throw CommandError(errc::notFound, "No " + std::string(kind) + " with id '" + std::string(id) + "'", hint);
}

}  // namespace

Clip* Track::findClip(std::string_view clipId) {
  return const_cast<Clip*>(std::as_const(*this).findClip(clipId));
}

const Clip* Track::findClip(std::string_view clipId) const {
  for (const auto& clip : clips)
    if (clip.id == clipId) return &clip;
  return nullptr;
}

std::string Project::allocId(char prefix) {
  return std::string(1, prefix) + std::to_string(nextId++);
}

const Track* Project::findTrack(std::string_view id) const {
  for (const auto& track : tracks)
    if (track.id == id) return &track;
  return nullptr;
}

Track* Project::findTrack(std::string_view id) {
  return const_cast<Track*>(std::as_const(*this).findTrack(id));
}

int Project::trackIndex(std::string_view id) const {
  for (std::size_t i = 0; i < tracks.size(); ++i)
    if (tracks[i].id == id) return static_cast<int>(i);
  return -1;
}

ConstClipRef Project::findClip(std::string_view id) const {
  for (const auto& track : tracks)
    if (const Clip* clip = track.findClip(id)) return {&track, clip};
  return {};
}

ClipRef Project::findClip(std::string_view id) {
  const auto ref = std::as_const(*this).findClip(id);
  return {const_cast<Track*>(ref.track), const_cast<Clip*>(ref.clip)};
}

ConstSlotRef Project::findSlot(std::string_view id) const {
  for (const auto& track : tracks) {
    if (track.instrument && track.instrument->id == id) return {&track, &*track.instrument, true};
    for (const auto& slot : track.fx)
      if (slot.id == id) return {&track, &slot, false};
  }
  for (const auto& slot : master.fx)
    if (slot.id == id) return {nullptr, &slot, false};
  return {};
}

SlotRef Project::findSlot(std::string_view id) {
  const auto ref = std::as_const(*this).findSlot(id);
  return {const_cast<Track*>(ref.track), const_cast<PluginSlot*>(ref.slot), ref.isInstrument};
}

const Marker* Project::findMarker(std::string_view id) const {
  for (const auto& marker : markers)
    if (marker.id == id) return &marker;
  return nullptr;
}

Marker* Project::findMarker(std::string_view id) {
  return const_cast<Marker*>(std::as_const(*this).findMarker(id));
}

const Track& Project::requireTrack(std::string_view id) const {
  if (const Track* track = findTrack(id)) return *track;
  throwNotFound("track", id, trackIds(), "track.list");
}

Track& Project::requireTrack(std::string_view id) {
  return const_cast<Track&>(std::as_const(*this).requireTrack(id));
}

ConstClipRef Project::requireClip(std::string_view id) const {
  if (const auto ref = findClip(id)) return ref;
  throwNotFound("clip", id, clipIds(), "project.overview");
}

ClipRef Project::requireClip(std::string_view id) {
  const auto ref = std::as_const(*this).requireClip(id);
  return {const_cast<Track*>(ref.track), const_cast<Clip*>(ref.clip)};
}

ConstSlotRef Project::requireSlot(std::string_view id) const {
  if (const auto ref = findSlot(id)) return ref;
  throwNotFound("plugin slot", id, slotIds(), "project.overview");
}

SlotRef Project::requireSlot(std::string_view id) {
  const auto ref = std::as_const(*this).requireSlot(id);
  return {const_cast<Track*>(ref.track), const_cast<PluginSlot*>(ref.slot), ref.isInstrument};
}

const Marker& Project::requireMarker(std::string_view id) const {
  if (const Marker* marker = findMarker(id)) return *marker;
  std::vector<std::string> ids;
  for (const auto& marker : markers) ids.push_back(marker.id);
  throwNotFound("marker", id, ids, "project.overview");
}

Marker& Project::requireMarker(std::string_view id) {
  return const_cast<Marker&>(std::as_const(*this).requireMarker(id));
}

const Comment* Project::findComment(std::string_view id) const {
  for (const auto& comment : comments)
    if (comment.id == id) return &comment;
  return nullptr;
}

Comment* Project::findComment(std::string_view id) {
  return const_cast<Comment*>(std::as_const(*this).findComment(id));
}

const Comment& Project::requireComment(std::string_view id) const {
  if (const Comment* comment = findComment(id)) return *comment;
  throwNotFound("comment", id, commentIds(), "comment.list --status all");
}

Comment& Project::requireComment(std::string_view id) {
  return const_cast<Comment&>(std::as_const(*this).requireComment(id));
}

std::vector<std::string> Project::commentIds() const {
  std::vector<std::string> ids;
  ids.reserve(comments.size());
  for (const auto& comment : comments) ids.push_back(comment.id);
  return ids;
}

std::vector<std::string> Project::trackIds() const {
  std::vector<std::string> ids;
  ids.reserve(tracks.size());
  for (const auto& track : tracks) ids.push_back(track.id);
  return ids;
}

std::vector<std::string> Project::clipIds() const {
  std::vector<std::string> ids;
  for (const auto& track : tracks)
    for (const auto& clip : track.clips) ids.push_back(clip.id);
  return ids;
}

std::vector<std::string> Project::slotIds() const {
  std::vector<std::string> ids;
  forEachSlot([&](const PluginSlot& slot) { ids.push_back(slot.id); });
  return ids;
}

double Project::lengthBeats() const {
  double end = 0;
  for (const auto& track : tracks)
    for (const auto& clip : track.clips) end = std::max(end, clip.end());
  for (const auto& marker : markers) end = std::max(end, marker.beat + marker.length);
  return end;
}

std::string defaultTrackColor(std::size_t index) {
  static constexpr std::array<const char*, 10> palette = {
      "#4F9DDE", "#E0764A", "#5DBB7A", "#C76BD1", "#E3B341",
      "#4FC4C4", "#E05C7A", "#8C8FE8", "#9BB85C", "#D98F4E"};
  return palette[index % palette.size()];
}

}  // namespace maxdaw
