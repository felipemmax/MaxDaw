#include "core/session/Session.h"

#include <algorithm>
#include <cmath>
#include <system_error>

#include <juce_core/juce_core.h>

#include "core/Version.h"
#include "core/commands/CommandError.h"
#include "core/model/Comments.h"
#include "core/model/ProjectJson.h"
#include "core/model/Validation.h"
#include "core/util/Files.h"

namespace maxdaw {

namespace {

std::string stateFileFor(const PluginSlot& slot) {
  return std::string(Session::kPluginStateDir) + "/" + slot.id + ".bin";
}

bool isRelativeProjectPath(const std::string& path) {
  return !path.empty() && files::fromUtf8(path).is_relative();
}

// Best-effort copy used by "save as"; a missing source is not an error (the
// project simply references a file that is not there yet).
void copyIfPresent(const std::filesystem::path& from, const std::filesystem::path& to) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(from, ec)) return;
  std::filesystem::create_directories(to.parent_path(), ec);
  std::filesystem::copy_file(from, to, std::filesystem::copy_options::overwrite_existing, ec);
  if (ec) throw CommandError(errc::io, "Cannot copy " + files::toUtf8(from) + " to " + files::toUtf8(to) + ": " + ec.message());
}

// Undo/redo of an edit that moved a comment from clip `to.clip` to clip `from.clip`
// (a clip.split), when the comment was re-placed on `from.clip` since: take it back to
// `to.clip` at the same project time. `before` holds `from.clip`, `after` `to.clip`.
// Leaves the anchor alone when that time is not on `to.clip` (on redo: the comment now
// starts before the cut, where the split itself would have left it).
void moveBackToClip(const Project& before, const Project& after, CommentAnchor& anchor, const CommentAnchor& from,
                    const CommentAnchor& to) {
  const auto fromClip = before.findClip(from.clip);
  const auto toClip = after.findClip(to.clip);
  double shift = 0;
  if (fromClip && toClip)
    shift = fromClip.clip->start - toClip.clip->start;
  else if (from.start && to.start)
    shift = *to.start - *from.start;
  const auto shifted = [shift](double beat) { return std::round((beat + shift) * 1e6) / 1e6; };
  std::optional<double> start = anchor.start;
  std::optional<double> end = anchor.end;
  if (start) *start = shifted(*start);
  if (end) *end = shifted(*end);
  if (start && *start < -1e-9) return;
  if (start && toClip && *start > toClip.clip->length + 1e-9) return;
  anchor.clip = to.clip;
  anchor.track = to.track;
  anchor.start = start;
  anchor.end = end;
}

std::filesystem::path projectDirectoryOf(const std::filesystem::path& given) {
  std::error_code ec;
  if (given.filename() == kProjectFileName && !std::filesystem::is_directory(given, ec)) return given.parent_path();
  return given;
}

}  // namespace

Session::Session() = default;
Session::~Session() = default;

Project& Session::edit() {
  if (depth_ == 0)
    throw CommandError(errc::internal, "Session::edit() called outside a transaction",
                       "The command must be registered with mutates = true.");
  return project_;
}

// Puts `state` back without letting the id counter go backwards: an id handed out
// once must never name a different object later.
void Session::restore(const Project& state) {
  const long long keep = project_.nextId;
  project_ = state;
  project_.nextId = std::max(keep, project_.nextId);
}

void Session::trimUndoStack() {
  if (undoStack_.size() > undoLimit_)
    undoStack_.erase(undoStack_.begin(), undoStack_.begin() + static_cast<std::ptrdiff_t>(undoStack_.size() - undoLimit_));
}

void Session::transact(std::string_view label, const std::function<void(Project&)>& fn) {
  if (depth_ > 0) {
    // Nested: join the outer undo step.
    if (savepointsSuspended_ > 0) {
      // The caller guarantees that a failure here fails the outer transaction too,
      // whose snapshot then undoes everything; no copy per nested call.
      ++depth_;
      try {
        fn(project_);
        requireValidProject(project_);
      } catch (...) {
        --depth_;
        throw;
      }
      --depth_;
      return;
    }
    // Keep a savepoint so a failure undoes only this call's part.
    const Project savepoint = project_;
    ++depth_;
    try {
      fn(project_);
      requireValidProject(project_);
    } catch (...) {
      --depth_;
      restore(savepoint);
      throw;
    }
    --depth_;
    return;
  }

  auto before = std::make_shared<const Project>(project_);
  depth_ = 1;
  try {
    fn(project_);
    comments::sync(project_);
    requireValidProject(project_);
  } catch (...) {
    depth_ = 0;
    restore(*before);
    pendingCommentEvents_.clear();
    explicitAnchorEdits_.clear();
    throw;
  }
  depth_ = 0;
  std::vector<CommentEvent> events = std::move(pendingCommentEvents_);
  pendingCommentEvents_.clear();
  const std::set<std::string> explicitEdits = std::move(explicitAnchorEdits_);
  explicitAnchorEdits_.clear();

  // The id counter alone is not a change (a rolled-back nested call may have used ids).
  const long long counter = project_.nextId;
  project_.nextId = before->nextId;
  const bool unchanged = project_ == *before;
  project_.nextId = counter;
  if (unchanged) {
    publishPending(std::move(events));
    return;
  }

  const ChangeSet changes = diffProjects(*before, project_);
  // A batch of comment commands only: comments live outside the history.
  if (changes.comments && onlyCommentsDiffer(*before)) {
    notify(changes, *before);
    publishPending(std::move(events));
    return;
  }

  auto anchors = anchorChanges(*before, project_, explicitEdits);
  const bool merge = !mergeKey_.empty() && mergeKey_ == topMergeKey_ && !undoStack_.empty();
  if (merge) {
    // The step already returns to the state before the gesture; only anchors that
    // this part of the gesture moved for the first time need adding.
    auto& existing = undoStack_.back().anchors;
    for (auto& change : anchors) {
      const auto it = std::find_if(existing.begin(), existing.end(),
                                   [&](const AnchorChange& known) { return known.id == change.id; });
      if (it == existing.end())
        existing.push_back(std::move(change));
      else
        it->from = std::move(change.from);
    }
  } else {
    undoStack_.push_back(Step{std::string(label), before, revision_, mergeKey_, actor_, std::move(anchors)});
    trimUndoStack();
    topMergeKey_ = mergeKey_;
  }
  redoStack_.clear();
  revision_ = ++lastRevision_;
  notify(changes, *before);
  publishPending(std::move(events));
}

std::vector<Session::AnchorChange> Session::anchorChanges(const Project& before, const Project& after,
                                                          const std::set<std::string>& skip) {
  std::vector<AnchorChange> changes;
  for (const auto& comment : after.comments) {
    if (skip.count(comment.id) > 0) continue;
    const Comment* old = before.findComment(comment.id);
    if (old != nullptr && !(old->anchor == comment.anchor)) changes.push_back(AnchorChange{comment.id, comment.anchor, old->anchor});
  }
  return changes;
}

// True when `before` and the current project differ in nothing but the comments
// (and the id counter).
bool Session::onlyCommentsDiffer(const Project& before) {
  std::vector<Comment> current = std::move(project_.comments);
  const long long counter = project_.nextId;
  project_.comments = before.comments;
  project_.nextId = before.nextId;
  const bool same = project_ == before;
  project_.comments = std::move(current);
  project_.nextId = counter;
  return same;
}

void Session::publishPending(std::vector<CommentEvent> events) {
  for (auto& event : events) commentFeed_.publish(std::move(event));
}

bool Session::applyHistoryStep(std::vector<Step>& from, std::vector<Step>& to) {
  if (from.empty()) return false;
  Step step = std::move(from.back());
  from.pop_back();
  const auto current = std::make_shared<const Project>(project_);
  restore(*step.state);
  // Comments are not history: keep today's, moving back only what the step moved.
  project_.comments = current->comments;
  for (const auto& change : step.anchors) {
    Comment* comment = project_.findComment(change.id);
    if (comment == nullptr) continue;
    if (comment->anchor == change.from) {
      comment->anchor = change.to;
    } else if (!change.from.clip.empty() && change.from.clip != change.to.clip && comment->anchor.clip == change.from.clip) {
      // Edited since (comment edits are not history), but still on the clip the step
      // put it on: otherwise undoing a split would orphan it on the vanished part.
      moveBackToClip(*current, project_, comment->anchor, change.from, change.to);
    }
  }
  comments::sync(project_);
  std::vector<AnchorChange> reverse;
  for (auto& change : step.anchors) reverse.push_back(AnchorChange{change.id, std::move(change.to), std::move(change.from)});
  to.push_back(Step{std::move(step.label), current, revision_, std::move(step.mergeKey), std::move(step.by), std::move(reverse)});
  revision_ = step.revision;
  topMergeKey_.clear();
  notify(diffProjects(*current, project_), *current);
  return true;
}

bool Session::undo() {
  requireNoTransaction("undo");
  return applyHistoryStep(undoStack_, redoStack_);
}

bool Session::redo() {
  requireNoTransaction("redo");
  return applyHistoryStep(redoStack_, undoStack_);
}

std::vector<std::string> Session::undoLabels() const {
  std::vector<std::string> labels;
  for (auto it = undoStack_.rbegin(); it != undoStack_.rend(); ++it) labels.push_back(it->label);
  return labels;
}

std::vector<std::string> Session::redoLabels() const {
  std::vector<std::string> labels;
  for (auto it = redoStack_.rbegin(); it != redoStack_.rend(); ++it) labels.push_back(it->label);
  return labels;
}

std::vector<Session::HistoryEntry> Session::undoHistory() const {
  std::vector<HistoryEntry> entries;
  for (auto it = undoStack_.rbegin(); it != undoStack_.rend(); ++it) entries.push_back({it->label, it->by});
  return entries;
}

std::vector<Session::HistoryEntry> Session::redoHistory() const {
  std::vector<HistoryEntry> entries;
  for (auto it = redoStack_.rbegin(); it != redoStack_.rend(); ++it) entries.push_back({it->label, it->by});
  return entries;
}

void Session::editComments(const std::function<void(Project&)>& fn) {
  if (depth_ > 0) {
    // Inside a batch: part of its transaction, which syncs, validates and notifies.
    std::vector<Comment> savepoint = project_.comments;
    try {
      fn(project_);
    } catch (...) {
      project_.comments = std::move(savepoint);
      throw;
    }
    for (const auto& comment : project_.comments) {
      const auto old = std::find_if(savepoint.begin(), savepoint.end(), [&](const Comment& c) { return c.id == comment.id; });
      if (old == savepoint.end() || !(old->anchor == comment.anchor)) explicitAnchorEdits_.insert(comment.id);
    }
    return;
  }

  const Project before = project_;
  try {
    fn(project_);
    comments::sync(project_);
    requireValidProject(project_);
    if (!onlyCommentsDiffer(before))
      throw CommandError(errc::internal, "A comment edit changed more than the comments",
                         "This is a bug in MaxDaw; nothing was changed.");
  } catch (...) {
    restore(before);
    throw;
  }
  if (project_.comments == before.comments) return;
  ChangeSet changes;
  changes.comments = true;
  notify(changes, before);
}

void Session::publishCommentEvent(CommentEvent event) {
  if (depth_ > 0)
    pendingCommentEvents_.push_back(std::move(event));
  else
    commentFeed_.publish(std::move(event));
}

void Session::setUndoLimit(std::size_t limit) {
  undoLimit_ = std::max<std::size_t>(1, limit);
  trimUndoStack();
}

void Session::requireNoTransaction(const char* operation) const {
  if (depth_ > 0)
    throw CommandError(errc::state, std::string("Cannot ") + operation + " while an edit is in progress",
                       "Run this command on its own, not inside a batch.");
}

void Session::replaceProject(Project next, bool reset) {
  // Fresh labels count as the saved state, so a file with stale ones opens clean.
  comments::sync(next);
  const Project before = std::move(project_);
  project_ = std::move(next);
  undoStack_.clear();
  redoStack_.clear();
  topMergeKey_.clear();
  revision_ = savedRevision_ = ++lastRevision_;
  savedComments_ = project_.comments;
  ChangeSet changes = diffProjects(before, project_);
  changes.reset = reset;
  changes.structure = true;
  changes.tempo = true;
  changes.settings = true;
  changes.transport = true;
  // A comment.wait cursor now points into another project's comments.
  commentFeed_.projectReplaced();
  notify(changes, before);
}

void Session::newProject(Project initial, const std::filesystem::path& directory) {
  requireNoTransaction("create a project");
  requireValidProject(initial);
  if (!directory.empty()) {
    const std::filesystem::path target = std::filesystem::absolute(projectDirectoryOf(directory)).lexically_normal();
    files::createDirectories(target);
    files::writeTextAtomic(target / kProjectFileName, serializeProject(initial));
  }
  directory_.clear();
  replaceProject(std::move(initial), true);
  if (!directory.empty()) save(directory);
}

Project Session::readProjectFile() const {
  if (directory_.empty())
    throw CommandError(errc::state, "The project has no directory yet", "Save it first: project.save --dir <path>.");
  Project loaded = parseProject(files::readText(directory_ / kProjectFileName));
  requireValidProject(loaded);
  return loaded;
}

void Session::load(const std::filesystem::path& given) {
  requireNoTransaction("open a project");
  const std::filesystem::path directory = std::filesystem::absolute(projectDirectoryOf(given)).lexically_normal();
  const std::filesystem::path file = directory / kProjectFileName;
  std::error_code ec;
  if (!std::filesystem::is_regular_file(file, ec))
    throw CommandError(errc::notFound, "No project at " + files::toUtf8(directory),
                       "A project is a directory containing project.json. Create one with project.new --dir <path>.");

  Project loaded = parseProject(files::readText(file));
  requireValidProject(loaded);

  directory_ = directory;
  replaceProject(std::move(loaded), true);

  if (stateStore_ != nullptr) {
    project_.forEachSlot([&](const PluginSlot& slot) {
      if (const auto state = readPluginState(slot)) stateStore_->restoreState(slot, *state);
    });
  }
}

void Session::save(const std::filesystem::path& given) {
  requireNoTransaction("save");
  if (given.empty() && directory_.empty())
    throw CommandError(errc::state, "The project has never been saved, so it has no directory",
                       "Pass one: project.save --dir <path>.");

  const std::filesystem::path target =
      given.empty() ? directory_ : std::filesystem::absolute(projectDirectoryOf(given)).lexically_normal();
  const std::filesystem::path previous = directory_;
  const bool relocating = !previous.empty() && previous != target;

  files::createDirectories(target);
  files::createDirectories(target / kPluginStateDir);
  files::createDirectories(target / kAudioDir);
  files::createDirectories(target / kRendersDir);

  // Plugin state: fresh from the live instance when there is one, otherwise carry
  // the existing file along when the project moves.
  project_.forEachSlot([&](PluginSlot& slot) {
    std::optional<std::vector<std::uint8_t>> live;
    if (stateStore_ != nullptr) live = stateStore_->captureState(slot);
    if (live) {
      const std::string relative = stateFileFor(slot);
      files::writeBytesAtomic(target / files::fromUtf8(relative), *live);
      slot.state = relative;
    } else if (relocating && isRelativeProjectPath(slot.state)) {
      copyIfPresent(previous / files::fromUtf8(slot.state), target / files::fromUtf8(slot.state));
    }
  });

  if (relocating) {
    for (const auto& track : project_.tracks)
      for (const auto& clip : track.clips)
        if (clip.type == ClipType::Audio && isRelativeProjectPath(clip.file))
          copyIfPresent(previous / files::fromUtf8(clip.file), target / files::fromUtf8(clip.file));
  }

  files::writeTextAtomic(target / kProjectFileName, serializeProject(project_));
  directory_ = target;
  savedRevision_ = revision_;
  savedComments_ = project_.comments;
}

bool Session::reloadFromDisk() {
  Project loaded = readProjectFile();
  comments::sync(loaded);
  const long long counter = std::max(loaded.nextId, project_.nextId);
  loaded.nextId = project_.nextId;
  const bool changed = !(loaded == project_);
  const bool commentsChanged = loaded.comments != project_.comments;
  loaded.nextId = counter;
  const bool nested = depth_ > 0;
  transact("project.reload", [&](Project& project) { project = std::move(loaded); });
  // The model now is the file. Inside a batch the other commands may still edit it,
  // so there the project simply stays modified.
  if (!nested) {
    savedRevision_ = revision_;
    savedComments_ = project_.comments;
  }
  // Comments edited in the file come with no events: waiters re-read them instead.
  if (commentsChanged) commentFeed_.projectReplaced();
  return changed;
}

std::filesystem::path Session::resolvePath(std::string_view projectRelative) const {
  const std::filesystem::path path = files::fromUtf8(projectRelative);
  if (path.is_absolute()) return path;
  if (directory_.empty())
    throw CommandError(errc::state, "The project has no directory yet, so '" + std::string(projectRelative) + "' cannot be resolved",
                       "Save it first: project.save --dir <path>.");
  return (directory_ / path).lexically_normal();
}

std::optional<std::vector<std::uint8_t>> Session::readPluginState(const PluginSlot& slot) const {
  if (slot.state.empty()) return std::nullopt;
  if (directory_.empty() && files::fromUtf8(slot.state).is_relative()) return std::nullopt;
  try {
    return files::readBytes(resolvePath(slot.state));
  } catch (const CommandError&) {
    return std::nullopt;
  }
}

void Session::addListener(Listener* listener) {
  if (listener != nullptr && std::find(listeners_.begin(), listeners_.end(), listener) == listeners_.end())
    listeners_.push_back(listener);
}

void Session::removeListener(Listener* listener) {
  listeners_.erase(std::remove(listeners_.begin(), listeners_.end(), listener), listeners_.end());
}

void Session::notify(const ChangeSet& changes, const Project& before) {
  // Copy: a listener may remove itself (or another) while being notified.
  const std::vector<Listener*> snapshot = listeners_;
  for (Listener* listener : snapshot) {
    if (std::find(listeners_.begin(), listeners_.end(), listener) == listeners_.end()) continue;
    // The edit is committed: one failing listener must neither hide it from the
    // others nor make the command look as if it had not happened.
    try {
      listener->projectChanged(changes, before);
    } catch (const std::exception& e) {
      juce::Logger::writeToLog(juce::String("Session listener failed (ignored): ") + juce::String::fromUTF8(e.what()));
    } catch (...) {
      juce::Logger::writeToLog("Session listener failed with an unknown exception (ignored)");
    }
  }
}

void Session::callOnMainThread(const std::function<void()>& job) const {
  if (dispatcher_)
    dispatcher_(job);
  else
    job();
}

std::shared_ptr<const Project> Session::snapshotOnMainThread() const {
  std::shared_ptr<const Project> snapshot;
  callOnMainThread([&] { snapshot = std::make_shared<const Project>(project_); });
  return snapshot;
}

}  // namespace maxdaw
