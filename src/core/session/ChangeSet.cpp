#include "core/session/ChangeSet.h"

#include <algorithm>
#include <map>

namespace maxdaw {

namespace {

// Routing and plugin slots: a change here alters the shape of the playback graph.
bool sameGraphShape(const Track& a, const Track& b) {
  return a.output == b.output && a.sends == b.sends && a.instrument == b.instrument && a.fx == b.fx;
}

bool sameTrackProperties(const Track& a, const Track& b) {
  return a.name == b.name && a.color == b.color && a.volumeDb == b.volumeDb && a.pan == b.pan &&
         a.mute == b.mute && a.solo == b.solo && a.arm == b.arm && a.automation == b.automation &&
         a.extra == b.extra;
}

void addUnique(std::vector<std::string>& list, const std::string& id) {
  if (std::find(list.begin(), list.end(), id) == list.end()) list.push_back(id);
}

// Slot id -> (slot, owner). The owner is the track id, or "master"; an instrument
// and an effect slot of the same track count as different owners.
struct OwnedSlot {
  const PluginSlot* slot = nullptr;
  std::string owner;
};

std::map<std::string, OwnedSlot> slotsOf(const Project& project) {
  std::map<std::string, OwnedSlot> slots;
  for (const auto& track : project.tracks) {
    if (track.instrument) slots[track.instrument->id] = {&*track.instrument, track.id + ":instrument"};
    for (const auto& slot : track.fx) slots[slot.id] = {&slot, track.id};
  }
  for (const auto& slot : project.master.fx) slots[slot.id] = {&slot, kMasterId};
  return slots;
}

}  // namespace

ChangeSet diffProjects(const Project& before, const Project& after) {
  ChangeSet changes;

  if (before.tempo != after.tempo || before.timeSig != after.timeSig) changes.tempo = true;
  if (before.name != after.name || before.key != after.key || before.sampleRate != after.sampleRate ||
      before.master.volumeDb != after.master.volumeDb || before.master.extra != after.master.extra ||
      before.extra != after.extra)
    changes.settings = true;
  if (before.loop != after.loop || before.markers != after.markers) changes.transport = true;
  if (before.comments != after.comments) changes.comments = true;
  if (before.master.fx != after.master.fx) changes.structure = true;

  if (before.trackIds() != after.trackIds()) changes.structure = true;

  std::map<std::string, const Clip*> clipsBefore;
  for (const auto& track : before.tracks)
    for (const auto& clip : track.clips) clipsBefore[clip.id] = &clip;

  for (const auto& track : after.tracks) {
    const Track* old = before.findTrack(track.id);
    if (old == nullptr) {
      addUnique(changes.tracks, track.id);
    } else {
      if (!sameGraphShape(*old, track)) {
        changes.structure = true;
        addUnique(changes.tracks, track.id);
      }
      if (!sameTrackProperties(*old, track)) addUnique(changes.tracks, track.id);
    }
    for (const auto& clip : track.clips) {
      const auto it = clipsBefore.find(clip.id);
      const bool sameOwner = old != nullptr && old->findClip(clip.id) != nullptr;
      if (it == clipsBefore.end() || !sameOwner || !(*it->second == clip)) addUnique(changes.clips, clip.id);
      if (it != clipsBefore.end()) clipsBefore.erase(it);
    }
  }
  // Whatever is left existed before and is gone now.
  for (const auto& entry : clipsBefore) addUnique(changes.clips, entry.first);
  for (const auto& track : before.tracks)
    if (after.findTrack(track.id) == nullptr) addUnique(changes.tracks, track.id);

  const auto slotsBefore = slotsOf(before);
  const auto slotsAfter = slotsOf(after);
  for (const auto& [id, now] : slotsAfter) {
    const auto was = slotsBefore.find(id);
    if (was == slotsBefore.end() || was->second.owner != now.owner || !(*was->second.slot == *now.slot))
      changes.slots.push_back(id);
  }
  for (const auto& entry : slotsBefore)
    if (slotsAfter.find(entry.first) == slotsAfter.end()) changes.slots.push_back(entry.first);
  if (!changes.slots.empty()) changes.structure = true;

  return changes;
}

}  // namespace maxdaw
