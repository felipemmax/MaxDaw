#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/model/Project.h"
#include "core/session/ChangeSet.h"
#include "core/session/CommentFeed.h"
#include "core/session/MediaFolder.h"

namespace maxdaw {

// Implemented by the engine so plugin state travels with the project without core
// knowing anything about plugins. State is an opaque blob per slot, stored at
// <projectDir>/plugin-state/<slotId>.bin and referenced by PluginSlot::state.
class PluginStateStore {
 public:
  virtual ~PluginStateStore() = default;

  // Called by Session::save for every slot. Return the live plugin's state, or
  // nullopt when there is no live instance (an existing state file is then kept).
  virtual std::optional<std::vector<std::uint8_t>> captureState(const PluginSlot& slot) = 0;

  // Called by Session::load, after listeners saw the new project, once for every
  // slot whose state file could be read.
  virtual void restoreState(const PluginSlot& slot, const std::vector<std::uint8_t>& state) = 0;
};

// Owns the one open Project together with its undo history, its directory on disk
// and the change broadcast. Lives on the main (message) thread; it is not
// thread-safe. Other threads go through callOnMainThread.
class Session {
 public:
  struct Listener {
    virtual ~Listener() = default;
    // Called on the main thread after every committed change (edit, undo, redo,
    // new, load). The session already holds the new state; `before` is the project
    // as it was, valid only during the call (diff against it instead of keeping a
    // private copy of the last project).
    //
    // Must not throw: the edit is already committed when listeners run. An exception
    // is caught and logged and the remaining listeners are still told; report engine
    // failures through engine state or the command's result instead.
    virtual void projectChanged(const ChangeSet& changes, const Project& before) = 0;
    // A project is about to be read from (or, a new one, made in) `directory` and to
    // replace the open one; nothing has changed yet. Either projectChanged with
    // ChangeSet::reset follows, or projectLoadFailed and the session is as it was.
    virtual void projectWillLoad(const std::filesystem::path& directory) { static_cast<void>(directory); }
    virtual void projectLoadFailed(const std::filesystem::path& directory) { static_cast<void>(directory); }
  };

  // Runs a job on the main thread and returns when it has finished.
  using MainThreadDispatcher = std::function<void(const std::function<void()>&)>;

  static constexpr std::size_t kDefaultUndoLimit = 100;
  static constexpr const char* kPluginStateDir = "plugin-state";
  static constexpr const char* kAudioDir = "audio";
  static constexpr const char* kRendersDir = "renders";
  static constexpr const char* kHistoryDir = "history";
  // Audio of another project is copied on the message thread when the project is saved: more
  // would stop the window for seconds. media.move copies any amount in the background.
  static constexpr std::uintmax_t kMaxAdoptedAtSave = 200ull << 20;

  Session();
  ~Session();
  Session(const Session&) = delete;
  Session& operator=(const Session&) = delete;

  const Project& project() const { return project_; }

  // --- editing -------------------------------------------------------------
  // All mutation goes through a transaction. The outermost call makes ONE undo
  // step labelled `label`; nested calls join it. If `fn` throws, or leaves the
  // project invalid (validateProject), everything that call did is rolled back and
  // the exception propagates (a nested call rolls back only its own part, so a
  // caller may catch and carry on). A transaction that changes nothing leaves no
  // undo step and notifies nobody.
  //
  // Ids are never reused: Project::nextId only ever grows, also across a rollback,
  // undo, redo and reload, so a stale id can never come to name a different object.
  void transact(std::string_view label, const std::function<void(Project&)>& fn);
  bool inTransaction() const { return depth_ > 0; }

  // Gesture coalescing. While a MergeScope with a non-empty key is alive, an
  // outermost transaction whose key equals the key of the step on top of the undo
  // stack is folded into that step instead of adding a new one: listeners are still
  // notified every time, but one Ctrl+Z reverts the whole gesture. Use one fresh key
  // per gesture (a fader drag, a note drag). Any step with a different or empty key,
  // and any undo/redo, ends the run. Front-ends normally do not touch this: they pass
  // the reserved `gesture` param to a command and CommandRegistry::run opens the scope.
  class MergeScope {
   public:
    MergeScope(Session& session, std::string key) : session_(session), previous_(std::move(session.mergeKey_)) {
      session_.mergeKey_ = std::move(key);
    }
    ~MergeScope() { session_.mergeKey_ = std::move(previous_); }
    MergeScope(const MergeScope&) = delete;
    MergeScope& operator=(const MergeScope&) = delete;

   private:
    Session& session_;
    std::string previous_;
  };

  // While alive, nested transactions keep no savepoint of their own (no copy of the
  // project per nested call). Only for callers that turn ANY nested failure into a
  // failure of the outer transaction, which then rolls everything back: an atomic
  // batch. Catching a nested failure and carrying on is not allowed under this scope.
  class NoSavepointScope {
   public:
    explicit NoSavepointScope(Session& session) : session_(session) { ++session_.savepointsSuspended_; }
    ~NoSavepointScope() { --session_.savepointsSuspended_; }
    NoSavepointScope(const NoSavepointScope&) = delete;
    NoSavepointScope& operator=(const NoSavepointScope&) = delete;

   private:
    Session& session_;
  };

  // The project being edited. Only valid inside transact (throws E_INTERNAL otherwise).
  Project& edit();

  // Who is editing. CommandRegistry::run opens one per outermost command with the
  // caller's name; the undo step it creates records it (project.history "by").
  class ActorScope {
   public:
    ActorScope(Session& session, std::string name) : session_(session), previous_(std::move(session.actor_)) {
      session_.actor_ = std::move(name);
    }
    ~ActorScope() { session_.actor_ = std::move(previous_); }
    ActorScope(const ActorScope&) = delete;
    ActorScope& operator=(const ActorScope&) = delete;

   private:
    Session& session_;
    std::string previous_;
  };
  const std::string& actor() const { return actor_; }

  // --- comments ----------------------------------------------------------------
  // Project::comments are saved with the project and make it dirty, but they are NOT
  // part of the undo history: comment edits create no undo step, and undo/redo keep
  // the comments as they are now (only an anchor that the undone edit itself moved,
  // e.g. by a clip.split, is moved back). Every transaction ends with
  // comments::sync, so anchors follow clips to other tracks and labels stay current.
  //
  // editComments runs `fn`, which may change only Project::comments (and allocate
  // ids), then notifies listeners with ChangeSet::comments. Inside a transaction (a
  // batch) it joins it: an atomic batch that fails takes the comment change back too.
  void editComments(const std::function<void(Project&)>& fn);
  // Publishes to commentFeed() now, or when the enclosing transaction commits (it is
  // dropped if that transaction rolls back).
  void publishCommentEvent(CommentEvent event);
  // Thread-safe; comment.wait blocks on it from RPC threads.
  CommentFeed& commentFeed() { return commentFeed_; }
  const CommentFeed& commentFeed() const { return commentFeed_; }

  // Gives the project the name of the folder it was saved into, which is no edit of the music:
  // no undo step, undo and redo stay as they are, and undoing an earlier step does not bring
  // the old name back. Throws E_STATE inside a transaction.
  void nameProject(const std::string& name);

  // --- undo ------------------------------------------------------------------
  // Snapshot-based: one copy of the Project per step, oldest dropped past the limit.
  // undo/redo return false when there is nothing to do and throw E_STATE when
  // called inside a transaction.
  bool undo();
  bool redo();
  bool canUndo() const { return !undoStack_.empty(); }
  bool canRedo() const { return !redoStack_.empty(); }
  std::vector<std::string> undoLabels() const;  // most recent first
  std::vector<std::string> redoLabels() const;  // next to redo first
  struct HistoryEntry {
    std::string label;
    std::string by;  // caller name that made the step; "" when unknown
  };
  std::vector<HistoryEntry> undoHistory() const;  // most recent first
  std::vector<HistoryEntry> redoHistory() const;  // next to redo first
  std::size_t undoLimit() const { return undoLimit_; }
  void setUndoLimit(std::size_t limit);

  // --- project lifecycle (all throw E_STATE inside a transaction) --------------
  // Replaces the project with `initial`, forgets the directory and the history. With a
  // `directory` the new project is saved there, and written BEFORE the open project is
  // replaced: when that fails (E_IO) the session is untouched.
  void newProject(Project initial = {}, const std::filesystem::path& directory = {});
  // Reads <dir>/project.json (also accepts the path of the json file itself),
  // validates it and makes it the current project. History is cleared.
  // Throws E_NOT_FOUND / E_INVALID / E_IO and leaves the session untouched on failure.
  void load(const std::filesystem::path& directory);
  // Parses and validates <directory>/project.json without touching the session.
  Project readProjectFile() const;
  // Writes project.json (atomically) and plugin state, creating the directory layout
  // (plugin-state/, and audio/ and renders/ when there is no media root), then the files
  // that let the folder go into Git and be opened with a double-click (ProjectFolder.h).
  // With an empty `directory` saves in place; saving to a new directory also copies the
  // files the project references, into a media folder of its own. Audio that is still
  // borrowed is copied too, up to kMaxAdoptedAtSave.
  // Throws E_STATE, with nothing written, when that would replace what somebody else
  // saved: project.json or a plugin state changed on disk since this session last read or
  // wrote it, or the new directory holds a project.
  struct SaveOptions {
    bool overwrite = false;     // replace it all the same
    bool allowMissing = false;  // save a copy although audio on a disconnected drive cannot come along
  };
  struct SaveReport {
    std::vector<std::string> missing;   // audio files that a copy (new directory) came out without
    std::vector<std::string> problems;  // what prepareProjectFolder could not do; the project is saved
  };
  SaveReport save(const std::filesystem::path& directory, const SaveOptions& options);
  SaveReport save(const std::filesystem::path& directory = {}) { return save(directory, SaveOptions{}); }
  // Replaces the model with <directory>/project.json as ONE undoable step (it joins
  // the outer transaction when called inside one). Returns false when the file
  // matched the model already. Outside a transaction the reloaded state counts as
  // saved. Throws like readProjectFile and leaves the session untouched on failure.
  bool reloadFromDisk();
  // Counts the projects that newProject() and load() put in the place of another. Saving
  // elsewhere, reloading and restoring go on with the same one.
  int projectNumber() const { return projectNumber_; }

  // True when the project differs from what was last saved or loaded. Tied to the
  // history position, so undoing back to the saved state clears it.
  bool isDirty() const { return revision_ != savedRevision_ || project_.comments != savedComments_; }
  // The human is working on this project in the window: they opened it, and have not
  // closed the window since. Kept by the host. An agent's project.new and project.open
  // then need discard=true, saved or not.
  bool heldByHuman() const { return heldByHuman_; }
  void setHeldByHuman(bool held) { heldByHuman_ = held; }
  bool hasDirectory() const { return !directory_.empty(); }
  const std::filesystem::path& directory() const { return directory_; }
  // The folder of a project given by it or by the path of its project.json: absolute, in
  // one form ("songs/Song/" and "songs/Song" are the same).
  static std::filesystem::path projectFolder(const std::filesystem::path& given);
  // Where the project's audio/, renders/ and history/ are, and are looked for. The answer
  // is found once per project and media root, and again when a drive that was away is back;
  // `again`: look now. Finding it makes the folder this project's (media::claimHome), so
  // nobody ever gets the name of a folder that belongs to another project.
  const media::Home& mediaHome(bool again = false) const;
  // Its folder: below the media root, or the project's own directory without one
  // (MediaFolder.h). Empty while the project has no directory. It may not exist yet;
  // media::requireAvailable tells a missing drive. A project whose media root was taken away
  // (media.set inProject) goes on using its folder below the former one until media.move has
  // emptied it.
  std::filesystem::path mediaDirectory() const { return mediaHome().folder; }
  // Empty: audio is kept in the project folders.
  std::filesystem::path mediaRoot() const;
  // The files audio clips name, as they name them; with `history` also those of the clips
  // that undo or redo would bring back.
  std::set<std::string> audioFiles(bool history = false) const;
  // Those of them (without history), and the files its built-in samplers play, that this
  // project has only in a borrowed place (media::Home): name below it and where it is.
  std::vector<std::pair<std::string, std::filesystem::path>> borrowedAudio() const;
  // Copies an audio file into the project's audio/, unless it is there, and returns what a
  // clip calls it: "audio/vox.wav"; "audio/vox-3fa2c1.wav" when somebody else could give that
  // name to another recording (rule 3 in MediaFolder.h); with "-2" when it means another file
  // here, be it only one on a drive that is not connected. Throws E_STATE without a directory, E_IO.
  std::string storeAudio(const std::filesystem::path& source);
  // Absolute path of a project-relative file ("audio/vox.wav"), looked up in the media
  // folder, then in the project's own. Absolute input is returned unchanged; throws
  // E_STATE when the project has no directory yet.
  std::filesystem::path resolvePath(std::string_view projectRelative) const;
  // Contents of the slot's state file; nullopt when it has none or it cannot be read.
  std::optional<std::vector<std::uint8_t>> readPluginState(const PluginSlot& slot) const;

  // --- collaborators -------------------------------------------------------------
  void addListener(Listener* listener);
  void removeListener(Listener* listener);
  // Not owned; pass nullptr to detach. Must outlive its registration.
  void setPluginStateStore(PluginStateStore* store) { stateStore_ = store; }
  // Where the media root comes from. It is asked again when the last answer is a second
  // old (the arrange view resolves files as it paints), so a change made by another host
  // is noticed. The host passes media::configuredRoot; without a source (tests, tools)
  // audio stays in the project directory.
  void setMediaRootSource(std::function<std::filesystem::path()> source);
  // The project's files are now found elsewhere (media.set, media.move): listeners see
  // every track with audio as changed and look its files up again. No undo step.
  // `emptied` is a media folder that is about to go: it is not used any more.
  void mediaMoved(const std::filesystem::path& emptied = {});
  // The project as it sounds now, to be opened somewhere else while this one is worked on:
  // plugin states as the live plugins say them, audio by its full path. Nothing here changes,
  // on disk neither. `write` may run on any thread; it replaces a copy written there before
  // and throws E_STATE when the directory holds anything else, E_IO.
  struct Copy {
    Project project;
    std::map<std::string, std::vector<std::uint8_t>> states;  // PluginSlot::state -> contents
    std::vector<std::string> missing;                         // audio files that are not there
    void write(const std::filesystem::path& directory) const;
  };
  Copy copyToListen() const;
  // Writes the id of the media folder to project.json when the file has none yet, and
  // nothing else: edits not saved stay so. From then on copies made with Git find the
  // audio too. Throws like readProjectFile.
  void storeMediaId();

  // What built-in samplers play from disk. They keep the full path in their own state. A saved
  // state also says what a file of the project is called in it ("own": "audio/kick.wav"). That
  // counts before the path: the project folder may have another name now, or be on another computer.
  struct SamplerFile {
    std::string path;
    bool folder = false;   // every file in it
    bool removed = false;  // the sampler is gone, but undo can bring it back
  };
  std::vector<SamplerFile> samplerFiles() const;
  // Everything the project should play and that is not there, for whoever opens it: one line
  // for the recordings, one for files that clips name by their full path, and one for each
  // built-in sampler.
  std::vector<std::string> missingSounds() const;
  // Makes the samplers of the project use the files `newPath` names for theirs ("" = stay),
  // now and when the project is opened again.
  void repointSamplers(const std::function<std::string(const std::string& path)>& newPath);

  // Worker-thread commands use this to read or edit the session. Without a
  // dispatcher (unit tests, single-threaded tools) the job runs inline.
  void setMainThreadDispatcher(MainThreadDispatcher dispatcher) { dispatcher_ = std::move(dispatcher); }
  void callOnMainThread(const std::function<void()>& job) const;
  // A consistent copy of the project, taken on the main thread. This is how a Worker
  // command reads the model: it works on the snapshot and never on project().
  std::shared_ptr<const Project> snapshotOnMainThread() const;

 private:
  // Applying a step moves a comment whose anchor is `from` to `to`: the anchor
  // changes an edit made (clip.split moving a comment to the right part) are undone
  // with it, while everything else about comments stays as it is now.
  struct AnchorChange {
    std::string id;
    CommentAnchor from;
    CommentAnchor to;
  };
  // `state` is the project to return to, `revision` identifies that state.
  struct Step {
    std::string label;
    std::shared_ptr<const Project> state;
    std::uint64_t revision = 0;
    std::string mergeKey;
    std::string by;
    std::vector<AnchorChange> anchors;
  };

  void requireNoTransaction(const char* operation) const;
  void replaceProject(Project next, bool reset);
  void notify(const ChangeSet& changes, const Project& before);
  void tellListeners(const std::function<void(Listener&)>& tell) const;
  void audioMoved();
  void adoptBorrowedAudio();
  bool nameNeedsHash(const media::Home& home) const;
  std::vector<std::uint8_t> stateToSave(const PluginSlot& slot, std::vector<std::uint8_t> live, bool newFile = false) const;
  std::string nameInProject(const std::filesystem::path& file) const;
  std::filesystem::path sampleNamed(const char* key, const std::string& name) const;
  std::filesystem::path sampleOf(const char* key, const std::string& path, const std::string& name) const;
  void findSamples();
  void repointLiveSamplers(const std::function<std::string(const std::string& path)>& newPath);
  void rewriteSamplerStates(bool copied);
  // What the project's files on disk held when this session last read or wrote them.
  void rememberDisk(std::string projectText);
  void requireDiskUnchanged() const;
  void takeOverReloaded(std::string projectText) noexcept;
  bool applyHistoryStep(std::vector<Step>& from, std::vector<Step>& to);
  void restore(const Project& state);
  void trimUndoStack();
  void publishPending(std::vector<CommentEvent> events);
  bool onlyCommentsDiffer(const Project& before);
  static std::vector<AnchorChange> anchorChanges(const Project& before, const Project& after,
                                                 const std::set<std::string>& skip);

  Project project_;
  int depth_ = 0;
  int savepointsSuspended_ = 0;
  std::vector<Step> undoStack_;
  std::vector<Step> redoStack_;
  std::size_t undoLimit_ = kDefaultUndoLimit;
  // Every committed state gets a fresh revision; undo/redo bring the old one back.
  std::uint64_t revision_ = 1;
  std::uint64_t savedRevision_ = 1;
  std::uint64_t lastRevision_ = 1;
  std::string mergeKey_;     // key of the open MergeScope, empty = none
  std::string topMergeKey_;  // key the newest undo step was committed with
  std::filesystem::path directory_;
  int projectNumber_ = 1;
  bool heldByHuman_ = false;
  std::vector<Listener*> listeners_;
  PluginStateStore* stateStore_ = nullptr;
  MainThreadDispatcher dispatcher_;
  std::function<std::filesystem::path()> mediaRootSource_;
  mutable std::filesystem::path mediaRoot_;  // its last answer
  mutable std::optional<std::chrono::steady_clock::time_point> mediaRootAskedAt_;
  std::filesystem::path emptiedMedia_;  // see mediaMoved
  // What the answer of mediaHome() was found for.
  struct HomeKey {
    std::filesystem::path directory;
    std::string song;
    std::filesystem::path root;
    std::vector<std::filesystem::path> former;
    std::filesystem::path emptied;
    bool operator==(const HomeKey&) const = default;
  };
  mutable HomeKey homeKey_;
  mutable media::Home home_;
  mutable std::chrono::steady_clock::time_point homeAskedAt_{};
  std::string diskText_;                           // see rememberDisk
  std::map<std::string, std::size_t> diskStates_;  // slot id -> hash of its state file
  std::optional<std::string> reloadedText_;        // read by a reload whose transaction is still open
  std::string actor_;                       // see ActorScope
  std::vector<Comment> savedComments_;      // comments as last saved or loaded
  std::vector<CommentEvent> pendingCommentEvents_;  // published when the transaction commits
  std::set<std::string> explicitAnchorEdits_;       // comments whose anchor a comment command set in it
  CommentFeed commentFeed_;
};

}  // namespace maxdaw
