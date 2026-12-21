#pragma once

#include <string>
#include <vector>

#include "core/model/Project.h"

namespace maxdaw {

// What an edit touched, coarsely, so the engine recompiles and the UI repaints only
// what is needed. Computed by diffing the project before and after; commands never
// fill it in by hand.
struct ChangeSet {
  bool reset = false;      // a different project was loaded/created: rebuild everything
  bool structure = false;  // tracks added/removed/reordered, routing, sends or plugin slots changed
  bool tempo = false;      // tempo or time-signature map changed
  bool settings = false;   // project name, key, sample rate or master volume changed
  bool transport = false;  // loop region or markers changed
  std::vector<std::string> tracks;  // tracks whose own properties changed (not their clips)
  std::vector<std::string> clips;   // clips added, removed or modified
  // Plugin slots added, removed, moved to another owner, or whose own fields
  // (plugin, bypass, state, preset) changed. A pure reorder inside one FX chain is
  // `structure` only. Always comes with `structure`.
  std::vector<std::string> slots;
  // Project::comments changed (added, edited, replied, resolved, removed, or an
  // anchor/label that followed an edit). Comments never affect the sound.
  bool comments = false;

  // True when only loop/markers changed: nothing audible needs recompiling.
  bool transportOnly() const {
    return transport && !reset && !structure && !tempo && !settings && tracks.empty() && clips.empty() && slots.empty();
  }
  // True when something other than the transport (loop, markers) and the comments
  // changed, i.e. when a playback graph may need recompiling. Engine listeners use
  // this rather than `!transportOnly()`, which is also true for a comments-only change.
  bool audible() const {
    return reset || structure || tempo || settings || !tracks.empty() || !clips.empty() || !slots.empty();
  }
  bool empty() const {
    return !reset && !structure && !tempo && !settings && !transport && tracks.empty() && clips.empty() &&
           slots.empty() && !comments;
  }
};

ChangeSet diffProjects(const Project& before, const Project& after);

}  // namespace maxdaw
