#include "ui/arrange/ClipActions.h"

#include <algorithm>
#include <set>

#include "core/model/TempoMap.h"
#include "core/util/Files.h"
#include "ui/util/Shell.h"
#include "ui/util/UiText.h"

namespace maxdaw::ui::actions {

namespace {

struct Located {
  const Clip* clip;
  const Track* track;
  int trackIndex;
};

std::vector<Located> selectedClips(Shell& shell) {
  std::vector<Located> found;
  const Project& project = shell.project();
  for (std::size_t i = 0; i < project.tracks.size(); ++i)
    for (const auto& clip : project.tracks[i].clips)
      if (shell.state.isClipSelected(clip.id)) found.push_back({&clip, &project.tracks[i], static_cast<int>(i)});
  return found;
}

std::vector<std::string> idsFrom(const json& result) {
  std::vector<std::string> ids;
  if (!result.is_object()) return ids;
  if (const auto it = result.find("ids"); it != result.end() && it->is_array()) {
    for (const auto& id : *it)
      if (id.is_string()) ids.push_back(id.get<std::string>());
  } else if (const auto single = result.find("id"); single != result.end() && single->is_string()) {
    ids.push_back(single->get<std::string>());
  } else if (const auto clip = result.find("clip"); clip != result.end() && clip->is_string()) {
    ids.push_back(clip->get<std::string>());
  }
  return ids;
}

json noteRows(const Clip& clip) {
  json rows = json::array();
  for (const auto& note : clip.notes) rows.push_back(json::array({note.start, note.length, note.pitch, note.velocity}));
  return rows;
}

// Recreates a clip whose original no longer exists (pasting after a cut): notes,
// controllers, pitch bend, and an audio clip's settings. Keys of project.json that
// this version does not know (Clip::extra) have no command and are not carried over.
std::string recreateClip(Shell& shell, const Clip& clip, const std::string& trackId, double start, const std::string& gesture) {
  json add = {{"track", trackId}, {"start", start}, {"length", clip.length}, {"gesture", gesture}};
  if (!clip.name.empty()) add["name"] = clip.name;
  if (clip.type == ClipType::Audio) {
    add["type"] = "audio";
    std::string file = clip.file;
    try {
      file = files::toUtf8(shell.session().resolvePath(clip.file));
    } catch (const std::exception&) {
      // An unsaved project has no directory to resolve against; pass the path as it is.
    }
    add["file"] = file;
  } else {
    add["type"] = "midi";
  }
  const auto added = shell.runner.run("clip.add", add);
  if (!added) return {};
  const auto ids = idsFrom(*added);
  if (ids.empty()) return {};
  const std::string id = ids.front();
  if (clip.type == ClipType::Midi) {
    if (!clip.notes.empty()) shell.runner.run("note.add", json{{"clip", id}, {"notes", noteRows(clip)}, {"gesture", gesture}});
    if (!clip.cc.empty()) {
      json events = json::array();
      for (const auto& event : clip.cc) events.push_back(json::array({event.beat, event.controller, event.value}));
      shell.runner.run("clip.cc", json{{"clip", id}, {"events", events}, {"mode", "replace"}, {"gesture", gesture}});
    }
    if (!clip.bend.empty()) {
      json events = json::array();
      for (const auto& event : clip.bend) events.push_back(json::array({event.beat, event.value}));
      shell.runner.run("clip.bend", json{{"clip", id}, {"events", events}, {"mode", "replace"}, {"gesture", gesture}});
    }
    // Writing grows a clip to fit; what the shortened original hid stays hidden.
    const auto pastEnd = [&](double beat) { return beat > clip.length + 1e-9; };
    const bool hidden = std::any_of(clip.notes.begin(), clip.notes.end(), [&](const Note& n) { return pastEnd(n.start + n.length); }) ||
                        std::any_of(clip.cc.begin(), clip.cc.end(), [&](const CcEvent& e) { return pastEnd(e.beat); }) ||
                        std::any_of(clip.bend.begin(), clip.bend.end(), [&](const BendEvent& e) { return pastEnd(e.beat); });
    if (hidden) shell.runner.run("clip.set", json{{"clip", id}, {"length", clip.length}, {"gesture", gesture}});
  } else if (clip.gainDb != 0 || clip.fadeIn != 0 || clip.fadeOut != 0 || clip.offsetSec != 0) {
    shell.runner.run("clip.set", json{{"clip", id},
                                      {"gainDb", clip.gainDb},
                                      {"fadeIn", clip.fadeIn},
                                      {"fadeOut", clip.fadeOut},
                                      {"offsetSec", clip.offsetSec},
                                      {"gesture", gesture}});
  }
  return id;
}

}  // namespace

void selectAllClips(Shell& shell) {
  std::set<std::string> ids;
  for (const auto& id : shell.project().clipIds()) ids.insert(id);
  shell.state.setSelectedClips(std::move(ids));
}

void removeSelectedTracks(Shell& shell) {
  json commands = json::array();
  for (const auto& track : shell.project().tracks)
    if (shell.state.isTrackSelected(track.id)) commands.push_back({{"cmd", "track.remove"}, {"params", {{"id", track.id}}}});
  if (commands.empty()) {
    shell.runner.report("Select a track first", true);
    return;
  }
  shell.runner.runBatch(std::move(commands), "Remove tracks");
}

void duplicateSelectedTracks(Shell& shell) {
  json commands = json::array();
  for (const auto& track : shell.project().tracks)
    if (shell.state.isTrackSelected(track.id)) commands.push_back({{"cmd", "track.duplicate"}, {"params", {{"id", track.id}}}});
  if (commands.empty()) {
    shell.runner.report("Select a track first", true);
    return;
  }
  shell.runner.runBatch(std::move(commands), "Duplicate tracks");
}

void deleteSelection(Shell& shell) {
  const auto clips = selectedClips(shell);
  if (!clips.empty() && shell.state.focus() == UiState::Focus::Clips) {
    json commands = json::array();
    for (const auto& located : clips) commands.push_back({{"cmd", "clip.remove"}, {"params", {{"clip", located.clip->id}}}});
    shell.runner.runBatch(std::move(commands), "Delete clips");
  } else if (!shell.state.selectedTracks().empty() && shell.state.focus() == UiState::Focus::Tracks) {
    removeSelectedTracks(shell);
  }
}

void duplicateSelection(Shell& shell) {
  const auto clips = selectedClips(shell);
  if (clips.empty() || shell.state.focus() != UiState::Focus::Clips) {
    duplicateSelectedTracks(shell);
    return;
  }
  // The whole selection moves by its own span, so the copies sit right after it.
  double first = clips.front().clip->start;
  double last = clips.front().clip->end();
  for (const auto& located : clips) {
    first = std::min(first, located.clip->start);
    last = std::max(last, located.clip->end());
  }
  const std::string gesture = shell.runner.newGesture();
  std::set<std::string> created;
  for (const auto& located : clips) {
    const auto result = shell.runner.run(
        "clip.duplicate", json{{"clip", located.clip->id}, {"start", located.clip->start + (last - first)}, {"gesture", gesture}});
    if (!result) break;
    for (const auto& id : idsFrom(*result)) created.insert(id);
  }
  if (!created.empty()) shell.state.setSelectedClips(std::move(created));
}

void splitAtCursor(Shell& shell) {
  const double cursor = shell.monitor.positionBeats();
  const Project& project = shell.project();
  const bool useSelection = !shell.state.selectedClips().empty();
  json commands = json::array();
  for (const auto& track : project.tracks)
    for (const auto& clip : track.clips) {
      if (useSelection && !shell.state.isClipSelected(clip.id)) continue;
      if (cursor > clip.start + 1e-6 && cursor < clip.end() - 1e-6)
        commands.push_back({{"cmd", "clip.split"}, {"params", {{"clip", clip.id}, {"at", cursor}}}});
    }
  if (commands.empty()) {
    shell.runner.report("Nothing to split: no clip under the cursor", true);
    return;
  }
  shell.runner.runBatch(std::move(commands), "Split clips");
}

void copySelection(Shell& shell) {
  const auto clips = selectedClips(shell);
  if (clips.empty()) return;
  ClipClipboard& clipboard = shell.clipboard;
  clipboard.items.clear();
  int topRow = clips.front().trackIndex;
  double origin = clips.front().clip->start;
  for (const auto& located : clips) {
    topRow = std::min(topRow, located.trackIndex);
    origin = std::min(origin, located.clip->start);
  }
  clipboard.origin = origin;
  for (const auto& located : clips) clipboard.items.push_back({*located.clip, located.trackIndex - topRow});
  shell.runner.report("Copied " + juce::String(static_cast<int>(clips.size())) + " clip(s)");
}

void cutSelection(Shell& shell) {
  if (selectedClips(shell).empty()) return;
  copySelection(shell);
  shell.state.setFocus(UiState::Focus::Clips);
  deleteSelection(shell);
}

void paste(Shell& shell) {
  const ClipClipboard& clipboard = shell.clipboard;
  if (clipboard.empty()) return;
  const Project& project = shell.project();
  if (project.tracks.empty()) {
    shell.runner.report("Add a track to paste into", true);
    return;
  }
  const double cursor = shell.monitor.positionBeats();
  int baseRow = project.trackIndex(shell.state.primaryTrack(project));
  if (baseRow < 0) baseRow = 0;

  const std::string gesture = shell.runner.newGesture();
  std::set<std::string> created;
  for (const auto& item : clipboard.items) {
    const int row = std::min(baseRow + item.trackOffset, static_cast<int>(shell.project().tracks.size()) - 1);
    const std::string trackId = shell.project().tracks[static_cast<std::size_t>(row)].id;
    const double start = cursor + (item.clip.start - clipboard.origin);
    // While the original is still there and unchanged, duplicating it keeps everything
    // (bend, unknown keys); otherwise the copy is rebuilt from what the clipboard holds.
    const auto original = shell.project().findClip(item.clip.id);
    if (original && *original.clip == item.clip) {
      const auto result = shell.runner.run(
          "clip.duplicate", json{{"clip", item.clip.id}, {"start", start}, {"track", trackId}, {"gesture", gesture}});
      if (!result) break;
      for (const auto& id : idsFrom(*result)) created.insert(id);
    } else {
      const std::string id = recreateClip(shell, item.clip, trackId, start, gesture);
      if (id.empty()) break;
      created.insert(id);
    }
  }
  if (!created.empty()) shell.state.setSelectedClips(std::move(created));
}

void toggleMuteSelectedTracks(Shell& shell) {
  json commands = json::array();
  for (const auto& track : shell.project().tracks)
    if (shell.state.isTrackSelected(track.id))
      commands.push_back({{"cmd", "track.set"}, {"params", {{"id", track.id}, {"mute", !track.mute}}}});
  shell.runner.runBatch(std::move(commands), "Toggle mute");
}

void addMidiClipAt(Shell& shell, const std::string& trackId, double beat) {
  const Project& project = shell.project();
  const int bar = beatToBarPosition(project, std::max(0.0, beat)).bar;
  const double start = barToBeat(project, bar);
  const double length = barToBeat(project, bar + 1) - start;
  const auto result = shell.runner.run("clip.add", json{{"track", trackId}, {"type", "midi"}, {"start", start}, {"length", length}});
  if (!result) return;
  const auto ids = idsFrom(*result);
  if (!ids.empty()) shell.state.selectClip(ids.front());
}

void renameClip(Shell& shell, const std::string& clipId) {
  const auto ref = shell.project().findClip(clipId);
  if (!ref) return;
  auto* window = new juce::AlertWindow("Rename clip", {}, juce::MessageBoxIconType::NoIcon);
  window->addTextEditor("name", toJuce(ref.clip->name));
  window->addButton("OK", 1, juce::KeyPress(juce::KeyPress::returnKey));
  window->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
  Shell* s = &shell;
  window->enterModalState(true, juce::ModalCallbackFunction::create([s, clipId, window](int result) {
                            if (result != 1) return;
                            const std::string name = toStd(window->getTextEditorContents("name").trim());
                            s->runner.run("clip.set", json{{"clip", clipId}, {"name", name}});
                          }),
                          true);
}

}  // namespace maxdaw::ui::actions
