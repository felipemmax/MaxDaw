#include <algorithm>
#include <cmath>

#include "ui/pianoroll/PianoRollEditor.h"
#include "ui/util/Shell.h"

// Everything that changes the project. The editor never touches the model: each
// gesture ends in ONE undo step made of commands run through the registry, the
// same ones an agent uses. Notes are addressed by index, and an agent may have
// edited the clip since the gesture started, so indices are looked up from the
// notes' values immediately before each command.

namespace maxdaw::pianoroll {

namespace {

// Shared by every piano roll of the process: copy in one clip, paste in another.
// Starts are relative to the earliest copied note.
std::vector<Note>& clipboard() {
  static std::vector<Note> notes;
  return notes;
}

json noteRows(const std::vector<Note>& notes) {
  json rows = json::array();
  for (const Note& note : notes) rows.push_back(json::array({note.start, note.length, note.pitch, note.velocity}));
  return rows;
}

juce::String describe(const char* command, const CommandError& error) {
  juce::String text = juce::String(command) + ": " + juce::String::fromUTF8(error.what());
  if (!error.hint.empty()) text += "  (" + juce::String::fromUTF8(error.hint.c_str()) + ")";
  return text;
}

}  // namespace

// --- running commands ----------------------------------------------------------------------

std::optional<json> Editor::call(const char* command, const json& params, bool reportErrors, bool quiet) {
  if (shell_ != nullptr && !quiet) {
    juce::String failure;
    auto result = shell_->runner.run(command, params, failure);
    if (!result && reportErrors) showError(juce::String(command) + ": " + failure);
    return result;
  }
  try {
    return context_.registry.run(context_.commands, command, params);
  } catch (const CommandError& error) {
    if (reportErrors) showError(describe(command, error));
  } catch (const std::exception& error) {
    if (reportErrors) showError(juce::String(command) + ": " + juce::String::fromUTF8(error.what()));
  }
  return std::nullopt;
}

// Several commands as one undo step, all or nothing.
bool Editor::runBatch(const json& commands) {
  if (shell_ != nullptr) {
    juce::String failure;
    if (shell_->runner.runBatch(commands, "Piano roll edit", failure)) return true;
    showError("batch: " + failure);
    return false;
  }
  try {
    context_.registry.runBatch(context_.commands, commands, true);
    return true;
  } catch (const CommandError& error) {
    showError(describe("batch", error));
  } catch (const std::exception& error) {
    showError("batch: " + juce::String::fromUTF8(error.what()));
  }
  return false;
}

std::optional<std::vector<int>> Editor::indicesFor(const std::vector<Note>& notes) {
  const ConstClipRef ref = clip();
  if (!ref) return std::nullopt;
  auto indices = resolveIndices(ref.clip->notes, notes);
  if (!indices) showError("The clip was changed in the meantime; nothing was edited");
  return indices;
}

void Editor::audition(int pitch, int velocity) {
  if (!audition_ || trackId_.empty()) return;
  // A track without an instrument has nothing to sound; that is not an error.
  const ConstClipRef ref = clip();
  if (!ref || !ref.track->instrument) return;
  const json params = {{"track", trackId_},
                       {"pitch", juce::jlimit(0, 127, pitch)},
                       {"velocity", juce::jlimit(1, 127, velocity)},
                       {"durationMs", 250}};
  // A host without audio cannot audition; say so once, not on every click.
  if (!run("midi.send", params, !auditionErrorShown_, /*quiet=*/true)) auditionErrorShown_ = true;
}

void Editor::seekTransport(double beat) {
  if (context_.registry.find("transport.seek") != nullptr) run("transport.seek", {{"beat", beat}}, false, /*quiet=*/true);
}

// Through the command, like every other edit, so the window's command log shows it.
void Editor::undoRedo(bool redo) { run(redo ? "project.redo" : "project.undo", json::object()); }

// --- building blocks -------------------------------------------------------------------------

std::optional<std::vector<Note>> Editor::moveNotes(const std::vector<Note>& notes, double dBeats, int dPitch) {
  // A copy first: `notes` may be the selection, which the command's change
  // notification prunes to the notes that still exist (not these, once moved).
  std::vector<Note> moved = notes;
  const auto indices = indicesFor(moved);
  if (!indices || indices->empty()) return std::nullopt;
  json params = {{"clip", clipId_}, {"indices", *indices}};
  if (dBeats != 0) params["dBeats"] = dBeats;
  if (dPitch != 0) params["dPitch"] = dPitch;
  const std::optional<json> result = call("note.move", params);
  if (!result) return std::nullopt;
  const double appliedBeats = result->value("dBeats", dBeats);
  const int appliedPitch = result->value("dPitch", dPitch);
  // The same arithmetic as the command, so the notes compare equal to the clip's.
  for (Note& note : moved) {
    note.start = std::max(0.0, note.start + appliedBeats);
    note.pitch += appliedPitch;
  }
  return moved;
}

bool Editor::addNotes(const std::vector<Note>& notes) {
  if (notes.empty()) return false;
  return run("note.add", {{"clip", clipId_}, {"notes", noteRows(notes)}});
}

// Changes `before` into `after` (same order, same count) and appends `added`, as one
// undo step. For edits where the notes of a gesture do not all change by the same
// amount (a velocity ramp, a split), which no single note command expresses.
// note.set never reorders the clip and note.add appends, so the indices looked up
// here stay right for the whole batch.
bool Editor::setNotes(const std::vector<Note>& before, const std::vector<Note>& after, const std::vector<Note>& added) {
  const auto indices = indicesFor(before);
  if (!indices || after.size() != before.size()) return false;
  json commands = json::array();
  for (std::size_t i = 0; i < before.size(); ++i) {
    json params = {{"clip", clipId_}, {"index", (*indices)[i]}};
    if (after[i].start != before[i].start) params["start"] = after[i].start;
    if (after[i].length != before[i].length) params["dur"] = after[i].length;
    if (after[i].pitch != before[i].pitch) params["pitch"] = after[i].pitch;
    if (after[i].velocity != before[i].velocity) params["vel"] = after[i].velocity;
    if (params.size() > 2) commands.push_back({{"cmd", "note.set"}, {"params", std::move(params)}});
  }
  if (!added.empty())
    commands.push_back({{"cmd", "note.add"}, {"params", {{"clip", clipId_}, {"notes", noteRows(added)}}}});
  if (commands.empty()) return false;
  if (commands.size() == 1) return run(commands[0]["cmd"].get<std::string>().c_str(), commands[0]["params"]);
  return runBatch(commands);
}

// Runs a clip.* command that takes 'indices' on the selection. Those commands keep
// the order of the notes, so the selection afterwards is whatever sits at the same
// indices.
bool Editor::runOnSelection(const char* command, json params) {
  const auto indices = indicesFor(selection_);
  if (!indices || indices->empty()) return false;
  params["clip"] = clipId_;
  params["indices"] = *indices;
  if (!run(command, params)) return false;
  const ConstClipRef ref = clip();
  if (!ref) return true;
  std::vector<Note> selectionAfter;
  for (const int index : *indices)
    if (static_cast<std::size_t>(index) < ref.clip->notes.size())
      selectionAfter.push_back(ref.clip->notes[static_cast<std::size_t>(index)]);
  setSelection(std::move(selectionAfter));
  return true;
}

// True when multiples of `step` counted from the clip start are the grid lines on
// screen. They differ when the clip starts off the grid or a bar is cut short by a
// time-signature change (the grid restarts at every bar line).
bool Editor::gridFollowsClip(double step) const {
  const ConstClipRef ref = clip();
  if (!ref || !(step > 0)) return false;
  const double to = std::max(ref.clip->end(), ref.clip->start + index_.endBeat());
  for (const BarInfo& bar : barsInRange(context_.session.project(), ref.clip->start, to)) {
    const double steps = (bar.start - ref.clip->start) / step;
    if (std::abs(steps - std::round(steps)) > 1e-6) return false;
  }
  return true;
}

// --- gestures --------------------------------------------------------------------------------

void Editor::commitMove(const Gesture& gesture) {
  if (gesture.dBeats == 0 && gesture.dPitch == 0) return;
  if (gesture.copy) {
    std::vector<Note> copies = gesture.originals;
    for (Note& note : copies) {
      note.start += gesture.dBeats;
      note.pitch += gesture.dPitch;
    }
    if (addNotes(copies)) setSelection(std::move(copies));
    return;
  }
  if (auto moved = moveNotes(gesture.originals, gesture.dBeats, gesture.dPitch)) setSelection(std::move(*moved));
}

void Editor::commitResize(const Gesture& gesture) {
  const bool left = gesture.mode == Mode::ResizeLeft;
  const double delta = left ? gesture.dBeats : gesture.dLength;
  if (delta == 0) return;
  const auto indices = indicesFor(gesture.originals);
  if (!indices) return;
  std::vector<Note> resized = gesture.originals;
  if (!left) {
    for (Note& note : resized) note.length += delta;
    if (run("note.resize", {{"clip", clipId_}, {"indices", *indices}, {"dDur", delta}})) setSelection(std::move(resized));
    return;
  }
  // The left edge: the notes start later and get shorter by the same amount. note.move
  // keeps the order of the notes, so the indices are still right for the resize.
  const json commands = json::array({
      {{"cmd", "note.move"}, {"params", {{"clip", clipId_}, {"indices", *indices}, {"dBeats", delta}}}},
      {{"cmd", "note.resize"}, {"params", {{"clip", clipId_}, {"indices", *indices}, {"dDur", -delta}}}},
  });
  for (Note& note : resized) {
    note.start = std::max(0.0, note.start + delta);
    note.length -= delta;
  }
  if (runBatch(commands)) setSelection(std::move(resized));
}

void Editor::commitDraw(const Gesture& gesture) {
  if (!addNotes({gesture.anchor})) return;
  lastDrawnLength_ = gesture.anchor.length;
  setSelection({gesture.anchor});
}

void Editor::commitErase(const Gesture& gesture) {
  if (gesture.originals.empty()) return;
  const auto indices = indicesFor(gesture.originals);
  if (!indices) return;
  run("note.remove", {{"clip", clipId_}, {"indices", *indices}});
}

void Editor::commitVelocities(const Gesture& gesture) {
  const ConstClipRef ref = clip();
  if (!ref || gesture.velocities.size() != gesture.originals.size()) return;
  std::vector<Note> before, after;
  for (std::size_t i = 0; i < gesture.originals.size(); ++i) {
    if (gesture.originals[i].velocity == gesture.velocities[i]) continue;
    before.push_back(gesture.originals[i]);
    after.push_back(gesture.originals[i]);
    after.back().velocity = gesture.velocities[i];
  }
  if (before.empty()) return;

  // The selection follows the notes it held, with their new velocities.
  std::vector<Note> selectionAfter;
  if (const auto changed = resolveIndices(ref.clip->notes, before)) {
    std::vector<int> newVelocity(ref.clip->notes.size(), 0);
    for (std::size_t i = 0; i < changed->size(); ++i)
      newVelocity[static_cast<std::size_t>((*changed)[i])] = after[i].velocity;
    for (std::size_t i = 0; i < ref.clip->notes.size(); ++i) {
      if (!isSelected(static_cast<int>(i))) continue;
      selectionAfter.push_back(ref.clip->notes[i]);
      if (newVelocity[i] != 0) selectionAfter.back().velocity = newVelocity[i];
    }
  }

  const bool done = setNotes(before, after);
  if (done) setSelection(std::move(selectionAfter));
}

void Editor::commitClipLength(const Gesture& gesture) {
  const ConstClipRef ref = clip();
  if (!ref || !gesture.moved || std::abs(gesture.clipLength - ref.clip->length) < 1e-9) return;
  run("clip.set", {{"clip", clipId_}, {"length", gesture.clipLength}});
}

// The lane's events between the first and last touched grid slot are replaced by
// what was drawn (or by nothing, for an erase); everything else is kept.
void Editor::commitController(const Gesture& gesture) {
  const ConstClipRef ref = clip();
  if (!ref) return;
  double from = gesture.rangeFrom, to = gesture.rangeTo;
  std::vector<ControllerPoint> drawn;
  if (gesture.mode == Mode::ControllerDraw) {
    if (gesture.drawn.empty()) return;
    from = static_cast<double>(gesture.drawn.begin()->first) * gesture.slotBeats;
    to = static_cast<double>(gesture.drawn.rbegin()->first + 1) * gesture.slotBeats;
    for (const auto& [slot, value] : gesture.drawn) {
      // A run of equal values needs one event, not one per slot.
      if (!drawn.empty() && drawn.back().value == value) continue;
      drawn.push_back({static_cast<double>(slot) * gesture.slotBeats, value});
    }
  } else if (!(to > from)) {
    return;
  }

  std::vector<ControllerPoint> points;
  for (const ControllerPoint& point : lanePoints(*ref.clip))
    if (point.beat < from - 1e-9 || point.beat >= to - 1e-9) points.push_back(point);
  points.insert(points.end(), drawn.begin(), drawn.end());
  std::stable_sort(points.begin(), points.end(),
                   [](const ControllerPoint& a, const ControllerPoint& b) { return a.beat < b.beat; });

  json events = json::array();
  if (lane_ == LaneKind::PitchBend) {
    for (const ControllerPoint& point : points) events.push_back(json::array({point.beat, point.value}));
    run("clip.bend", {{"clip", clipId_}, {"events", events}, {"mode", "replace"}});
    return;
  }
  // 'controller' limits the replace to this lane's controller; the others stay.
  const int controller = laneController();
  for (const ControllerPoint& point : points) events.push_back(json::array({point.beat, controller, point.value}));
  run("clip.cc", {{"clip", clipId_}, {"events", events}, {"mode", "replace"}, {"controller", controller}});
}

// --- keyboard and toolbar edits ----------------------------------------------------------------

void Editor::selectAll() {
  if (const ConstClipRef ref = clip()) setSelection(ref.clip->notes);
}

void Editor::deleteSelection() {
  if (selection_.empty()) return;
  Gesture erase;
  erase.originals = selection_;
  commitErase(erase);
}

void Editor::nudge(double dBeats, int dPitch) {
  if (selection_.empty()) return;
  double earliest = 1e12;
  int lowest = 127, highest = 0;
  for (const Note& note : selection_) {
    earliest = std::min(earliest, note.start);
    lowest = std::min(lowest, note.pitch);
    highest = std::max(highest, note.pitch);
  }
  dBeats = std::max(dBeats, -earliest);
  dPitch = juce::jlimit(-lowest, 127 - highest, dPitch);
  if (dBeats == 0 && dPitch == 0) return;
  auto moved = moveNotes(selection_, dBeats, dPitch);
  if (!moved) return;
  if (dPitch != 0 && moved->size() == 1) audition(moved->front().pitch, moved->front().velocity);
  setSelection(std::move(*moved));
}

void Editor::copySelection(bool cut) {
  if (selection_.empty()) return;
  std::vector<Note> copied = selection_;
  double earliest = 1e12;
  for (const Note& note : copied) earliest = std::min(earliest, note.start);
  for (Note& note : copied) note.start -= earliest;
  clipboard() = std::move(copied);
  if (cut) deleteSelection();
  showStatus(juce::String(clipboard().size()) + (cut ? " notes cut" : " notes copied"));
}

void Editor::paste() {
  const ConstClipRef ref = clip();
  if (!ref || clipboard().empty()) return;
  const double at = std::max(0.0, editCursor_ - ref.clip->start);
  const double clipStart = ref.clip->start;
  std::vector<Note> pasted = clipboard();
  double end = 0;
  for (Note& note : pasted) {
    note.start += at;
    end = std::max(end, note.start + note.length);
  }
  if (!addNotes(pasted)) return;
  setSelection(std::move(pasted));
  // The cursor moves past what was pasted, so pasting again continues the phrase.
  editCursor_ = clipStart + end;
  repaintContent();
}

void Editor::duplicateSelection() {
  if (selection_.empty()) return;
  double earliest = 1e12, latest = 0;
  for (const Note& note : selection_) {
    earliest = std::min(earliest, note.start);
    latest = std::max(latest, note.start + note.length);
  }
  double span = latest - earliest;
  if (grid_.snap) span = std::max(1.0, std::ceil(span / gridStep() - 1e-6)) * gridStep();
  std::vector<Note> copies = selection_;
  for (Note& note : copies) note.start += span;
  if (addNotes(copies)) setSelection(std::move(copies));
}

void Editor::splitAtCursor() {
  const ConstClipRef ref = clip();
  if (!ref) return;
  const double at = editCursor_ - ref.clip->start;
  const bool hadSelection = !selection_.empty();
  const std::vector<Note>& candidates = hadSelection ? selection_ : ref.clip->notes;
  std::vector<Note> before, after, pieces;
  for (const Note& note : candidates) {
    if (note.start >= at - 1e-6 || note.start + note.length <= at + 1e-6) continue;
    before.push_back(note);
    Note left = note, right = note;
    left.length = at - note.start;
    right.start = at;
    right.length = note.start + note.length - at;
    after.push_back(left);
    pieces.push_back(right);
  }
  if (before.empty()) {
    showStatus("No note crosses the edit cursor");
    return;
  }
  std::vector<Note> selectionAfter;
  if (hadSelection) {
    for (const Note& note : selection_) {
      if (note.start >= at - 1e-6 || note.start + note.length <= at + 1e-6) selectionAfter.push_back(note);
    }
    selectionAfter.insert(selectionAfter.end(), after.begin(), after.end());
    selectionAfter.insert(selectionAfter.end(), pieces.begin(), pieces.end());
  }
  if (setNotes(before, after, pieces)) setSelection(std::move(selectionAfter));
}

void Editor::quantize() {
  const ConstClipRef ref = clip();
  if (!ref) return;
  const double strength = juce::jlimit(0, 100, strengthField_.getText().getIntValue()) / 100.0;
  const double step = gridStep();
  if (gridFollowsClip(step)) {
    const json params = {{"clip", clipId_}, {"grid", step}, {"strength", strength}};
    if (selection_.empty())
      run("clip.quantize", params);
    else
      runOnSelection("clip.quantize", params);
    return;
  }
  // clip.quantize counts its grid from the clip start. Here that is not the grid on
  // screen, so the notes are moved to the lines the user sees instead.
  const Project& project = context_.session.project();
  const std::vector<Note>& targets = selection_.empty() ? ref.clip->notes : selection_;
  std::vector<Note> before, after, selectionAfter;
  for (const Note& note : targets) {
    const Note moved = quantized(project, ref.clip->start, note, step, strength);
    if (!selection_.empty()) selectionAfter.push_back(moved);
    if (keyOf(moved) == keyOf(note)) continue;
    before.push_back(note);
    after.push_back(moved);
  }
  if (before.empty()) return;
  if (setNotes(before, after)) setSelection(std::move(selectionAfter));
}

void Editor::transpose(int semitones) {
  if (!hasClip()) return;
  if (selection_.empty())
    run("clip.transpose", {{"clip", clipId_}, {"semitones", semitones}});
  else
    nudge(0, semitones);
}

void Editor::humanize() {
  if (!hasClip()) return;
  const json params = {{"clip", clipId_},
                       {"timing", 0.02},
                       {"velocity", 8},
                       {"seed", juce::Random::getSystemRandom().nextInt(1000000)}};
  if (selection_.empty())
    run("clip.humanize", params);
  else
    runOnSelection("clip.humanize", params);
}

// The field shows the velocity of the first selected note: only typing in it sets the
// selection, so clicking through it does not flatten velocities that differ.
void Editor::applyVelocityField() {
  if (!velocityEdited_) return;
  velocityEdited_ = false;
  const int value = juce::jlimit(1, 127, velocityField_.getText().getIntValue());
  velocityField_.setText(juce::String(value), false);
  defaultVelocity_ = value;
  if (!selection_.empty()) runOnSelection("clip.velocity", {{"set", value}});
}

}  // namespace maxdaw::pianoroll
