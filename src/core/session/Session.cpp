#include "core/session/Session.h"

#include <algorithm>
#include <cmath>
#include <system_error>
#include <utility>

#include <juce_core/juce_core.h>

#include "core/Version.h"
#include "core/commands/CommandError.h"
#include "core/model/Comments.h"
#include "core/model/ProjectJson.h"
#include "core/model/Validation.h"
#include "core/session/ProjectFolder.h"
#include "core/util/Drives.h"
#include "core/util/Files.h"
#include "core/util/Git.h"
#include "core/util/Text.h"
#include "core/util/VerifiedMove.h"

namespace maxdaw {

namespace {

std::string stateFileFor(const PluginSlot& slot) {
  return std::string(Session::kPluginStateDir) + "/" + slot.id + ".bin";
}

// Best-effort copy used by "save as"; a missing source is not an error (the
// project simply references a file that is not there yet).
bool copyIfPresent(const std::filesystem::path& from, const std::filesystem::path& to) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(from, ec)) return false;
  std::filesystem::remove(to, ec);
  files::copyFile(from, to);
  return true;
}

// The same for audio. The directory may have held another project, whose recording of
// that name exists nowhere else: it gets another name instead of being replaced.
void copyAudio(const std::filesystem::path& from, const std::filesystem::path& to) {
  std::error_code ec;
  if (std::filesystem::exists(to, ec)) {
    if (files::sameContent(from, to)) return;
    std::filesystem::rename(to, files::unusedPath(to), ec);
    if (ec)
      throw CommandError(errc::io, "Cannot save the audio as " + files::toUtf8(to) + ": another file has that name and is in use",
                         "Save to another directory, or close the program that uses the file.");
  }
  files::copyFile(from, to);
}

// The same project, whatever its line ends and layout: git and editors change those.
bool sameJson(const std::string& a, const std::string& b) {
  if (a == b) return true;
  const json first = json::parse(a, nullptr, /*allow_exceptions=*/false, /*ignore_comments=*/true);
  const json second = json::parse(b, nullptr, /*allow_exceptions=*/false, /*ignore_comments=*/true);
  return !first.is_discarded() && !second.is_discarded() && first == second;
}

std::size_t hashOf(const std::vector<std::uint8_t>& bytes) {
  return std::hash<std::string_view>()(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
}

// The state of a built-in device is JSON; the sampler's holds the full path of its "file"
// or "folder". Discarded when it is not. The sampler itself does not know kOwnName, see
// Session::samplerFiles.
constexpr const char* kOwnName = "own";

bool isBuiltIn(const PluginSlot& slot) { return slot.plugin.rfind("builtin:", 0) == 0; }

json deviceState(const std::optional<std::vector<std::uint8_t>>& state) {
  if (!state) return json(json::value_t::discarded);
  json content = json::parse(state->begin(), state->end(), nullptr, /*allow_exceptions=*/false);
  return content.is_object() ? content : json(json::value_t::discarded);
}

std::string pathIn(const json& state, const char* key) {
  if (state.is_discarded()) return {};
  const auto it = state.find(key);
  return it != state.end() && it->is_string() ? it->get<std::string>() : std::string();
}

// The one of "file" and "folder" that a sampler has.
std::string sampleIn(const json& state) {
  std::string file = pathIn(state, "file");
  return !file.empty() ? file : pathIn(state, "folder");
}

// audio, renders or history.
bool isMediaFolderName(const std::filesystem::path& component) {
  const std::string name = text::toLower(files::toUtf8(component));
  return name == Session::kAudioDir || name == Session::kRendersDir || name == Session::kHistoryDir;
}

// "audio/kits/kick.wav" for a path into a folder that `isOfSong` knows: every part that begins
// with audio/, renders/ or history/ in such a folder, the longest first.
std::vector<std::filesystem::path> partsBelowMedia(const std::filesystem::path& path,
                                                   const std::function<bool(const std::filesystem::path&)>& isOfSong) {
  std::vector<std::filesystem::path> parts;
  const std::filesystem::path below = path.relative_path();
  std::filesystem::path folder = path.root_path();
  for (auto it = below.begin(); it != below.end(); folder /= *it, ++it) {
    if (!isMediaFolderName(*it) || !isOfSong(folder)) continue;
    std::filesystem::path part;
    for (auto rest = it; rest != below.end(); ++rest) part /= *rest;
    parts.push_back(std::move(part));
  }
  return parts;
}

bool isThere(const char* key, const std::filesystem::path& path) {
  std::error_code ec;
  return key == std::string_view("folder") ? std::filesystem::is_directory(path, ec) : std::filesystem::is_regular_file(path, ec);
}

bool sameFile(const std::filesystem::path& a, const std::filesystem::path& b) {
  std::error_code ec;
  return a.lexically_normal() == b.lexically_normal() || (std::filesystem::equivalent(a, b, ec) && !ec);
}

// Whether `folder` is one of `places`, also when it is written in another way.
bool isOneOf(const std::filesystem::path& folder, const std::vector<std::filesystem::path>& places) {
  const std::string key = files::nameKey(folder);
  return std::any_of(places.begin(), places.end(), [&](const auto& place) { return files::nameKey(place) == key; }) ||
         std::any_of(places.begin(), places.end(), [&](const auto& place) { return sameFile(place, folder); });
}

std::vector<std::uint8_t> bytesOf(const json& state) {
  const std::string text = state.dump();
  return {text.begin(), text.end()};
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

}  // namespace

std::filesystem::path Session::projectFolder(const std::filesystem::path& given) {
  std::error_code ec;
  std::filesystem::path folder = given;
  if (given.filename() == kProjectFileName && !std::filesystem::is_directory(given, ec)) folder = given.parent_path();
  folder = std::filesystem::absolute(folder).lexically_normal();
  if (!folder.has_filename() && folder.has_relative_path()) folder = folder.parent_path();  // "songs/Song/"
  return folder;
}

Session::Session() = default;
Session::~Session() = default;

Project& Session::edit() {
  if (depth_ == 0)
    throw CommandError(errc::internal, "Session::edit() called outside a transaction",
                       "The command must be registered with mutates = true.");
  return project_;
}

// Puts `state` back without letting the id counter go backwards: an id handed out
// once must never name a different object later. The media folder stays too: it says
// where files are now, whatever the project looked like when the step was made.
void Session::restore(const Project& state) {
  const long long keep = project_.nextId;
  std::string mediaId = std::move(project_.media);
  project_ = state;
  project_.nextId = std::max(keep, project_.nextId);
  project_.media = std::move(mediaId);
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
    reloadedText_.reset();
    throw;
  }
  depth_ = 0;
  // Last, when the listeners have the plugins of the reloaded project.
  const juce::ScopeGuard reloaded{[this] {
    if (reloadedText_) takeOverReloaded(*std::exchange(reloadedText_, std::nullopt));
  }};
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

void Session::nameProject(const std::string& name) {
  requireNoTransaction("name the project");
  if (name == project_.name) return;
  const Project before = project_;
  project_.name = name;
  // Steps that stand for another name, because one of them changed it, keep theirs.
  for (auto* stack : {&undoStack_, &redoStack_})
    for (auto& step : *stack) {
      if (step.state->name != before.name) continue;
      Project renamed = *step.state;
      renamed.name = name;
      step.state = std::make_shared<const Project>(std::move(renamed));
    }
  // What was saved has the old name: no step leads back to it.
  savedRevision_ = ++lastRevision_;
  notify(diffProjects(before, project_), before);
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
  // Whose the media folder is, and which root is set, may have changed since a project was
  // last opened here, even when it was this one.
  mediaRootAskedAt_.reset();
  homeKey_ = {};
  home_ = {};
  const Project before = std::move(project_);
  project_ = std::move(next);
  undoStack_.clear();
  redoStack_.clear();
  topMergeKey_.clear();
  revision_ = savedRevision_ = ++lastRevision_;
  ++projectNumber_;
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
  const std::filesystem::path target = directory.empty() ? directory : projectFolder(directory);
  if (!target.empty()) tellListeners([&](Listener& listener) { listener.projectWillLoad(target); });
  try {
    if (!target.empty()) {
      // A folder that cannot be written fails while the open project is still there.
      files::createDirectories(target);
      files::writeTextAtomic(target / kProjectFileName, serializeProject(initial), files::Flush::ToDisk);
    }
    directory_.clear();
    emptiedMedia_.clear();
    replaceProject(std::move(initial), true);
    if (!target.empty()) save(target, {.overwrite = true});
  } catch (...) {
    if (!target.empty()) tellListeners([&](Listener& listener) { listener.projectLoadFailed(target); });
    throw;
  }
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
  const std::filesystem::path directory = projectFolder(given);
  const std::filesystem::path file = directory / kProjectFileName;
  std::error_code ec;
  if (!std::filesystem::is_regular_file(file, ec))
    throw CommandError(errc::notFound, "No project at " + files::toUtf8(directory),
                       "A project is a directory containing project.json. Create one with project.new --dir <path>.");

  tellListeners([&](Listener& listener) { listener.projectWillLoad(directory); });
  std::string text;
  Project loaded;
  try {
    text = files::readText(file);
    loaded = parseProject(text);
    requireValidProject(loaded);
  } catch (...) {
    tellListeners([&](Listener& listener) { listener.projectLoadFailed(directory); });
    throw;
  }

  directory_ = directory;
  emptiedMedia_.clear();
  replaceProject(std::move(loaded), true);
  mediaHome();
  rememberDisk(std::move(text));

  if (stateStore_ != nullptr) {
    project_.forEachSlot([&](const PluginSlot& slot) {
      if (const auto state = readPluginState(slot)) stateStore_->restoreState(slot, *state);
    });
    findSamples();
  }
}

Session::SaveReport Session::save(const std::filesystem::path& given, const SaveOptions& options) {
  requireNoTransaction("save");
  if (given.empty() && directory_.empty())
    throw CommandError(errc::state, "The project has never been saved, so it has no directory",
                       "Pass one: project.save --dir <path>.");

  std::error_code ec;
  const std::filesystem::path previous = directory_;
  // A copy still finds what is not copied yet: what its samplers play, and audio that only
  // undo brings back.
  std::vector<std::string> reads;
  std::filesystem::path target = given.empty() ? previous : projectFolder(given);
  // Its own folder written in another way (other case, a link) is no copy.
  if (!previous.empty() && std::filesystem::equivalent(previous, target, ec) && !ec) target = previous;
  const bool elsewhere = target != previous;
  const bool copying = elsewhere && !previous.empty();
  if (!options.overwrite) {
    if (!elsewhere)
      requireDiskUnchanged();
    else if (std::filesystem::exists(target / kProjectFileName, ec))
      throw CommandError(errc::state, "There is another project in " + files::toUtf8(target),
                         "Choose another directory, or pass overwrite=true (--overwrite) to replace that project.");
  }

  // What a copy needs, looked for before anything is written.
  SaveReport report;
  std::vector<std::pair<std::string, std::filesystem::path>> audio;
  const std::filesystem::path root = mediaRoot();
  const bool rootThere = root.empty() || std::filesystem::is_directory(root, ec);
  if (copying) {
    if (mediaRootSource_) {
      const media::Home from = mediaHome();
      if (!from.id.empty()) reads.push_back(from.id);
      reads.push_back(files::toUtf8(previous));
      reads.insert(reads.end(), from.reads.begin(), from.reads.end());
    }
    for (const auto& file : audioFiles()) {
      if (files::fromUtf8(file).is_absolute()) continue;
      const std::filesystem::path from = resolvePath(file);
      if (std::filesystem::is_regular_file(from, ec))
        audio.emplace_back(file, from);
      else
        report.missing.push_back(file);
    }
    std::filesystem::path away = rootThere || (audio.empty() && report.missing.empty()) ? std::filesystem::path() : root;
    if (!report.missing.empty() && !mediaHome().id.empty())
      for (const auto& former : media::formerRoots())
        if (away.empty() && !std::filesystem::is_directory(former, ec)) away = former;
    if (!away.empty() && !options.allowMissing) {
      std::vector<std::string> names = report.missing;
      if (names.size() > 3) names = {names[0], names[1], std::to_string(names.size() - 2) + " more"};
      throw CommandError(errc::io,
                         (names.empty() ? std::string("The audio of the copy cannot be stored")
                                        : "The copy would come out without " + text::join(names, ", ")) +
                             ": the media folder " + files::toUtf8(away) + " is not there; is its drive connected?",
                         "Connect the drive and save again, or pass allowMissing=true (--allowMissing) to save the copy as it is.");
    }
  }

  // Where the audio is after this save. A project in a new place gets a media folder of its
  // own; without its drive, what there is of the audio stays in the project folder.
  std::string mediaId = elsewhere ? std::string() : project_.media;
  // With or without a media root: every version then carries the same id, and two computers
  // that choose a media folder later do not each invent one.
  if (mediaId.empty() && mediaRootSource_) {
    if (!elsewhere) mediaId = mediaHome().song;
    if (!elsewhere && mediaId.empty()) mediaId = media::idFromGit(target);
    if (mediaId.empty()) mediaId = media::newId(target, root);
  }
  const std::filesystem::path mediaFolder =
      !elsewhere ? mediaDirectory() : root.empty() || !rootThere ? target : root / files::fromUtf8(mediaId);

  files::createDirectories(target);
  files::createDirectories(target / kPluginStateDir);
  // A media folder is created by what writes into it: saving works without its drive.
  if (mediaFolder == target && root.empty()) {
    files::createDirectories(target / kAudioDir);
    files::createDirectories(target / kRendersDir);
  }

  // Plugin state: fresh from the live instance when there is one, otherwise carry
  // the existing file along when the project moves. Where it goes is never taken from the
  // project, which may come from anybody.
  project_.forEachSlot([&](PluginSlot& slot) {
    const std::string relative = stateFileFor(slot);
    std::optional<std::vector<std::uint8_t>> live;
    if (stateStore_ != nullptr) live = stateStore_->captureState(slot);
    if (live) {
      live = stateToSave(slot, std::move(*live));
      files::writeBytesAtomic(target / files::fromUtf8(relative), *live, files::Flush::ToDisk);
      slot.state = relative;
      // Now, not at the end: when this save fails further on, the next one finds its own file.
      if (!elsewhere) diskStates_[slot.id] = hashOf(*live);
    } else if (copying && files::staysInside(slot.state) &&
               copyIfPresent(previous / files::fromUtf8(slot.state), target / files::fromUtf8(relative))) {
      slot.state = relative;
    }
  });

  for (const auto& [file, from] : audio)
    if (files::staysInside(file)) copyAudio(from, mediaFolder / files::fromUtf8(file));

  std::string previousId = std::exchange(project_.media, std::move(mediaId));
  std::string text = serializeProject(project_);
  try {
    files::writeTextAtomic(target / kProjectFileName, text, files::Flush::ToDisk);
  } catch (...) {
    project_.media = std::move(previousId);
    throw;
  }
  report.problems = prepareProjectFolder(target).problems;
  if (elsewhere) {
    emptiedMedia_.clear();
    media::startHome(target, project_.media, reads);
  }
  directory_ = target;
  savedRevision_ = revision_;
  savedComments_ = project_.comments;
  rememberDisk(std::move(text));
  mediaHome();
  if (!elsewhere || copying) {
    adoptBorrowedAudio();
    rewriteSamplerStates(copying);
  }
  return report;
}

void Session::rememberDisk(std::string projectText) {
  diskText_ = std::move(projectText);
  diskStates_.clear();
  project_.forEachSlot([&](const PluginSlot& slot) {
    try {
      if (const auto state = readPluginState(slot)) diskStates_[slot.id] = hashOf(*state);
    } catch (const CommandError&) {
      // Held by another program at this moment: nothing to compare with later.
    }
  });
}

void Session::requireDiskUnchanged() const {
  const std::filesystem::path file = directory_ / kProjectFileName;
  std::error_code ec;
  std::string changed;
  if (std::filesystem::is_regular_file(file, ec) && !sameJson(files::readText(file), diskText_)) changed = kProjectFileName;
  // The sound of a plugin can come from another computer without a change to project.json.
  if (changed.empty())
    project_.forEachSlot([&](const PluginSlot& slot) {
      const auto known = diskStates_.find(slot.id);
      if (!changed.empty() || known == diskStates_.end()) return;
      if (const auto state = readPluginState(slot); state && hashOf(*state) != known->second) changed = slot.state;
    });
  if (changed.empty()) return;
  throw CommandError(errc::state,
                     changed + " in " + files::toUtf8(directory_) +
                         " was changed by something else (Git, another MaxDaw, an editor) since this project was opened or saved here",
                     "Nothing was written. project.reload takes over what is on disk; overwrite=true (--overwrite) replaces it.");
}

bool Session::reloadFromDisk() {
  if (directory_.empty()) readProjectFile();  // throws
  std::string text = files::readText(directory_ / kProjectFileName);
  Project loaded = parseProject(text);
  requireValidProject(loaded);
  comments::sync(loaded);
  const long long counter = std::max(loaded.nextId, project_.nextId);
  loaded.nextId = project_.nextId;
  // Where the files are is not an edit: taken over without an undo step of its own.
  if (!loaded.media.empty()) project_.media = loaded.media;
  loaded.media = project_.media;
  // What came with a merge may be in the folder of a worktree that was not there before.
  const std::vector<std::filesystem::path> places = mediaHome().places;
  const bool foundMore = mediaHome(/*again=*/true).places != places;
  const bool changed = !(loaded == project_);
  const bool commentsChanged = loaded.comments != project_.comments;
  loaded.nextId = counter;
  const bool nested = depth_ > 0;
  transact("project.reload", [&](Project& project) { project = std::move(loaded); });
  // The model now is the file. Inside a batch the other commands may still edit it (or
  // fail, which takes the reload back), so there the project simply stays modified.
  if (!nested) {
    savedRevision_ = revision_;
    savedComments_ = project_.comments;
    takeOverReloaded(std::move(text));
  } else {
    reloadedText_ = std::move(text);
  }
  // Comments edited in the file come with no events: waiters re-read them instead.
  if (commentsChanged) commentFeed_.projectReplaced();
  if (foundMore && !nested) audioMoved();
  return changed;
}

// The plugins play on through a reload, with what was changed in their windows. Only a state
// that somebody else wrote meanwhile replaces theirs.
// The project is taken over by then, so a sound that cannot be is only logged.
void Session::takeOverReloaded(std::string projectText) noexcept {
  try {
    const std::map<std::string, std::size_t> known = std::move(diskStates_);
    rememberDisk(std::move(projectText));
    if (stateStore_ == nullptr) return;
    project_.forEachSlot([&](const PluginSlot& slot) {
      const auto now = diskStates_.find(slot.id);
      if (now == diskStates_.end()) return;
      if (const auto before = known.find(slot.id); before != known.end() && before->second == now->second) return;
      if (const auto state = readPluginState(slot)) stateStore_->restoreState(slot, *state);
    });
    findSamples();
  } catch (const std::exception& e) {
    juce::Logger::writeToLog("project.reload: a plugin keeps its present sound: " + juce::String::fromUTF8(e.what()));
  }
}

void Session::setMediaRootSource(std::function<std::filesystem::path()> source) {
  mediaRootSource_ = std::move(source);
  mediaRootAskedAt_.reset();
}

std::filesystem::path Session::mediaRoot() const {
  if (!mediaRootSource_) return {};
  const auto now = std::chrono::steady_clock::now();
  if (!mediaRootAskedAt_ || now - *mediaRootAskedAt_ > std::chrono::seconds(1)) {
    mediaRoot_ = mediaRootSource_();
    mediaRootAskedAt_ = now;
  }
  return mediaRoot_;
}

const media::Home& Session::mediaHome(bool again) const {
  if (directory_.empty() || !mediaRootSource_) {
    homeKey_ = {};
    home_ = {};
    home_.folder = directory_;
    if (!directory_.empty()) home_.places = {directory_};
    return home_;
  }
  HomeKey key{directory_, project_.media, mediaRoot(), media::formerRoots(), emptiedMedia_};
  const auto now = std::chrono::steady_clock::now();
  std::error_code ec;
  // A drive that is back may show that the folder is another project's: known at once.
  if (!again && key == homeKey_ && (home_.available || !std::filesystem::is_directory(key.root, ec)) &&
      (home_.settled || now - homeAskedAt_ < std::chrono::seconds(1)))
    return home_;
  const std::string drawnId = homeKey_.directory == directory_ ? home_.song : std::string();
  home_ = media::claimHome(directory_, project_.media, key.root, drawnId, emptiedMedia_);
  homeKey_ = std::move(key);
  homeAskedAt_ = now;
  return home_;
}

std::set<std::string> Session::audioFiles(bool history) const {
  std::set<std::string> files;
  const auto add = [&](const Project& project) {
    for (const auto& track : project.tracks)
      for (const auto& clip : track.clips)
        if (clip.type == ClipType::Audio) files.insert(clip.file);
  };
  add(project_);
  if (history)
    for (const auto* stack : {&undoStack_, &redoStack_})
      for (const auto& step : *stack) add(*step.state);
  return files;
}

std::vector<std::pair<std::string, std::filesystem::path>> Session::borrowedAudio() const {
  std::vector<std::pair<std::string, std::filesystem::path>> found;
  const media::Home home = mediaHome();
  if (home.borrowed.empty()) return found;
  std::error_code ec;
  const auto add = [&](const std::string& file, const std::filesystem::path& path) {
    const auto known = std::find_if(found.begin(), found.end(), [&](const auto& entry) { return entry.first == file; });
    if (known == found.end() && std::filesystem::is_regular_file(path, ec)) found.emplace_back(file, path);
  };
  for (const auto& file : audioFiles()) {
    if (!files::staysInside(file)) continue;
    const std::filesystem::path path = resolvePath(file);
    if (std::any_of(home.borrowed.begin(), home.borrowed.end(), [&](const auto& place) {
          return (place / files::fromUtf8(file)).lexically_normal() == path;
        }))
      add(file, path);
  }
  for (const auto& sampler : samplerFiles()) {
    if (sampler.folder || sampler.removed) continue;
    for (const auto& place : home.borrowed) {
      // A worktree is made to go, and its sounds go to the main one with a merge: what they
      // name there stays.
      if (std::find(home.ofMainTree.begin(), home.ofMainTree.end(), place) != home.ofMainTree.end()) continue;
      const std::filesystem::path below = std::filesystem::relative(files::fromUtf8(sampler.path), place, ec);
      // Something else in a project folder is a file like any other on the disk.
      if (ec || below.empty() || !files::staysInside(files::toUtf8(below)) || !isMediaFolderName(*below.begin())) continue;
      add(files::toUtf8(below), files::fromUtf8(sampler.path));
    }
  }
  return found;
}

// The project gets the audio it plays from borrowed places into its own media folder, so that
// it no longer depends on another one. The save it belongs to is done, so a full disk, or more
// than fits, is no failure: the files are still found where they are, and media.info says so.
void Session::adoptBorrowedAudio() {
  try {
    const auto borrowed = borrowedAudio();
    const media::Home home = mediaHome();
    if (borrowed.empty() || !home.available) return;
    std::uintmax_t bytes = 0;
    for (const auto& [file, from] : borrowed) bytes += std::filesystem::file_size(from);
    if (bytes > kMaxAdoptedAtSave) return;
    requireFreeSpace(home.folder, bytes, "the audio of this copy");
    std::vector<std::pair<std::filesystem::path, std::filesystem::path>> copies;  // from, to
    for (const auto& [file, from] : borrowed) {
      std::filesystem::path to = (home.folder / files::fromUtf8(file)).lexically_normal();
      std::error_code ec;
      // Only a sample can have found its name taken: clips look into this folder first.
      if (std::filesystem::exists(to, ec) && !files::sameContent(from, to)) to = files::unusedPath(to);
      if (!std::filesystem::exists(to, ec)) files::copyFile(from, to);
      copies.emplace_back(from, std::move(to));
    }
    // A sampler may name the file by another path than the one it was found by (through a
    // junction, or with a short name of Windows, which Git writes out).
    repointLiveSamplers([&](const std::string& path) {
      const auto copy = std::find_if(copies.begin(), copies.end(), [&](const auto& entry) { return sameFile(entry.first, files::fromUtf8(path)); });
      return copy != copies.end() ? files::toUtf8(copy->second) : std::string();
    });
  } catch (const std::exception& e) {
    juce::Logger::writeToLog("Audio of a copied project not copied yet: " + juce::String::fromUTF8(e.what()));
  }
  audioMoved();
}

// Rule 3 in MediaFolder.h: somebody else could give the same name to another recording.
bool Session::nameNeedsHash(const media::Home& home) const {
  if (home.hasRelatives || insideWorkTree(directory_)) return true;
  if (!mediaRootSource_) return false;
  // What is below a root that is away, only an older version of the project may still name.
  const std::vector<std::filesystem::path> former = media::formerRoots();
  std::error_code ec;
  return std::any_of(former.begin(), former.end(), [&](const auto& root) { return !std::filesystem::is_directory(root, ec); });
}

std::string Session::storeAudio(const std::filesystem::path& source) {
  const media::Home home = mediaHome(/*again=*/true);
  if (home.folder.empty())
    throw CommandError(errc::state, "The project has no directory to copy the audio into yet", "Save it first: project.save --dir <directory>.");
  media::requireAvailable(home.folder);
  const std::filesystem::path folder = home.folder / kAudioDir;
  files::createDirectories(folder);
  const auto nameOf = [](const std::filesystem::path& file) { return std::string(kAudioDir) + "/" + files::toUtf8(file.filename()); };
  std::error_code ec;
  if (std::filesystem::equivalent(source.parent_path(), folder, ec) && !ec) return nameOf(source);

  // Never overwrite a different file, and never take a name that means another one: a file
  // elsewhere that clips would no longer be found, or one that a clip (also one that undo
  // brings back) names and that cannot be found now, because its drive is away.
  const std::set<std::string> named = audioFiles(/*history=*/true);
  bool known = false;  // the name means this very recording already
  const auto taken = [&](const std::filesystem::path& target) {
    known = false;
    for (const auto& place : home.places) {
      const std::filesystem::path there = place / kAudioDir / target.filename();
      if (!std::filesystem::exists(there, ec)) continue;
      if (!files::sameContent(source, there)) return true;
      known = true;
    }
    const std::string key = files::nameKey(files::fromUtf8(nameOf(target)));
    return std::any_of(named.begin(), named.end(), [&](const std::string& file) {
      return files::nameKey(files::fromUtf8(file)) == key && !std::filesystem::is_regular_file(resolvePath(file), ec);
    });
  };
  std::filesystem::path stem = source.stem();
  std::filesystem::path target = folder / source.filename();
  bool free = !taken(target);
  if (!(free && known) && nameNeedsHash(home)) {
    const std::string hash = "-" + files::contentHash(source);
    const std::string name = files::toUtf8(stem);
    // One that was given its name here, and comes back.
    if (name.size() < hash.size() || name.compare(name.size() - hash.size(), hash.size(), hash) != 0) {
      stem += files::fromUtf8(hash);
      target = folder / stem;
      target += source.extension();
      free = !taken(target);
    }
  }
  for (int n = 2; !free; ++n) {
    target = folder / stem;
    target += files::fromUtf8("-" + std::to_string(n));
    target += source.extension();
    free = !taken(target);
  }
  if (!std::filesystem::exists(target, ec)) {
    requireFreeSpace(folder, std::filesystem::file_size(source, ec), "a copy of " + files::toUtf8(source.filename()));
    try {
      files::copyFile(source, target);
    } catch (const CommandError& e) {
      throw CommandError(errc::io, "Could not copy " + files::toUtf8(source) + " into the project: " + e.what(),
                         "Check the free disk space and that " + files::toUtf8(folder) + " is writable.");
    }
  }
  return nameOf(target);
}

std::vector<Session::SamplerFile> Session::samplerFiles() const {
  std::vector<SamplerFile> found;
  std::set<std::string> present;
  const auto add = [&](const json& state, bool removed) {
    for (const char* key : {"file", "folder"})
      if (std::string path = pathIn(state, key); !path.empty())
        found.push_back({std::move(path), key == std::string_view("folder"), removed});
  };
  project_.forEachSlot([&](const PluginSlot& slot) {
    present.insert(slot.id);
    if (!isBuiltIn(slot)) return;
    // Both what it plays and what it would play when the project is opened again.
    if (stateStore_ != nullptr) add(deviceState(stateStore_->captureState(slot)), false);
    json saved = deviceState(readPluginState(slot));
    for (const char* key : {"file", "folder"})
      if (const std::string path = pathIn(saved, key); !path.empty()) saved[key] = files::toUtf8(sampleOf(key, path, pathIn(saved, kOwnName)));
    add(saved, false);
  });
  for (const auto* stack : {&undoStack_, &redoStack_})
    for (const auto& step : *stack)
      step.state->forEachSlot([&](const PluginSlot& slot) {
        if (present.insert(slot.id).second && isBuiltIn(slot)) add(deviceState(readPluginState(slot)), true);
      });
  return found;
}

std::vector<std::string> Session::missingSounds() const {
  std::vector<std::string> silent;
  std::error_code ec;
  std::vector<std::string> ofSong, elsewhere;  // recordings of the song, and files that clips name by their full path
  for (const auto& file : audioFiles()) {
    const bool fullPath = files::fromUtf8(file).is_absolute();
    if (!fullPath && !files::staysInside(file))
      silent.push_back("A clip names " + file + ", which leads out of the project folder: it is treated as missing.");
    else if (!std::filesystem::is_regular_file(resolvePath(file), ec))
      (fullPath ? elsewhere : ofSong).push_back(file);
  }
  // "3 clips are silent: audio/a.wav, audio/b.wav and 1 more are"
  const auto clipsOf = [&](const std::vector<std::string>& missing) {
    std::size_t clips = 0;
    for (const auto& track : project_.tracks)
      clips += static_cast<std::size_t>(std::count_if(track.clips.begin(), track.clips.end(), [&](const Clip& clip) {
        return clip.type == ClipType::Audio && std::binary_search(missing.begin(), missing.end(), clip.file);
      }));
    std::string names = missing.front();
    if (missing.size() == 2) names += " and " + missing[1];
    if (missing.size() > 2) names += ", " + missing[1] + " and " + std::to_string(missing.size() - 2) + " more";
    return std::to_string(clips) + (clips == 1 ? " clip is" : " clips are") + " silent: " + names + (missing.size() == 1 ? " is" : " are");
  };
  if (!elsewhere.empty()) silent.push_back(clipsOf(elsewhere) + " not there; is the drive connected?");
  if (!ofSong.empty()) {
    // A drive that is away may have them all.
    std::vector<std::filesystem::path> roots = mediaRootSource_ ? media::formerRoots() : std::vector<std::filesystem::path>();
    if (const std::filesystem::path root = mediaRoot(); !root.empty()) roots.insert(roots.begin(), root);
    const auto away = std::find_if(roots.begin(), roots.end(), [&](const auto& root) { return !std::filesystem::is_directory(root, ec); });
    silent.push_back(clipsOf(ofSong) + " not in " + files::toUtf8(mediaDirectory()) + ", nor in another folder of this song here. " +
                     (away != roots.end() ? "Connect the drive of " + files::toUtf8(*away) + ", or copy" : std::string("Copy")) +
                     " this song's audio folder there from where it was recorded; Git does not carry it.");
  }
  project_.forEachSlot([&](const PluginSlot& slot) {
    if (!isBuiltIn(slot) || stateStore_ == nullptr) return;
    const json live = deviceState(stateStore_->captureState(slot));
    for (const char* key : {"file", "folder"})
      if (const std::string path = pathIn(live, key); !path.empty() && !isThere(key, files::fromUtf8(path)))
        silent.push_back("The sampler " + slot.id + " is silent: " + files::toUtf8(files::fromUtf8(path)) + " is not there, and no copy of it is known.");
  });
  return silent;
}

// "audio/kick.wav" for a file or folder in one of the project's places, there or not; "" for
// any other.
std::string Session::nameInProject(const std::filesystem::path& file) const {
  const std::vector<std::filesystem::path> places = mediaHome().places;
  const auto parts = partsBelowMedia(file.lexically_normal(), [&](const std::filesystem::path& folder) { return isOneOf(folder, places); });
  return parts.empty() ? std::string() : files::toUtf8(parts.front());
}

// What `name` ("audio/kick.wav", from a file anybody can write) is in the first of the
// project's places that has it; "" when none has.
std::filesystem::path Session::sampleNamed(const char* key, const std::string& name) const {
  if (!files::staysInside(name)) return {};
  const std::filesystem::path below = files::fromUtf8(name);
  if (!isMediaFolderName(*below.begin())) return {};
  for (const auto& place : mediaHome().places)
    if (std::filesystem::path sample = (place / below).lexically_normal(); isThere(key, sample)) return sample;
  return {};
}

// What a built-in sampler plays here when its saved state says `path`, and `name` as kOwnName.
// The full path leads nowhere in a version from before media.move, in a renamed project folder
// or on another computer, or worse: another song may be in the old folder by now. So the name
// counts first, as with clips, unless the path is in one of the project's own places: then it
// is the very file that was chosen, and another place may have another one of that name.
// Without a name, the same one in one of the places is taken only when nothing is at the path
// and it led into a folder of this song. Any other may come back with its drive, and that name
// here be another sound.
std::filesystem::path Session::sampleOf(const char* key, const std::string& path, const std::string& name) const {
  const std::filesystem::path sample = files::fromUtf8(path);
  const media::Home& home = mediaHome();
  const bool there = isThere(key, sample);
  if (there) {
    std::vector<std::filesystem::path> own;
    for (const auto& place : home.places)
      if (std::find(home.borrowed.begin(), home.borrowed.end(), place) == home.borrowed.end()) own.push_back(place);
    if (!partsBelowMedia(sample.lexically_normal(), [&](const auto& folder) { return isOneOf(folder, own); }).empty()) return sample;
  }
  if (std::filesystem::path named = sampleNamed(key, name); !named.empty()) return named;
  if (!there)
    for (const auto& part : partsBelowMedia(sample, [&](const auto& folder) { return media::isFolderOfSong(home, directory_, folder); }))
      if (std::filesystem::path named = sampleNamed(key, files::toUtf8(part)); !named.empty()) return named;
  return sample;
}

// What goes into the file of a slot whose plugin says `live`: with a sampler's kOwnName. The
// file on disk stays as it is, byte for byte, while opening it again gives what plays now:
// Git cannot merge two of them, and on every computer the path is another one. (Not with
// `newFile`: for a project that was just copied here.)
std::vector<std::uint8_t> Session::stateToSave(const PluginSlot& slot, std::vector<std::uint8_t> live, bool newFile) const {
  json state = isBuiltIn(slot) ? deviceState(live) : json(json::value_t::discarded);
  const std::string path = sampleIn(state);
  if (path.empty()) return live;
  const char* const key = pathIn(state, "file").empty() ? "folder" : "file";
  const std::filesystem::path sample = files::fromUtf8(path);
  const bool there = isThere(key, sample);
  // A name that is another file here would play that one the next time the path leads nowhere.
  const auto misleads = [&](const std::string& name) {
    const std::filesystem::path named = there ? sampleNamed(key, name) : std::filesystem::path();
    return !named.empty() && !sameFile(named, sample);
  };

  auto onDisk = readPluginState(slot);
  const json before = deviceState(onDisk);
  const std::string pathBefore = pathIn(before, key), nameBefore = pathIn(before, kOwnName);
  std::string name = nameInProject(sample);
  json same = state;
  same[key] = pathBefore;
  if (!nameBefore.empty()) same[kOwnName] = nameBefore;
  if (!newFile && !pathBefore.empty() && same == before) {
    const auto stillLeadsHere = [&](const std::string& named) {
      return !misleads(named) && (there ? sameFile(sampleOf(key, pathBefore, named), sample) : path == pathBefore);
    };
    if ((!nameBefore.empty() || !mediaHome().ofMainTree.empty()) && stillLeadsHere(nameBefore)) return std::move(*onDisk);
    // One from before there was a name in it gets the name and keeps its path, so that every
    // clone writes the same. (Not in a linked worktree: the main one may have changed the
    // sound meanwhile.)
    if (nameBefore.empty() && !name.empty() && stillLeadsHere(name)) {
      same[kOwnName] = name;
      return bytesOf(same);
    }
  }

  // It was in another place and is not here yet: Git brought the state, but no audio.
  if (name.empty() && path == pathBefore) name = nameBefore;
  if (name.empty() || misleads(name)) return live;
  state[kOwnName] = name;
  return bytesOf(state);
}

// Built-in samplers keep the full path of what they play. Where sampleOf() says otherwise the
// live sampler alone is changed, so that opening a project changes nothing on disk.
void Session::findSamples() {
  if (stateStore_ == nullptr) return;
  project_.forEachSlot([&](const PluginSlot& slot) {
    if (!isBuiltIn(slot)) return;
    json live = deviceState(stateStore_->captureState(slot));
    const std::string path = sampleIn(live);
    if (path.empty()) return;
    const char* const key = pathIn(live, "file").empty() ? "folder" : "file";
    const json saved = deviceState(readPluginState(slot));
    const std::filesystem::path sample = sampleOf(key, path, pathIn(saved, key) == path ? pathIn(saved, kOwnName) : std::string());
    if (sameFile(sample, files::fromUtf8(path))) return;
    live[key] = files::toUtf8(sample);
    stateStore_->restoreState(slot, bytesOf(live));
  });
}

// After a save has given the project its own copies, or it is in another folder: what is in
// the files has to lead to what plays from there too. The save itself is done.
void Session::rewriteSamplerStates(bool copied) {
  if (stateStore_ == nullptr) return;
  project_.forEachSlot([&](const PluginSlot& slot) {
    if (!isBuiltIn(slot)) return;
    try {
      auto live = stateStore_->captureState(slot);
      const auto onDisk = readPluginState(slot);
      if (!live || !onDisk) return;
      const std::vector<std::uint8_t> bytes = stateToSave(slot, std::move(*live), copied);
      if (bytes == *onDisk) return;
      files::writeBytesAtomic(directory_ / files::fromUtf8(slot.state), bytes, files::Flush::ToDisk);
      diskStates_[slot.id] = hashOf(bytes);
    } catch (const CommandError& e) {
      juce::Logger::writeToLog("The sampler " + juce::String::fromUTF8(slot.id.c_str()) + " is saved with its former path: " + juce::String::fromUTF8(e.what()));
    }
  });
}

namespace {

// True when `state` names a file that is somewhere else now, and names that one from then on.
bool repoint(json& state, const std::function<std::string(const std::string& path)>& newPath) {
  const std::string path = pathIn(state, "file");
  const std::string moved = path.empty() ? std::string() : newPath(path);
  if (moved.empty() || moved == path) return false;
  state["file"] = moved;
  return true;
}

}  // namespace

void Session::repointLiveSamplers(const std::function<std::string(const std::string& path)>& newPath) {
  if (stateStore_ == nullptr) return;
  project_.forEachSlot([&](const PluginSlot& slot) {
    if (!isBuiltIn(slot)) return;
    if (json live = deviceState(stateStore_->captureState(slot)); repoint(live, newPath)) stateStore_->restoreState(slot, bytesOf(live));
  });
}

void Session::repointSamplers(const std::function<std::string(const std::string& path)>& newPath) {
  repointLiveSamplers(newPath);
  project_.forEachSlot([&](const PluginSlot& slot) {
    if (!isBuiltIn(slot)) return;
    const auto onDisk = readPluginState(slot);
    if (json state = deviceState(onDisk); repoint(state, newPath)) {
      state[kOwnName] = nameInProject(files::fromUtf8(pathIn(state, "file")));
      const std::vector<std::uint8_t> bytes = bytesOf(state);
      files::writeBytesAtomic(directory_ / files::fromUtf8(slot.state), bytes, files::Flush::ToDisk);
      if (const auto known = diskStates_.find(slot.id); known != diskStates_.end() && known->second == hashOf(*onDisk))
        known->second = hashOf(bytes);
    }
  });
}

void Session::storeMediaId() {
  requireNoTransaction("store the media folder");
  if (directory_.empty() || mediaRoot().empty()) return;
  const std::string song = mediaHome().song;
  const std::string text = files::readText(directory_ / kProjectFileName);
  Project saved = readProjectFile();
  if (saved.media.empty()) {
    saved.media = song;
    const std::string withId = serializeProject(saved);
    files::writeTextAtomic(directory_ / kProjectFileName, withId, files::Flush::ToDisk);
    // What somebody else changed in the file stays news for the next save.
    if (sameJson(text, diskText_)) diskText_ = withId;
  }
  if (project_.media.empty()) project_.media = saved.media;
  mediaHome();
}

void Session::mediaMoved(const std::filesystem::path& emptied) {
  requireNoTransaction("look the media up again");
  mediaRootAskedAt_.reset();
  emptiedMedia_ = emptied;
  mediaHome(/*again=*/true);
  audioMoved();
}

// Listeners look the files of the audio clips up again.
void Session::audioMoved() {
  ChangeSet changes;
  for (const auto& track : project_.tracks) {
    bool audio = false;
    for (const auto& clip : track.clips)
      if (clip.type == ClipType::Audio) {
        audio = true;
        changes.clips.push_back(clip.id);
      }
    if (audio) changes.tracks.push_back(track.id);
  }
  if (!changes.tracks.empty()) notify(changes, project_);
}

std::filesystem::path Session::resolvePath(std::string_view projectRelative) const {
  const std::filesystem::path path = files::fromUtf8(projectRelative);
  if (path.is_absolute()) return path;
  if (directory_.empty())
    throw CommandError(errc::state, "The project has no directory yet, so '" + std::string(projectRelative) + "' cannot be resolved",
                       "Save it first: project.save --dir <path>.");
  return media::resolve(directory_, mediaDirectory(), projectRelative);
}

std::optional<std::vector<std::uint8_t>> Session::readPluginState(const PluginSlot& slot) const {
  if (directory_.empty() || !files::staysInside(slot.state)) return std::nullopt;
  try {
    // Plugin state is versioned with the project: never in the media folder.
    return files::readBytes(directory_ / files::fromUtf8(slot.state));
  } catch (const CommandError&) {
    return std::nullopt;
  }
}

Session::Copy Session::copyToListen() const {
  Copy copy;
  copy.project = project_;
  copy.project.media.clear();  // that folder is this project's
  for (Track& track : copy.project.tracks)
    for (Clip& clip : track.clips) {
      if (clip.type != ClipType::Audio) continue;
      std::error_code ec;
      const std::filesystem::path file = directory_.empty() ? files::fromUtf8(clip.file) : resolvePath(clip.file);
      if (!std::filesystem::is_regular_file(file, ec)) copy.missing.push_back(clip.file);
      if (file.is_absolute()) clip.file = files::toUtf8(file);
    }
  const auto copySlot = [&](PluginSlot& slot) {
    std::optional<std::vector<std::uint8_t>> state = stateStore_ != nullptr ? stateStore_->captureState(slot) : std::nullopt;
    if (!state) state = readPluginState(slot);
    slot.state.clear();
    if (!state) return;
    slot.state = std::string(kPluginStateDir) + "/" + slot.id + ".bin";
    copy.states[slot.state] = std::move(*state);
  };
  for (Track& track : copy.project.tracks) {
    if (track.instrument) copySlot(*track.instrument);
    for (PluginSlot& slot : track.fx) copySlot(slot);
  }
  for (PluginSlot& slot : copy.project.master.fx) copySlot(slot);
  return copy;
}

void Session::Copy::write(const std::filesystem::path& directory) const {
  constexpr const char* kMark = "maxdaw-copy.txt";
  std::error_code ec;
  if (std::filesystem::exists(directory, ec) && !std::filesystem::is_empty(directory, ec) && !std::filesystem::is_regular_file(directory / kMark, ec))
    throw CommandError(errc::state, files::toUtf8(directory) + " is not empty", "Pass a new folder, or one that holds an earlier copy.");
  files::createDirectories(directory / kPluginStateDir);
  files::writeTextAtomic(directory / kMark, "A copy of a MaxDaw project to listen to. It can be deleted.\n");
  for (const auto& [name, bytes] : states) files::writeBytesAtomic(directory / files::fromUtf8(name), bytes);
  files::writeTextAtomic(directory / kProjectFileName, projectToJson(project).dump(2) + "\n");
}

void Session::addListener(Listener* listener) {
  if (listener != nullptr && std::find(listeners_.begin(), listeners_.end(), listener) == listeners_.end())
    listeners_.push_back(listener);
}

void Session::removeListener(Listener* listener) {
  listeners_.erase(std::remove(listeners_.begin(), listeners_.end(), listener), listeners_.end());
}

void Session::notify(const ChangeSet& changes, const Project& before) {
  tellListeners([&](Listener& listener) { listener.projectChanged(changes, before); });
}

void Session::tellListeners(const std::function<void(Listener&)>& tell) const {
  // Copy: a listener may remove itself (or another) while being notified.
  const std::vector<Listener*> snapshot = listeners_;
  for (Listener* listener : snapshot) {
    if (std::find(listeners_.begin(), listeners_.end(), listener) == listeners_.end()) continue;
    // The edit is committed: one failing listener must neither hide it from the
    // others nor make the command look as if it had not happened.
    try {
      tell(*listener);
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
