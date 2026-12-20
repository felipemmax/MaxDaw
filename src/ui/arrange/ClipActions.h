#pragma once

#include <string>
#include <vector>

#include "core/model/Project.h"

namespace maxdaw::ui {

struct Shell;

// What Edit > Copy holds: copies of the clips with the track row each came from.
// It is a clipboard, not project state: the source clips may be gone by paste time.
struct ClipClipboard {
  struct Item {
    Clip clip;
    int trackOffset = 0;  // rows below the topmost copied clip
  };
  std::vector<Item> items;
  double origin = 0;  // start of the earliest copied clip
  bool empty() const { return items.empty(); }
};

// Edit operations on the current selection, shared by the menu, the keyboard
// shortcuts and the context menus. Each is one undo step.
namespace actions {

void selectAllClips(Shell& shell);
void deleteSelection(Shell& shell);
void duplicateSelection(Shell& shell);
void splitAtCursor(Shell& shell);
void copySelection(Shell& shell);
void cutSelection(Shell& shell);
void paste(Shell& shell);
void toggleMuteSelectedTracks(Shell& shell);
void removeSelectedTracks(Shell& shell);
void duplicateSelectedTracks(Shell& shell);
void addMidiClipAt(Shell& shell, const std::string& trackId, double beat);
void renameClip(Shell& shell, const std::string& clipId);

}  // namespace actions

}  // namespace maxdaw::ui
