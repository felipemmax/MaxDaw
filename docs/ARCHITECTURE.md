# MaxDaw Architecture

MaxDaw is an agent-first DAW. Every capability is a **command** in one registry; the
CLI, the MCP server and the GUI are three front-ends over that same registry. A human
can do everything an agent can (and vice-versa), and both see each other's edits live.

This document is the contract. If code and this document disagree, fix one of them in
the same change.

## 1. Design principles

1. **One command registry.** No feature exists only in the GUI. GUI gestures call
   commands; so do the CLI and MCP. Undo, logging and validation live in one place.
2. **Token-efficient I/O.** Short stable ids (`t1`, `c4`, `p2`), compact note notation,
   terse results, errors that carry a `hint`. Never make an agent read what it did not
   ask for.
3. **Text project format.** A project is a directory with a diffable `project.json`, made for
   Git; audio lives outside it (section 6). Agents may edit it directly and call
   `project.reload`.
4. **Agents cannot hear.** Rendering returns measurements (peak, RMS, LUFS, silence,
   clipping, per-track levels) and can emit ASCII piano rolls and PNG spectrograms.
5. **Deterministic and headless.** Everything works with no window and no audio
   device. Offline render of the same project gives the same result.
6. **Beats are the time unit.** All musical positions are `double` quarter-note beats
   from project start (beat 0). Seconds only appear in audio-file offsets and reports.

## 2. Processes

| Binary | Subsystem | Role |
|---|---|---|
| `maxdaw-host.exe` | GUI | Owns the session, audio engine, plugins, RPC server, and the (optional) window. Started by a client with `[--headless] [--instance <name>] [--project <dir>]` (`host.showWindow` opens the window later on the same host and project), or by a human with a project folder, its `project.json` or nothing ("Opening a project for the human" below). Ships as `MaxDaw-App.exe` too. With `--live` it opens the window of MaxDaw Live and is nothing of a host (section 12). |
| `maxdaw.exe` | console | Thin client. CLI front-end and `maxdaw mcp` stdio MCP server. Links only `maxdaw_core`. Starts fast. Auto-starts the host when none is running. |
| `maxdaw-open.exe` | GUI | The launcher: every save copies it into the project folder as `Open in MaxDaw.exe`, so it must sit next to `maxdaw-host.exe`. Plain Win32, about 240 KB, links nothing of MaxDaw or JUCE. |

One host = one open project. The host writes a discovery file
`<data>/instances/<instance>.json` = `{ "pid", "port", "token", "version", "startedAt" }`
(`<instance>` defaults to `default`; override with `--instance` / `MAXDAW_INSTANCE`).
`startedAt` is the creation time of process `pid`, so a pid the OS has since given to
another program is recognised as stale. The file is deleted on clean exit; clients treat
a dead process as "not running", and a file nothing answers for (the port is refused, the
token is refused, or the process is gone) is removed by the client that finds out (only if
it still names that pid and token) so the next start is not blocked. A live host that takes
the connection but does not answer in time keeps its file: the client fails with
`E_CONNECTION` "running but not responding" and starts no second host.
One host per instance is enforced by a named inter-process lock (`instanceLockName`); a
host that loses the race exits with code 3 and its client waits for the winner's file. The
name of the lock has the data directory as it was written, so a host that gets it still gives
way to one that the files of the instance name (`takeInstance`).
The winner writes `<data>/instances/<instance>.starting` = `{ "pid", "startedAt" }` right
after taking the lock and removes it once its discovery file is out (or it fails): while
that marker names a live process, a client whose host lost the race waits for it as long as
for its own (`startTimeoutMs`, 30 s), so loading a big project does not fail the race;
without it the client retries for 5 s only.
A host also writes `<data>/instances/<instance>.project` = `{ "pid", "startedAt", "dir",
"name", "opened" }`, the project it has open, before it begins to load it. `opened` counts the
projects that took each other's place in it (`Session::projectNumber`): the MCP server compares it
between two calls and refuses to go on in another one. The file of a saved project stays when the host
ends, to say where it was saved last; without its process it counts for nothing else. `maxdaw host list` and
`host.list` read these files (`[{instance, pid, project, dir, version}]`), so nobody has to ask
every host. An agent's `project.open` of a project that another host has open, or is starting with,
is `E_STATE` and names that instance. A host that does not answer does not count. `discard=true`
opens it all the same; the result then names the others (`alsoOpenIn`).

`<data>` is the per-user data root `<home>/.maxdaw` (`%USERPROFILE%\.maxdaw` on Windows):
`instances/`, `plugin-cache.json`, `instruments/`, `settings.json` (`mediaRoot` and
`formerMediaRoots`, section 6) and `apps.txt` (the MaxDaw programs that ran on this computer;
the launcher starts the first that is still there). It is deliberately not under
`%APPDATA%`, which Windows redirects per packaged (MSIX) app, so an agent running inside
such an app and a host started from a normal shell would never find each other.
`MAXDAW_DATA_DIR` replaces the data root (tests use it to stay away from the user's hosts
and data); a host and its clients must use the same one. A relative value is relative to
the current directory, and is made absolute in the environment before a client starts a
host (`exportAbsoluteDirectories`), since the host runs in another directory. The live folder
`<home>/.maxdaw/live` does not follow it: hosts with data roots of their own meet there (section 12).

The CLI starts the host detached with the data root as its working directory: the host
outlives the client and must not sit in (and on Windows lock) the caller's directory.
Consequently **paths sent to the host must be absolute** (see `schema::path` in section 5).

### Opening a project for the human

A double-click on `Open in MaxDaw.exe`, a folder dropped on `MaxDaw-App.exe` and `maxdaw open
<folder>` all end in `openForHuman` (`host/OpenRequest.h`). Nobody's open work is replaced and
a project is never open twice:

1. a host of this data root has the project open: its window comes to the front;
2. else the instance asked for (`default`) is not running: this process becomes it;
3. else it runs but is unused (never saved, no change, no track): it opens the project;
4. else this process becomes a new instance named after the project (`Song-63474b`, always the
   same for the same folder).

A per-project lock (`projectLockName`) lets one process at a time look, and hosts that are
starting or loading are waited for, so impatient double-clicks end in one window. Errors reach
the human as message boxes, and `maxdaw open` as JSON.

**Whose project is open.** While the window is on screen, the project in it is the human's from
the moment they did something there: started or showed the window (also from outside, as above),
opened or created a project in it, or edited, saved, played or recorded it. It ends when the window
is closed. An
untouched empty project (no folder, no track, no change) is nobody's: an agent may put another one
in its place, which is then the human's to go on with. The host keeps this in
`Session::heldByHuman` (`HostApplication::humanActed`).

While it is the human's, agents work in it freely (edit, save, render), but do not take it away.
For them `project.new`, `project.open` of another folder and `host.quit` are `E_STATE` unless
`discard=true`, saved or not; the error says when there are unsaved changes, and a result that
dropped some has `discardedUnsavedChanges: true`. `host.hideWindow` always is `E_STATE`, and so is
`project.save --dir` to another folder: the copy would take its place. `project.open` of the project
that is open joins the human instead of loading it again (`alreadyOpen: true`). No hint of these
errors may lead to a second host on the same project. The ways out they name are an instance of
one's own (over MCP the `instance` of `maxdaw_run`) and asking the human to save and close the
window (`core/commands/HumansProject.h`).

**The launcher trusts nothing in the project folder**, which may be a clone of a stranger's
repository. It starts the first program that exists of: `apps.txt` of the data root, `apps.txt`
of the default data root (unless `MAXDAW_DATA_DIR` is set), and `app=` in the project's
`.maxdaw/open.ini`. That file (`app=`, `data=`, `seal=`) counts only when its seal, made with
the user's own Windows key (DPAPI), opens on this computer: a hand-written one has no effect.
Only `maxdaw-host.exe` and `MaxDaw-App.exe` outside the project folder are ever started, and
DLLs load from System32 only. A host the human opened goes first in `apps.txt`; one an agent
started is only appended, so agents do not decide which MaxDaw opens the human's projects.

### RPC

Newline-delimited JSON-RPC 2.0 over TCP on `127.0.0.1:<port>` (ephemeral port).
First message from the client must be `{"jsonrpc":"2.0","id":0,"method":"auth","params":{"token":"..."}}`,
optionally with `"client": {"name": "claude-code", "kind": "agent"}` (kind `agent` or `human`):
the caller identity every command on that connection runs with (`CommandContext::caller`,
section 11). Without it the connection is `{agent, "agent"}`.
Then `method` = command name, `params` = object. Errors use
`{"code": <int>, "message": "...", "data": {"code": "E_NOT_FOUND", "hint": "..."}}`.
A special method `batch` takes `{"commands":[{"cmd","params"}...], "atomic":true}` and
runs them as one undo step, returning an array of results; with `atomic` any failure
rolls back all of them. (`batch` is registered as an ordinary command, so every
front-end gets it; with `atomic:false` a failed entry is `{"error":{...}}` in the array.)
A request without `id` is a notification: executed, no response. An `id` must be a string,
a number or null; any other is never echoed (`Invalid Request`, id null).

**Limits.** Any local process can connect; the token is the only gate. Before `auth` a
connection may send one line of at most 64 KiB and must authenticate within 10 s, or it is
closed. At most 128 connections are served at once (more are closed on accept). A request
nested more than 64 levels deep is refused before it is parsed (`Invalid Request`, id null;
the connection is closed when it is not authenticated). After `auth` a line may be up to
512 MiB. A connection whose thread runs out of memory is dropped alone; the host goes on.

**Progress.** While a long command runs (`render`, `analyze`, `plugin.scan`,
`selftest.plugins`), the host may send notifications about it on the same connection,
before the response: `{"jsonrpc":"2.0","method":"progress","params":{"id":<request id>,
"fraction":0.42,"message":"rendering 12 of 90 s"}}` (`fraction` 0..1 of the whole job).
A command reports through `CommandContext::progress(fraction, message)`; the server sends
at most one notification per 100 ms per request (the first one, and the one reaching 1,
always), gives up on a client that does not read within a second, and sends nothing for
a request without `id` or after the response. The notifications have no `id` of their
own, so a client that only waits for its response line (every client before this)
skips them. `RpcClient::call(..., onProgress)` hands them to a callback. The CLI prints
them on stderr, as one line rewritten in place when stderr is a terminal, or as JSON
lines `{"progress","message"}` (at most one a second) with `--progress` (stdout stays the result alone); the
MCP server turns them into `notifications/progress` when the `tools/call` carried
`_meta.progressToken`. The window does not depend on them: it polls
`RenderService::exportStatus`, so it shows every export, whoever started it (section 8).

**What the human says.** The other notification, sent the same way right before a response or an
error: `{"jsonrpc":"2.0","method":"human","params":{"id":<request id>,"messages":[{"id":"m3",
"text":"...","about"?,"stop"?,"hold"?,"comment"?,"instance"?,"by"?,"readElsewhere"?}],"hint":"..."}}`.
`instance` comes with `comment`, `by` only with the words of another agent. It has nothing to do with
the command it comes with (section 12). A command's host side sends one with `notifyRpcCaller`;
`RpcClient::onHumanMessage` receives it. The CLI prints `{"human":{"messages","hint"}}` as one line on
stderr, the MCP server adds a text item to the tool result.

## 3. Source layout

```
CMakeLists.txt            top-level; fetches JUCE + nlohmann_json + Catch2 (+ FST for VST2) into .deps/
cmake/                    MaxDawDependencies.cmake (pinned versions), MaxDawTargets.cmake (helpers)
scripts/build.ps1         configure+build with VS2022 toolchain (see docs/DEVELOPING.md)
scripts/test.ps1          run the tests through CTest
scripts/gen-docs.ps1      regenerate docs/COMMANDS.md from the built host
scripts/package.ps1, release-notes.ps1   release zip and notes (see CONTRIBUTING.md)
src/core/                 lib maxdaw_core   (juce_core, juce_audio_basics, juce_events, nlohmann_json)
  util/                   text, files, app data paths and settings, drives, Git, child and detached
                          processes, verified file moves
  model/                  Project structs, JSON (de)serialisation, validation
  notation/               compact note notation parser/printer
  music/                  music theory and the clip/note operations shared by commands
  session/                Session: project + undo + change broadcast + load/save + comment feed;
                          MediaFolder (where audio lives), ProjectFolder and OpenInfo (.gitignore, launcher)
  commands/               CommandRegistry + all model-only commands (<Family>Commands.cpp)
    services/             one header per engine-facing interface (PluginService.h, ...)
  midi/                   Standard MIDI File import/export
  rpc/                    protocol, RpcServer, RpcClient, instance discovery, RunningHost
  live/                   MaxDaw Live (section 12): the live folder, HostLink (a host's side of it),
                          activity in words, messages, copies of recordings, LiveReader, families of
                          instruments
src/engine/               lib maxdaw_engine (juce_audio_processors, _devices, _formats, _utils, _dsp)
  Engine.h, EngineModules.h   the frame: owns one object per module, built by its factory
  plugins/                PluginHost: scan, cache, instantiate, state, params, editors,
                          instrument library, self-test  (PluginModule.cpp)
  graph/                  PlaybackGraph: immutable compiled snapshot of the project
  devices/                built-in instruments and effects (no third-party needed)
  io/                     DeviceHub, Transport, Recorder  (DeviceModule.cpp, TransportModule.cpp)
  render/                 offline renderer + analysis (levels, LUFS, spectrogram) and the export's
                          files (ExportFiles)  (RenderModule.cpp)
  commands/               engine commands (<Family>Commands.cpp: plugin.*, transport.*, render, device.*, ...)
src/ui/                   lib maxdaw_ui     (juce_gui_basics, juce_gui_extra)
  arrange/, pianoroll/, mixer/, transport/, comments/, dialogs/   the window's parts
  ExportOverlay           the card that covers the window while an export runs
  live/                   the window of MaxDaw Live: a process of its own, no Shell and no engine
  util/                   Shell, CommandRunner, EngineMonitor, UiState, TaskbarProgress, look and feel
  commands/               ui.* commands (registerUiCommands, called by the host)
src/host/                 exe maxdaw-host (OpenRequest: which host shows a project; Splash)
src/launcher/             exe maxdaw-open ("Open in MaxDaw.exe")
src/cli/                  exe maxdaw (CLI; mcp/ is the MCP server; LiveClient runs live.* without a host)
tests/                    Catch2 tests: tests/core, tests/engine, tests/ui, tests/e2e
docs/                     ARCHITECTURE.md (this contract), COMMANDS.md (generated), AGENT-GUIDE.md,
                          COLLABORATION.md, MCP.md, DEVELOPING.md
AGENTS.md                 the entry point for every agent (CLAUDE.md, GEMINI.md, ... point to it)
```

Each module directory has its own `CMakeLists.txt` that globs its sources with
`CONFIGURE_DEPENDS`, so adding a file never requires a CMake edit.

**No central lists.** Parallel contributors must not have to edit the same file to plug
something in:

* Command families register by file name. `src/core/commands/<Family>Commands.cpp` defines
  `void register<Family>Commands(CommandRegistry&)`; `src/engine/commands/<Family>Commands.cpp`
  defines `void register<Family>Commands(CommandRegistry&, Engine&)`. CMake
  (`maxdaw_generate_command_list`) globs those files and generates the function that
  declares and calls each one (`registerCoreCommands`, and the one behind
  `Engine::registerCommands`). Static self-registration is not used: these are static
  libraries, and the linker drops objects nothing refers to.
* Each engine module is created by its own factory, defined in the module's directory and
  declared in `engine/EngineModules.h`: `createPluginModule` (`plugins/PluginModule.cpp`),
  `createDeviceModule` (`io/DeviceModule.cpp`), `createTransportModule`
  (`io/TransportModule.cpp`), `createRenderModule` (`render/RenderModule.cpp`). A factory
  that returns `nullptr` means "not built into this host" (`engine.status` reports it).
  `Engine.h/.cpp` never need editing.
* Each engine-facing interface has its own header under `core/commands/services/`.

Dependency direction (never the reverse): `core <- engine <- ui <- host`, `core <- cli`.
Headers are included from the `src` root: `#include "core/model/Project.h"`.

JUCE modules are compiled once per build directory into two static libraries:
`maxdaw_juce_base` (juce_core, juce_audio_basics, juce_events — linked by `maxdaw.exe`
and the core tests) and `maxdaw_juce_full` (those plus all audio and GUI modules —
linked through `maxdaw_engine`). An executable links exactly one of them (`maxdaw-open`: none);
`maxdaw_core` itself only uses the base modules' headers.

## 4. Threading

* **Main (message) thread**: owns the `Session`. Every command runs here unless its
  spec says `thread = Worker`. The RPC server reads on its own threads and marshals.
* **Worker commands** (`render`, `analyze`, `plugin.scan`, `plugin.screenshot`,
  `selftest.plugins`, `comment.wait`, `media.*`, `version.*`, `project.prepare`,
  `project.snapshot`, `live.*`, `ui.showDialog`): over RPC they run on the connection's thread so the UI stays live, and may report progress
  (`CommandContext::progress`, section 2) from any thread. Rules, enforced where possible:
  * they read the model only through `Session::snapshotOnMainThread()` (a consistent copy);
  * they can never be `mutates` (`CommandRegistry::add` throws). To change the project, a
    worker finishes its slow part and then runs a separate Main command:
    `session.callOnMainThread([&] { result = registry.run(context, "clip.addAudio", params); });`
  * they cannot run inside `batch` (`E_STATE`): a batch is one transaction on the main thread;
  * called through `CommandRegistry::run` directly they run on the caller's thread, so the
    GUI starts them from a background thread, never from a mouse handler
    (`CommandRunner::runAsync` and `queryAsync`; `CommandRunner::work` tells how far one is).
* **Exports** take turns on their own threads. `RenderService::exportStatus`, `waitingExports`,
  `endedExports` and `cancelExport` may be called from any thread at any rate; `render.status`
  and `render.cancel` answer while a render runs. A host that ends calls `RenderService::shutDown`
  first: exports and analyses, running or waiting, then stop within moments with `E_CANCELLED`, since
  joining the RPC threads they run on would wait for them.
* **MaxDaw Live** in a host (section 12) has a thread that writes the live folder and one that writes
  copies of recordings. Neither ever waits for the message thread, which a loading plugin can hold for
  half a minute; what they need from it is copied there twice a second and at a change of project.
* **Audio thread**: reads only a `PlaybackGraph` snapshot, swapped in atomically by
  the main thread after each edit. It never locks, allocates or touches the model.
  Plugin instances outlive snapshots; they are owned by `PluginHost`.

## 5. Core contracts (namespace `maxdaw`)

```cpp
using json = nlohmann::json;

struct CommandError : std::runtime_error {      // thrown by handlers
  std::string code;   // "E_NOT_FOUND", "E_INVALID", "E_STATE", "E_IO", "E_PLUGIN", "E_UNSUPPORTED",
                      // plus "E_INTERNAL" (bug), and client-side "E_USAGE", "E_CONNECTION", "E_UNAUTHORIZED",
                      // "E_TIMEOUT" (the client stopped waiting; the host may still finish),
                      // and "E_CANCELLED" (stopped on request: render.cancel)
  std::string hint;   // one actionable sentence, may be empty
};

enum class CommandThread { Main, Worker };

struct CommandSpec {
  std::string name;        // "track.add" — lowerCamel segments separated by dots
  std::string summary;     // one line, <= 80 chars, shown in listings
  std::string details;     // optional longer help
  json params;             // JSON Schema (type: object) — also drives CLI flags + MCP
  bool mutates = false;    // changes the project (creates an undo step)
  CommandThread thread = CommandThread::Main;
  bool allowInBatch = true;     // false: project.new/open/save/reload/undo/redo, host.quit, batch, ...
  bool lockedByExport = false;  // refused while an export runs; always true for `mutates` (section 8)
  std::vector<std::string> examples;  // CLI lines
};

class CommandContext;      // gives access to Session and (when present) engine services
using CommandFn = std::function<json(CommandContext&, const json& params)>;

class CommandRegistry {
 public:
  void add(CommandSpec, CommandFn);
  const CommandSpec* find(std::string_view) const;
  std::vector<const CommandSpec*> list(std::string_view prefix = {}) const;
  json run(CommandContext&, std::string_view name, const json& params) const;  // validates params against schema
  json runBatch(CommandContext&, const json& commands, bool atomic) const;
};
```

`CommandRegistry::run` validates `params` against the schema (required keys, types, enums,
unknown keys rejected with a "did you mean" hint) before calling the handler, refuses a
`lockedByExport` command while an export runs, wraps a mutating command in one `Session`
transaction, and converts exceptions to `CommandError`. `CommandRegistry::add` throws
`std::logic_error` (at startup, and in the tests) for a malformed spec, a duplicate name, a
spec that is both `Worker` and `mutates`, and a top-level param with a reserved name
(below).

Schema rules every command follows (`core/commands/Schema.h`):

* **Paths**: a param that names a file or directory is declared with `schema::path(...)`
  (`"type": "string", "format": "path"`). The CLI and the MCP server make a relative value
  absolute against *their* working directory before sending (`schema::absolutizePaths`);
  the host rejects a relative one with `E_INVALID`.
* **Reserved param names**: `json`, `pretty`, `text`, `instance`, `timeout`, `help`,
  `autostart`, `noAutostart`, `as`, `progress` (the CLI consumes those flags anywhere on the line) and
  `gesture` (next point). `schema::kReservedParamNames` is the list. (This is why the
  comment commands take their text as `message`.)
* **Aliases**: an object schema may carry `"aliases": {"alias": "param"}` (`schema::addAlias`).
  `schema::validate` renames an alias to its param before checking (both names with
  different values is `E_INVALID`), the CLI's flag parser resolves it, and help and
  docs/COMMANDS.md list it next to the param. `CommandRegistry::add` gives each command
  the alias of its group's object kind (track, clip, comment, marker, send; `slot` for
  plugin.* and fx.*): a required `id` answers to the kind (`track.set --track t1`), and a
  required kind param answers to `id` (`clip.get --id c3`). A name that is both a param
  and an alias is a `std::logic_error` at registration.
* **`gesture`**: every command accepts the extra string param `gesture`. Consecutive
  outermost calls with the same key share ONE undo step: a fader, clip or note drag that
  issues `track.set` per mouse move passes one fresh key for the whole drag and is undone
  with a single Ctrl+Z. Listeners are still notified on every call. A step with another
  key or none, and any undo/redo, ends the run. It is removed before validation.

`runBatch` checks every entry before running anything: unknown commands (`E_NOT_FOUND`),
Worker commands and `allowInBatch = false` commands (`E_STATE`). An atomic batch keeps no
savepoint per command (the transaction's own snapshot gives all-or-nothing); a non-atomic
one keeps one per command so a failure undoes only itself.

```cpp
class Session {
 public:
  const Project& project() const;
  // All mutation goes through a transaction; nested calls join the outer one.
  void transact(std::string_view label, const std::function<void(Project&)>&);
  bool undo(); bool redo();
  class MergeScope;        // gesture coalescing: same key as the top undo step = same step
  class NoSavepointScope;  // nested transactions without savepoints (atomic batch)
  // newProject/load/save/reloadFromDisk, isDirty, heldByHuman, project directory
  // save(dir, {overwrite, allowMissing}); mediaHome(), mediaDirectory(), resolvePath(), storeAudio()
  std::shared_ptr<const Project> snapshotOnMainThread() const;  // for Worker commands
  struct Listener {
    virtual void projectChanged(const ChangeSet&, const Project& before) = 0;
    virtual void projectWillLoad(const std::filesystem::path& directory) {}    // before anything changes
    virtual void projectLoadFailed(const std::filesystem::path& directory) {}  // the session is as it was
  };
  void addListener(Listener*); void removeListener(Listener*);
};
```

`ChangeSet` says what changed coarsely (`reset`, `structure`, `tracks{ids}`, `clips{ids}`,
`slots{ids}`, `tempo`, `settings`, `transport`, `comments`, `transportOnly()`, `audible()`)
so the engine can recompile and the UI can repaint only what is needed. `comments` is set
when `Project::comments` changed; `audible()` is true when anything that affects the sound
changed (everything except transport and comments), so the engine can skip a recompile
for a comment-only change. `slots` lists plugin slots that were
added, removed, moved to another owner or changed, which is what `PluginHost` needs to
create and destroy instances; listeners also get the project as it was (`before`). It is
computed by diffing the project before and after a transaction; commands never fill it
in. A transaction that leaves the project invalid (`validateProject`) is rolled back.
Inside a `mutates` command the handler edits through `CommandContext::edit()`. Undo is
snapshot-based (copy of `Project` per step, capped); each step records who made it
(`Session::ActorScope`, opened by `CommandRegistry::run` with the caller's name;
`project.history` shows it as `by`). Comments are outside undo: see section 11.

Session guarantees:

* **Listeners must not throw.** They run after the edit is committed; an exception is
  caught and logged, the other listeners are still told and the command still succeeds.
  Engine failures are reported through engine state or the command's result.
* **Ids are never reused.** `Project::nextId` only grows within a session: a rollback,
  undo, redo or reload restores the model but keeps the highest counter seen, so a stale
  id gets `E_NOT_FOUND` instead of silently naming a different object.
* **`dirty` means "differs from disk".** It is tied to the history position: undoing back
  to the saved state clears it, and `project.reload` leaves the project clean. Comments
  count too: the project is dirty while its comments differ from the saved ones.
* **Nobody's work on disk is overwritten.** The session remembers what it last read or wrote;
  when `project.json` or a plugin's state file was changed since by something else (Git,
  another host, an editor), saving fails with `E_STATE` and writes nothing. `project.reload`
  takes over what is there, plugin sounds included (undo does not bring those back);
  `overwrite=true` replaces it. Saving into a folder that holds another project needs it too.

Engine services are reached through an abstract interface declared in **core**
(`core/commands/Services.h`) and implemented in **engine**, so core never includes
engine headers:

```cpp
struct EngineServices {            // nullptr in pure-core tests
  virtual ~EngineServices() = default;
  virtual PluginService* plugins() = 0;      // each may return nullptr when that
  virtual TransportService* transport() = 0; // part of the engine is unavailable
  virtual RenderService* renderer() = 0;
  virtual DeviceService* devices() = 0;
};
```

`TransportService` is what the transport bar and the mixer use without engine headers:
`play() / record() / stop()`, `isPlaying() / isRecording()`, `positionBeats()` (polled for
the playhead), a `Listener { transportChanged() }` for state changes and jumps, and
`meterLevels()` for polled peak/RMS meters. Loop on/off, the loop region and the tempo are
project state changed through commands; the transport has no setters for them.

`RenderService` describes exports (`ExportStatus`: `id`, `active`, `fraction`, `message`,
`file`, who asked, `ref`, `outcome`, `result`): `exportStatus()` is the one that runs, else
the last; `waitingExports()` those queued; `endedExports(afterId)` the last few that ended, so
a poller misses none; `cancelExport(id)` stops one, running or waiting. `startBeat`, `endBeat` and
`beat` say what the running one renders and where it is. A `RenderMonitor` (`setMonitor`) gets the mix
of every export block by block as it leaves the master, before `normalize`, on the rendering thread:
it must be quick and never throw. `isBusy()` is true while an export or an analysis uses the plugins,
and `PluginService::settlingSec()` above 0 while a sample player is still loading.

## 6. Project model

A project is a directory made to be a Git repository, or to be inside one. The big files are
in the **media folder**, on whatever drive the human chose for this computer:

```
MySong/                         in Git:
  project.json
  plugin-state/<slotId>.bin       opaque plugin state, referenced from project.json
  .gitignore, .gitattributes      written once when missing, never touched again
                                ignored by Git, of this computer:
  Open in MaxDaw.exe              the launcher (section 2), refreshed when it differs
  .maxdaw/                        open.ini for the launcher, media.json (below); hidden

<media root>/<media id>/
  audio/                        imported and recorded audio
  renders/                      exports
  history/                      older exports (render keepPrevious)
  maxdaw-media.json             the project folder this one belongs to
```

Without a media root, `audio/`, `renders/` and `history/` are in the project folder, where
`.gitignore` keeps them (and stray `*.wav`, `*.flac`, ...) out of Git. `project.prepare` writes
what a folder made before is missing, without opening the project.

`project.json` (version 1). The writer pretty-prints objects but keeps arrays of
numbers on one line, so each note is one diffable line.

```jsonc
{
  "format": "maxdaw-project", "version": 1,
  "name": "My Song",
  "sampleRate": 48000,
  "key": "D minor",                         // free-text hint for agents, optional
  "media": "MySong-3fa2c1",                 // name of its folder below the media root, there or not; from the first save on
  "tempo":   [{"beat": 0, "bpm": 120}],
  "timeSig": [{"beat": 0, "num": 4, "den": 4}],
  "loop": {"start": 0, "end": 16, "enabled": false},
  "markers": [{"id": "m1", "beat": 0, "name": "Intro", "length": 16}],
  "master": {"volumeDb": 0, "fx": []},
  "tracks": [{
    "id": "t1", "name": "Piano", "color": "#4F9DDE",
    "volumeDb": 0, "pan": 0, "mute": false, "solo": false, "arm": false,
    "output": "master",                     // "master" or another track id (bus)
    "sends": [{"id": "s1", "to": "t5", "gainDb": -6, "pre": false}],
    "instrument": {"id": "p1", "plugin": "builtin:synth", "bypass": false,
                   "state": "plugin-state/p1.bin", "preset": "Warm Pad",
                   "outputs": [{"output": 2, "to": "t6"}]},   // optional: extra outputs on other tracks
    "fx": [{"id": "p2", "plugin": "vst3:Solid EQ", "bypass": false, "state": "plugin-state/p2.bin",
            "sidechain": "t3"}],            // optional: the track that drives its sidechain input
    "automation": [{"id": "a1", "target": "volume", "points": [[0, -6], [16, 0]]}],
    "clips": [{
      "id": "c1", "type": "midi", "name": "Verse", "start": 0, "length": 16,
      "notes": [[0, 1, 60, 96], [1, 1, 64, 90]],      // [startBeat(in clip), durBeats, pitch, velocity]
      "cc":    [[0, 64, 127]],                        // [beat, controller, value]
      "bend":  [[0, 0]]                               // [beat, -8192..8191]
    }, {
      "id": "c2", "type": "audio", "name": "Vox", "start": 16, "length": 8,
      "file": "audio/vox.wav", "offsetSec": 0, "gainDb": 0, "fadeIn": 0, "fadeOut": 0
    }]
  }],
  "comments": [{                            // written only when there are any (section 11)
    "id": "n9",
    "anchor": {"track": "t1", "clip": "c1", "start": 4, "end": 8, "pitchLow": 36, "pitchHigh": 38},
    "label": "Piano (t1) · clip Verse (c1) · bar 2 · notes C2-D2",
    "text": "fill mais agressivo", "author": "Felipe", "authorKind": "human",
    "assignee": "agent", "status": "open", "tags": ["arrangement"],
    "createdAt": "2026-12-20T18:04:05Z", "updatedAt": "2026-12-20T18:04:05Z",
    "replies": [{"author": "claude-code", "authorKind": "agent", "at": "...", "text": "..."}],
    "resolution": "...", "resolvedBy": "claude-code"   // when status is done / wontdo
  }],
  "nextId": 12                              // single counter shared by all id prefixes
}
```

Rules: ids are `<prefix><n>` with prefixes `t` track, `c` clip, `p` plugin slot,
`s` send, `a` automation lane, `m` marker, `n` comment (note); ids are never reused (the counter never goes
back, not even on undo or a failed command, so gaps are normal). Any track can hold
MIDI and audio clips and can act as a bus (`output` routing must be acyclic). Unknown
JSON keys are preserved on load/save round-trips where practical and never fatal.
Plugin ids are `builtin:<name>`, `vst3:<name>` or `vst2:<name>`; `<name>` is the scan
name, disambiguated with `#<uid>` only when two plugins share a name.

### The media folder

`core/session/MediaFolder.h` has the full reasoning. The **root** is one setting for every
project on a computer: `MAXDAW_MEDIA_DIR` (an existing folder; wins), else `mediaRoot` in
`<data>/settings.json` (`media.set`). `project.json` holds only the **media id** and paths such
as `audio/vox.wav`, so the same file works on every computer. The id is drawn at the first save,
also without a root: two computers that choose one later then agree on it. For a song that is in Git
from before there were ids it is made from the commit that brought it, so every clone draws the same.

* **Whose folder.** The id (folder name + random suffix) is the song's identity and travels in
  Git, so one computer can have several folders with it: an Explorer copy, a second clone or
  worktree. The marker `maxdaw-media.json` names the owner: its path, and the number NTFS gave
  its folder, which stays through a rename or a move on the drive and is new in a copy. A project
  that finds another live owner there is a copy: it gets `<id>-2`, remembered in its
  `.maxdaw/media.json`; its `project.json` goes on saying `<id>`. When the owner is nowhere, the
  next project that opens the song takes the folder over, and the marker says from whom and when
  (`from`, `takenOver`), since that project may only have moved to another drive: of the files
  that were there by then, `media.move` copies what this project does not use and leaves it there
  too, and on the way back into the project folder, where the other one would find nothing, all
  of them. Later files are the new owner's. An id that a merge brings replaces the earlier one,
  whose folder stays the project's own. A project without an id takes the one of the same folder in
  another worktree of its repository, so that a merge finds the same line on both sides.
* **Lookup**: the project's own places first (its media folder, the project folder, its folders
  below former roots and under earlier ids), then borrowed ones, which are only read: the
  projects it was copied from (`project.save --dir` counts), then every other folder of the song
  (`<id>`, `<id>-N`) below the present and former roots, then the same project folder in the other
  worktrees of its repository (`otherWorkTrees` in `core/util/Git.h` reads them from `.git`),
  because a Git merge brings the clips of a worktree and not their audio. `project.save` (up to
  200 MB: it runs on the message thread) or `media.move` copies what is used. Changing the root
  therefore silences nothing, and a project never plays another one's file while it has one of
  that name. Clones that keep their audio in the project folders do not know each other: there it
  has to be copied by hand.
* **Names.** `audio/vox.wav` has to mean one recording for everybody who gets the `project.json`.
  When somebody else could use the name (the project is in a Git repository, the song has other
  folders here, a former root is not connected), `Session::storeAudio` adds a content hash:
  `audio/vox-3fa2c1.wav`.
* **Samplers** keep full paths. In the saved state of a built-in one, `own` also has the name that
  a file or folder in one of the project's places has there (`audio/kick.wav`); the sampler does
  not know that key, the `Session` adds it when it saves. That name is looked up in the project's places
  before the path is used, as with clips: in a renamed project folder (another song may be in the old
  one by now), in a copy, after `version.restore`, on another computer. Only a path into one of the
  project's own places counts before it, and no name is saved that is another file by now: the
  sampler plays the very file that was chosen, or none. A state without it, whose path
  leads nowhere, plays the file of the same name from `audio/`, `renders/` or `history/` on, but only
  when its path led into a folder of this
  song (one of the places, or one named `<id>`, `<id>-N`, an earlier id, or like the project
  folder): any other path may come back with its drive, and stays. Opening writes nothing, nor
  does a save while only the path is another one here; a state without `own` gets it and keeps its
  path, so that all clones write the same bytes. In a linked worktree a sampler goes on playing the file of the main one, from its
  media folder too, and its state file stays as it is until somebody changes the sound: Git cannot
  merge two of them.
* **What is not there** plays as silence. `Session::missingSounds` names it, in one line for the
  recordings, one for files that clips name by their full path and one per built-in sampler: `project.open`, `project.reload` (`warnings`) and
  `version.restore` (`warning`) return it.
* **`media.move`** copies, compares byte for byte, renames into place, switches the engine over,
  and only then deletes the originals; interrupted at any point nothing is lost, and running
  it again goes on. Built-in samplers follow a moved file; third-party samplers keep full paths
  MaxDaw cannot see.
* **A root that is not there** (drive unplugged): the project opens and saves, its audio is
  silent, and whatever writes audio fails with `E_IO` instead of falling back to another disk.
* **Recommendation** (`media.info`): an SSD on another physical disk than the project with at
  least 20 GB free, else the SSD with most room, else a hard disk. It only recommends; the
  human chooses.

### Versions

`version.save` saves the project, then commits `project.json`, `plugin-state/`, `.gitignore`
and `.gitattributes` of the project folder and nothing else, on the branch that is checked out.
A repository is created in the folder when none is around it, or when the one around it ignores
it; in a larger repository (a collection of songs) other work stays as it is, staged or not,
and `version.list` shows only commits that changed this project folder; when it was renamed in the
repository, `formerFolder` names where the older ones are (the folder there is gone from the disk, has the
same media id, and was not there together with this one, as a deleted copy was). One version at a time per repository: hosts that save songs of one take turns. An agent's commit has the
author `<name> <name@maxdaw.local>`, a human's the Git identity of the computer. Nothing is
ever pushed. `version.restore` first commits the present state when it differs, puts the files
back, opens them with a fresh undo history and commits the result; it keeps the present media
id and never lowers the id counter.

**A repository may come from a stranger** (`core/util/Git.h`): no hooks run, not even the
user's global ones, no filters but Git LFS, no external diffs, and commits are not signed. A
file of the project that the attributes give such a filter (git-crypt, say) is never committed or
restored without it: `version.save` and `version.restore` fail with `E_STATE` before anything is
written, unless the user has set the filter up for all repositories. When the configuration names a program that cannot be kept from running, or Git is missing or too
old, the command fails instead (`E_STATE`, `E_UNSUPPORTED`).

## 7. Note notation (agent I/O format, not the storage format)

Whitespace-separated tokens, read left to right with a cursor that starts at 0:

| Token | Meaning |
|---|---|
| `C4` `F#3` `Bb2` `60` | note (name, case-insensitive, or MIDI number; C4 = 60, range C-1..G9) at the cursor, then advance by its duration |
| `:q` suffix | duration: `w h q e s t` = 4, 2, 1, 0.5, 0.25, 0.125 beats; each `.` adds half; `3` suffix triplet (`e3`); `+` ties (`h+e`); or a number of beats (`:1.5`, `:2/3`). The `:` may be dropped before a letter (`C4q`). Sticky: omitted = previous (starts at `q`). |
| `!96` / `!mf` suffix | velocity 1-127 or `ppp pp p mp mf f ff fff`. Sticky (starts at 100). |
| `[C4 E4 G4]:h` | chord: all notes at the cursor, advance once; a member may carry its own velocity (`E4!60`) |
| `r:q` | rest |
| `@8` | move cursor to beat 8 (relative to clip start); `@+2` / `@-1` relative; `@b3` (`@b3+1.5`) the clip's bar 3 |
| `|` | advance cursor to the next bar line (no-op if already on one, one empty bar after another `|`); warns when the bar overflowed |
| `kick snare hh ohh phh crash ride tomh tomm toml tomf clap rim` | GM drum names (`music.drums` lists all) |
| `~` after a note or chord | do not advance (lets you layer voices) |
| `*N` after a note, chord or rest; `( ... )*N` | repeat it, or the group, N times |

Example: `C4:q!mf E4 G4 [C4 E4 G4]:h | r:q kick:e hh hh snare`

The full grammar (EBNF and rules) is `maxdaw help clip.write`, generated from
`core/notation`. The printer emits the same language, so the notation from `clip.get` (or
`clip.show --format notation`) can be edited and fed back to `clip.write`.

## 8. Engine

* `PluginHost` scans VST3 and VST2 into a cache at
  `<data>/plugin-cache.json`, out-of-process-safe (a crashing plugin is
  blacklisted, not fatal). It instantiates plugins, owns instances keyed by slot id,
  saves/restores opaque state, exposes parameters, and opens native editor windows.
* **VST2** (CMake option `MAXDAW_VST2`, default ON on Windows) is compiled against
  [FST](https://git.iem.at/zmoelnig/FST), a clean-room reimplementation of the VST2 interface
  headers (GPL-3.0-or-later), fetched into `.deps/fst-src` at a pinned tag
  (`MAXDAW_FST_TAG` in `cmake/MaxDawDependencies.cmake`; `MAXDAW_FST_URL` picks a mirror).
  `third_party/vst2-fst-shim` maps the `pluginterfaces/vst2.x/aeffect.h`/`aeffectx.h`
  includes JUCE expects onto FST and fixes the two structs JUCE needs with a fixed size;
  `JUCE_PLUGINHOST_VST=1` goes on the JUCE library. `-DMAXDAW_VST2_SDK_DIR=<folder holding
  Steinberg's pluginterfaces/vst2.x>` uses those headers instead (no FST fetch). The scan
  walks `VST_PATH`, `Program Files\VstPlugins`, `Program Files\Steinberg\VstPlugins`,
  `Common Files\VST2` and the extra paths, keeps DLLs whose headers export `VSTPluginMain`
  (or `main`) for x64, and names each plugin by what it calls itself (`Hype_x64.dll` is
  `vst2:Hype`; a shell's sub-plugins by their own names). A plugin installed as VST3 and
  VST2 is listed once, as VST3 (`plugin.list` hides the VST2 build unless `format=vst2` or
  `all=true`; `PluginInfo::vst3` links the two), and bare names resolve to the VST3 build.
  32-bit and other-processor VST2 files, and every VST2 file in a build with
  `MAXDAW_VST2=OFF`, are reported without loading them under
  `skipped: [{file, format, reason, vst3?}]`, `vst3` naming an installed VST3 version of the
  same plugin.
* **Play head**: every third-party plugin gets `PluginPlayHead` as its `AudioPlayHead`.
  `PlaybackGraph::process` publishes the block's position (sample, seconds, beat, bar
  start, tempo, signature, playing, loop) to it before running any processor; the value is
  thread-local, so concurrent renders and the audio device each see their own, and a thread
  that set none reads a stopped transport at 0 (120 bpm, 4/4). VST2 plugins need it:
  without a play head JUCE hands them uninitialised time info.
* **What changes reach the engine**: `ChangeSet::audible()` decides. Comments, markers and
  other inaudible edits neither recompile the playback graph nor synchronise plugin
  instances (a loop change does recompile: the loop is part of the graph).
* `PlaybackGraph` is compiled from the `Project`: per track, MIDI events merged from
  clips (pre-sorted, tempo-mapped to samples), audio clip readers, instrument, FX
  chain, gain/pan, automation, sends; tracks ordered topologically by routing.
* One `process(block)` function serves both realtime playback and offline render.
* **Plugin buses** (`PluginBuses`): a slot normally runs with its main buses only, in
  stereo. Two routes use the others, and both are project data on the slot:
  * `sidechain` (effects, `fx.setSidechain`): the source track's signal after its effects
    and before its fader, pan, mute and solo goes to the plugin's second input bus.
  * `outputs` (instruments, `plugin.setOutput`): output n (output bus n-1) is summed into
    another track's input, where audio sent to a bus arrives. It does not pass the
    instrument's own track, so that track's effects, fader and mute leave it alone. For
    solo it counts as routing: soloing either end keeps the other's part of it.
  Both are edges of the routing order, so a loop through one is refused like any other.
  `ProcessorPreparer` changes a plugin's bus layout, under the callback lock and with the
  plugin released (VST3 forbids it on an active one), before the graph that needs it is
  compiled; a graph that finds a plugin laid out differently from what it was compiled for
  skips it for the blocks until it is replaced. A bus the plugin refuses to open is left
  out with a warning (`transport.status`, `render`). A plugin that cannot change its buses
  (VST2 with several outputs, mono plugins) runs inside the `StereoAdapter`, which hands on
  the buses asked for. With no route a plugin runs exactly as if it had one bus.
* **Latency compensation** covers what plugins add on the way to the master: instrument,
  track FX and master FX latencies (as each plugin reports it; for an adapted mono plugin
  the `StereoAdapter` reports the plugin's own, following every change) are summed along
  each path and aligned with per-edge delays at every summing point (bus and master
  inputs, for track outputs, pre/post sends and plugin outputs alike) and at every sidechain
  input (the key meets the signal it acts on), so everything reaches the master
  together and the render file starts where the range starts (`latencyCompensatedSamples`). Not compensated:
  live MIDI monitoring (played through at once), the metronome, and bypassed slots (a
  bypassed plugin adds no delay; its latency counts again when it is re-enabled). A
  plugin that changes its latency is noticed (`PlaybackGraph::latencyChanged`, polled by
  the transport) and the graph is recompiled. `plugin.params` and `plugin.slots` show each
  slot's `latencySamples`, the number the graph uses.
* **`Track::extra["midiChannel"]`** (1..16, set by `midi.import`; 10 = GM drums) is the
  channel everything sent to the track's instrument uses: clip notes, CC and pitch bend,
  and also live input and auditions, which are re-channelled to it. Without it all of
  that goes out on channel 1 (live input keeps the channel it was played on). Export
  (`midi.export`) writes the track on that channel; `gmProgram` is kept alongside.
* **Recording** (`transport.record`): every enabled MIDI input is captured onto every track
  that was armed when recording started; the loop is ignored while recording (the
  transport runs on linearly), and `stop` adds ONE new MIDI clip per armed track for the
  take, all in a single undo step. Times are corrected for device and graph output latency.
* **Render settle policy**: sample players (BBC Symphony Orchestra, Kontakt, Komplete
  Kontrol, Essential Keyboards) report ready while they still stream samples in, and
  notes played before then are silent. `PluginInstances::readiness` gives each slot's
  time since load (or since its state was last replaced) and the time it needs: the slot's
  instrument-library entry `settleSec`, else the largest `settleSec` among library entries
  for that plugin, else a small table (BBC Symphony Orchestra 15 s; Kontakt, Komplete
  Kontrol, Essential Keyboards 12 s), else 12 s for any third-party instrument; built-in
  devices and effects need 0. Before an offline render the renderer processes silence in
  non-realtime mode, paced at real time, until every non-bypassed third-party instrument
  on a track with MIDI clips has had its time (at most 60 s), then 0.5 s more as fast as
  it goes; the wait is reported as `waitedSec` (also as progress, and in `plugin.slots`
  as `settlingSec` beforehand). `render --settleSec` replaces the per-plugin times for
  one call (0 = no wait). Realtime playback needs no policy: while the audio device runs
  the player processes every plugin of the graph whether or not the transport plays, so
  sample players finish loading on their own. A host that has only edited and rendered has
  not opened the device yet (`DeviceHub` opens it on the first `transport.play`/`record`,
  `midi.send`, `device.audio.set` or visible window), so there the offline policy is what
  lets them load.
* **Exports** (`render`): the default file is `renders/<project name>.<format>` in the media
  folder (a temporary folder for a project never saved); accents and spaces are kept. The
  folder, its permissions and the free space are checked before anything is rendered. Files are
  written as `.part` and put in place together at the end, or not at all: a cancelled
  (`E_CANCELLED`) or failed export leaves the old file as it was. `keepPrevious` moves the
  replaced file to `history/<name> YYYY-MM-DD HH-MM-SS.<ext>`, the time it was written. One export runs
  at a time and the others wait their turn; `analyze` takes a turn too but is no export.
* **The export lock.** While an export runs the project is locked for the human and for agents
  alike, so the file is exactly the project everybody sees and no plugin changes under it.
  `CommandRegistry::run` refuses every `mutates` command and every other `lockedByExport` one
  with `E_STATE`: replacing the project (`project.new/open/reload/undo/redo`,
  `version.restore`), `media.set/move`, what a plugin does or shows (`plugin.setParam/
  setProgram/loadState/showEditor/scan`), devices, `transport.play/seek/record`, `midi.send` and
  `host.quit`. Reading, comments, saving (`project.save`, `version.save`), `transport.stop`,
  `midi.panic`, the metronome and `ui.*` stay possible. Waiting locks nothing. A recording in
  progress when the export starts is stopped and its take kept; plugin windows take no input
  until it ends (`PluginInstances::setEditorsEnabled`).
* **Render reports**: the automatic tail ends once the mix stays below -60 dBFS
  (`analysis::kQuietDb`, the level the silence analysis uses too) for 0.25 s; 50 ms of
  that is kept and faded out. At `maxTailSec` (30 s) it is cut and `tailTruncated` is set,
  with a warning naming the tracks still sounding (`perTrack.<id>.soundingAtEnd`). Per
  track the render keeps a 10 ms peak envelope, so it can report `activeSec` /
  `activeRmsDb` (the level while the track plays, not averaged over its silence),
  `tailSec`, `notes` and `silentNotes`, and warn when an instrument that should sound
  (loaded, not bypassed, muted or soloed away) stays silent through its notes, or when
  notes played alone make no sound (pitches and first bar: outside the loaded patch). A
  track whose instrument also plays on other tracks is not checked note by note, and
  counts as silent only when those tracks are silent too.
* **Parameter text** (`pluginparams::setText`): the plugin's own text parser is trusted only
  when the text it then shows reads back as the request (JUCE's VST3 fallback parses
  "-10 dB" as the normalised value -10). Otherwise the parameter's display texts are
  sampled and bisected, comparing numbers in the same unit family (ms/s, Hz/kHz). Some
  VST3 controllers ignore the value passed to `getText` and show the last processed
  value; for those the search sets each candidate and flushes (a 0-sample process under
  the callback lock) before reading. A text outside the range or in other units is
  `E_INVALID` and changes nothing.
* **Program after state** (`PluginHost::kReloadProgramAfterState`): Hype restores its
  parameters from state but loads the patch's sound only when the program changes, so it
  is silent after a project opens. For such plugins the host switches to another program
  and back, then re-applies the state, after creating the instance (on the next message
  loop turn) and after `plugin.loadState`/undo; `plugin.setProgram` to the current program
  also switches away first. `PluginService::programName` gives the program shown in
  `plugin.slots`, `project.overview` and `comment.get`.
* Built-in devices (instruments `builtin:synth`, `builtin:drums`, `builtin:sampler`;
  effects `builtin:gain`, `builtin:eq`, `builtin:compressor`, `builtin:limiter`,
  `builtin:reverb`, `builtin:delay`, `builtin:chorus`) exist so sketches and tests need no
  third-party plugin and are deterministic. They are listed once, in the catalogue in
  `engine/devices/Devices.cpp`.
* **Instrument presets**: sample players such as Kontakt cannot be told "load this
  library" through the plugin API; the loaded instrument lives in the plugin state.
  MaxDaw therefore keeps an instrument library at `<data>/instruments/` —
  each entry is `{name, plugin, state file, tags, range, articulations/keyswitches,
  notes}`. A human (or an agent via the editor window) loads the sound once and runs
  `instrument.save`; from then on any agent can `instrument.list` and assign it by name.
* Live MIDI input (e.g. the MPK mini Plus) is routed to armed tracks for monitoring
  and recording; `transport.record` writes a new MIDI clip when stopped.
* `device.midi.list` gives, per input, `name`, `enabled`, `connected`, `open` (inputs open
  with the audio device), `lastMessageMsAgo` (milliseconds since the open input last sent
  a note or controller; null when nothing yet; clock and active sensing are not counted)
  and `active` (one arrived in the last 300 ms) — the activity LED, for checking that a
  keyboard is actually reaching the host.

## 9. Front-ends

### CLI (`maxdaw`)

```
maxdaw <command> [--key value ...] [--json '{...}']    run one command
maxdaw <group> <verb> [--key value ...]                the same: "project open" is project.open
maxdaw batch [--file cmds.jsonl] [--no-atomic]         many commands, one undo step (stdin by default)
maxdaw help [prefix|command] [--text]                  terse listing / full help with schema + examples
maxdaw mcp                                             stdio MCP server
maxdaw open <folder|project.json>                      show a project to the human, in a window (section 2)
maxdaw host start [--gui] [--project dir]              start the host; on a running host --gui opens its window
maxdaw host stop [--save [--overwrite]|--discard]      a modified project needs one of the two
maxdaw host status
maxdaw host list                                       every running host and its project
maxdaw live                                            the window of MaxDaw Live (= live.show)
```

Flags are derived from the JSON schema (`--volumeDb -6`, booleans as `--mute` /
`--no-mute`, arrays/objects as JSON, arrays also as `a,b,c` or with the flag repeated). Relative `format: path` values are resolved against
the CLI's working directory. stdout is the JSON result only (compact; `--pretty` to
indent; `--text` for commands that have a human rendering). Errors go to stderr as
`{"error":{"code","message","hint"}}` with exit code 1 (2 = usage, 3 = host unreachable), and so
does what the human said meanwhile, as `{"human":{...}}` (section 2), whatever the exit code.
`--timeout <sec>` (0.001 to 86400) makes the CLI stop waiting: `E_TIMEOUT`, exit 1; the
command may still complete in the host. `host start --gui` waits up to 60 s for the window.
`--help` (or `-h`) where a flag is expected shows the command's help (`maxdaw track.add
--help` is `maxdaw help track.add`; `--name --help` is just a value). `host`, `batch` and
`mcp` answer `--help` themselves, without a host.
Long commands report progress on stderr (section 2): on a terminal as one line rewritten
in place and wiped at the end, otherwise only with `--progress`, as JSON lines (at most
one a second, plus the first and the last).
`maxdaw <group> <verb>` is accepted when the next argument is not a flag; where `<group>` is
a command too, the longer name wins when it exists (`maxdaw render status`). `help <command>
--text` prints the compact text form (`help --format text`: one line per param, `--name*
type = default (min..max): description`). Every command except `host status`, `host list`,
`host stop` and `live.*` (which the CLI and the MCP server run themselves, `cli/LiveClient.h`; their
`--help` is the host's) starts a headless host when none runs; `--no-autostart` (or `--noAutostart`)
fails with exit 3 instead. `maxdaw open` waits until the window is up (`--timeout`, default
180 s) and prints `{instance, pid, project, window, started}`.
The client's own flags (`--json --pretty --text --instance --timeout --help
--no-autostart --as --progress`, and `--author`) are taken wherever they appear, which is why no
command may declare a param with one of those names (`author` is the exception: the
comment commands declare it as an override, which `--author` already fills).

`--author <name>` / `MAXDAW_AUTHOR` and `--as agent|human` / `MAXDAW_AUTHOR_KIND` set the
identity the CLI sends with `auth` (default `cli`, an agent): it signs comments and undo
steps, and `comment.wait` ignores the caller's own changes.

A human and an agent share one host: the agent's commands auto-start it headless, and
`maxdaw host start --gui` (or `host.showWindow`) opens the window on that same host.
Closing that window stops playback and hides it, and the host goes on for the agent; a host
started with a window quits when it is closed. Both ask first when there are unsaved changes, and
neither closes while an export runs. Logging off or shutting down Windows waits for the same
question when the human was ever shown the window (`deferQuit`). `host.quit` refuses to drop
unsaved changes without `save` or `discard`, and an agent's also to close the window the human
works in ("Whose project is open", section 2): that host stays. An agent's `host.hideWindow` is
refused there too.

What a save could not write next to the project (`problems`) and sounds that are not there when a
project is opened (`warnings`) are shown in a message when the human saved or opened, once for each
problem and window, and in the status line when an agent did.

### MCP (`maxdaw mcp`)

To keep an agent's context small the server exposes a handful of tools by default:

| Tool | Purpose |
|---|---|
| `maxdaw_help` | search/list commands; full schema + examples for one command |
| `maxdaw_run` | run one command or a batch (atomic, one undo step) |
| `maxdaw_overview` | compact text outline of the project (tracks, clips, instruments, tempo, open comments) |
| `maxdaw_comments` | the comment queue: `action` list (default: open, for agents) / get / add / reply / resolve / wait |
| `maxdaw_write_notes` | write notation into a clip (create/replace/merge) |
| `maxdaw_render` | render + measurements; optional spectrogram image |

`maxdaw_write_notes` forwards its arguments unchanged to the `clip.write` command and
`maxdaw_render` to `render`; when `render` returns `"spectrogram": "<png path>"` the image
is attached to the tool result. `MAXDAW_MCP_TOOLS=all` additionally exposes every command
as its own tool (`track_add`, ...; this needs the host at `tools/list`). Tool results are
the same JSON the CLI prints, as one text content item; a failed command is a result with
`isError: true` and `{"error":{"code","message","hint"}}`. What the client should know besides (the
human's words, section 12; a changed `instance`) is a second text item. Protocol: newline-delimited
JSON-RPC 2.0 on stdin/stdout (`initialize`, `ping`, `tools/list`, `tools/call`). A JSON-RPC
batch (an array) is accepted under protocol 2025-03-26 and 2024-11-05 and answered with an
array (no entries for notifications); 2025-06-18, which dropped batches, and a client that
has not initialized get `-32600`. Wrongly typed fields are `-32602` (a non-string
`initialize.protocolVersion`) or a tool error `E_INVALID` (`maxdaw_run` `atomic`), and a
request with an id but no method is answered `-32600` with that id. The host
is contacted, and started if needed, on the first tool call, not when the server starts;
the server reconnects when the host was restarted in between. Relative paths in arguments
are resolved against the MCP server's working directory. A `tools/call` whose params carry
`_meta.progressToken` gets the host's progress for it as `notifications/progress`
(`progress` 0..1, always increasing, `total` 1, `message`) before its result.

`maxdaw_run` takes an `instance`: this call and all later ones of the connection, of every tool, go
to that host, which is started when it does not run, as with `--instance`. The switch is made when
the call has its turn, and a `render.status` read after it waits for it too. The answer of a call
that switched has a second text item that says so; the first stays the command's JSON.

**While a tool call runs** the server keeps reading: `ping`, `render.status` and `render.cancel`
are answered at once, over a second connection to the host; other calls wait their turn.
`notifications/cancelled` for a running render stops that export (and no answer follows); for
any other call only the answer is dropped. The server gives each render a `ref` of its own, so
`render.cancel` without params never stops somebody else's.

`maxdaw_comments` forwards `{action, ...}` to `comment.<action>` with the other arguments as
its params (`text` is accepted for `message`, a numeric `at` is turned into text; `list`
defaults to `status: open, assignee: agent`; `wait` to `timeoutSec: 45`, under the usual
client tool-call timeout). The MCP server identifies itself to the host with the client's
`clientInfo.name` from `initialize` (`MAXDAW_AUTHOR` / `MAXDAW_AUTHOR_KIND` override it).
The `initialize` instructions (`kInstructions`) are all that many agents ever read: the comment
workflow, the media folder, the human who follows (section 12), versions in Git, how a human opens
a project, and the export lock.
Keep them under 2,048 characters: clients cut longer ones (Claude Code at 4,096, at 2,048
before 2.1.296).

### GUI

JUCE components in `src/ui`: transport bar, track headers, arrange timeline, piano
roll, mixer, comments panel, status bar, and tool windows (export audio, versions, media folder,
plugin browser, device settings, save instrument, command log; `ui.showDialog` opens most of them
for an agent). The UI listens to `Session` changes and
repaints; every edit gesture calls a command through the registry (so it is undoable,
logged and reproducible). The UI holds no project state of its own. The GUI's
`CommandContext` carries the caller `{human, <"Your name">}`, so comments made in the
window are the human's.

`ExportOverlay` covers the window while an export runs, whoever started it: a card with the
progress and *Cancel*, on top of a window that takes no other input. An export of the human's
has it from the moment it is asked for, also while it waits, and the card stays with the result
until it is closed; an agent's appears after 0.6 s and leaves a line in the status bar. The
window title (`Exporting 42% - Song`) and the taskbar button show the progress too.

## 10. Testing

* `tests/core` — model round-trip, notation, every model command, undo, comments, RPC.
* `tests/engine` — sample-accurate render with built-in devices, routing, automation.
* `tests/ui` — the real window over a session and an engine of its own, on a private Windows
  desktop: dialogs, menus, the export card, the questions before work is lost.
* `tests/e2e` — start a headless host, drive it through `maxdaw.exe` and through MCP.
* Every suite runs with `MAXDAW_LIVE=off` and a live folder of its own: no test shows up in the
  human's MaxDaw Live. The tests of section 12 switch it on for a folder of theirs.
* Tests never require third-party plugins or an audio device. Checks against the real
  plugins on a machine are run with `maxdaw selftest plugins`.

`docs/COMMANDS.md` is generated from the registry of the built host
(`maxdaw help --markdown --text`, wrapped by `scripts/gen-docs.ps1`); the e2e test
"docs/COMMANDS.md is up to date" fails when it is stale.

## 11. Comments

Comments are how the human and agents tell each other what to do *at an exact place*:
"fill mais agressivo" on the drum track in bars 5-6, "voicing embolado" on two notes of a
clip, "too much reverb" on a plugin parameter. They live in `Project::comments` and are
saved in `project.json`. Workflow and examples: `docs/COLLABORATION.md`.

**Anchor** (`CommentAnchor`, every part optional): `track` (a track id or `master`),
`clip`, `slot` (instrument or effect) with an optional `param`, a time `start`/`end`
(beats; `start` alone is a point) and `pitchLow`/`pitchHigh`. Nothing = the whole
project. With a `clip`, `start`/`end` are *clip-relative*, so the comment moves with
the clip; the clip's (or slot's) current track is authoritative and `track` is kept in
sync. Commands always take and show positions in project terms: beats (`start`/`end`),
`bars: "5-6"` (start of bar 5 to the end of bar 6), `bar: 5` or `at: "5.3"` (bar 5, beat
3; `"5.2.50"` = beat 2.5), all 1-based along the time-signature map
(`core/model/Comments.h`); with a `clip` they must lie inside it (`E_INVALID` otherwise,
checked only when a position is set or the comment moves onto or off a clip, never on a
text/assignee/tag edit). Outputs give `beats` and a human `label`
("Bateria (t3) · bars 5-6"; a whole bar is "bar 6", a point always has its beat: "bar 6.1").

**Semantics.**

* Anchor ids must exist when a comment is added or re-anchored. A target deleted later
  leaves the comment *orphaned*: computed, flagged `"orphaned": true`, never deleted, and
  it keeps its last label. Undoing the deletion un-orphans it.
* Anchors follow edits: `clip.set` (start, track) moves clip comments; `clip.split` moves
  the comments that start at or after the cut to the right part, rebased (a range that
  starts before the cut stays left); `clip.duplicate` does not copy comments.
* **Not undo steps.** A comment-only change creates no undo step and does not clear
  redo. Undo/redo restore everything else and keep the *current* comments, except that
  anchor moves made by the undone edit (a split, a clip moved to another track) are
  moved back (`Session::Step::anchors`); a comment re-placed since on the clip the edit
  moved it to goes back to the original clip at the same project time. Comment changes
  mark the project dirty and are broadcast with `ChangeSet::comments` (and no audible
  change).
* Inside a batch a comment command joins the transaction: an atomic batch that fails
  takes the comment change back too.
* Every change is signed with the caller (`CommandContext::caller()`: the GUI is the
  human, an RPC connection is whoever its `auth` named) and published to
  `Session::commentFeed()`, a revision counter plus a bounded event log that
  `comment.wait` long-polls on an RPC thread. It wakes only for changes made by someone
  else (a caller under a shared default name, `cli`/`mcp`, is woken for all changes and
  told so in a `hint`), returns promptly, and is released by `CommentFeed::shutdown()`
  when the host quits. Replacing the project (open, new, or a reload that changes the
  comments) calls `CommentFeed::projectReplaced()`: a wait on an older cursor returns at
  once with `reset: true` and the open comments of the project now loaded.

**Commands** (`core/commands/CommentCommands.cpp`; the text param is `message`, since
`text` is a reserved CLI flag):

| Command | Params | Result |
|---|---|---|
| `comment.add` | `message`, anchor (`track clip slot param start end bars bar at pitchLow pitchHigh`), `assignee` (default: the other party), `tags`, `author`/`authorKind` overrides | `{id, label, assignee, beats?}` |
| `comment.list` | `status` (open\|done\|wontdo\|all), `assignee`, `track`, `clip`, time (`start/end`, `bars`, `bar`, `at`), `tag`, `author`, `orphaned`, `limit` | `{comments: [{id, where, beats, track, clip, slot, assignee, status, author, authorKind, text, replies, tags, answer?, orphaned}], more?}` |
| `comment.get` | `id`, `context` (default true) | the comment + `beats`, `orphaned`, `context` {tempo, key, window, windowWidenedFor?, mentionedElsewhere?, track (instrument with program, fx), slot (+ params when the engine runs: all of a small plugin, else those named after words of the comment, with paramCount), midi [{clip, at, notes (notation), indices, held [{index, note, start, length, velocity}] = notes still sounding from before the window, outsideBand? = notes the pitch band hid}], audio, markers} |
| `comment.reply` | `id`, `message` | `{id, replies}` |
| `comment.resolve` | `id`, `resolution` (required), `status` done\|wontdo, `close` | `{id, status}`; answering someone else's question: `{id, status: open, answered: true, assignee}`; `E_STATE` when not open |
| `comment.reopen` | `id`, `message?` | the old resolution becomes a reply |
| `comment.set` | `id`, `message`, `assignee`, `tags`, anchor fields, `clear` [range pitch clip slot param track] | `{id, changed, label}` |
| `comment.remove` | `id` | `{removed}` |
| `comment.wait` (Worker) | `since?`, `assignee?`, `timeoutSec` (60, max 600) | no `since`: `{cursor, changes: [], open: [rows]}`; else `{cursor, changes: [{id, action, by, byKind, text? (reply / resolution / reopen note)}], comments: [rows], timedOut?, shutdown?, reset?}`; `hint` under a shared default name |

**Questions are handed back, not closed.** A comment tagged `question` resolved as done by
someone other than its author (a human answering an agent) stays open: the resolution
becomes a reply, the tag becomes `answered`, the assignee becomes the asker's kind and the
feed event is `answered`. The asker finds it in its queue (`comment.list` shows the
`answer`, the overview `answer (<who>): ...`) and resolves it itself once it has acted on
it. `close=true`, `status=wontdo`, or the asker resolving closes at once.

**Context window.** `comment.get` shows the anchored range (a point: its bar; a clip
comment without a range: the clip). Positions the text names (`5.1`, `bar 14`, `compassos
12-13`; a bar.beat followed by a unit such as `1.2 kHz` is not one) widen it when they are
within 4 bars (`windowWidenedFor`) and are listed in `mentionedElsewhere` otherwise.

`project.overview` lists open comments as `! n12 bars 5-6 → agent: fill mais agressivo
(human:Felipe, 1 reply)` under their track (project-wide and master ones under the
header, orphaned ones at the end) after a `comments: 3 open (2 for agent, 1 for human)`
line; `clip.get`/`clip.show` add the open comments at a time inside the clip;
`project.info` counts them.

## 12. MaxDaw Live

The human follows the agents while they compose and record, listens to what there is, and talks to
them, without costing an agent anything. Agents work in many short headless hosts, often one per
instrument, several at once and with data roots of their own, and between two hosts they go on
working. So nothing here depends on a host that runs, on its message thread or on `instances/`:
**everything goes through files** in the live folder (`core/live/LiveFolder.h`),
`<home>/.maxdaw/live` or `MAXDAW_LIVE_DIR`. `MAXDAW_LIVE=off` keeps a process out of all of it.

| In the live folder | Written by | Holds |
|---|---|---|
| `hosts/<pid>.json` | a host, from the first work of an agent in it on; stays after its end (`ended`) | whose song it is, which of its projects this is (`number`), the `agents` that work in it and since when they do on this song, what runs (with an export's position, whether it is `ofSong`, what is `sounding` in it, and the `copy` that is being made of it), what it works on (`about`), its `media` folder when it has audio, the last 80 things that happened in this project (of an export `file`, `what`, `mix`, `alone`, `silent`), from when to when agents `worked` on it, and the projects worked on `before` |
| `projects/<pid>.json` | the same, at most once a second | its project, for the picture |
| `said/<id>.json`, `audio/` | whoever runs `live.say` | a sentence, what comes `next`, a step, a finished part or mix, and a copy of its audio; the `instance` it was said in, and the project that was open `beside` it |
| `recordings/<id>.json`, `.wav` | a host, while the window runs | a copy of each export of a host in which something sounds, `what` it is, the `part` its host is about and where in the song it begins (`startSec`). While it is made it is `<id>.part`: a header without a length, and what there is so far; the host names it as `copy` from its first block on, for before that its instruments settle |
| `messages/m12.json`, `last` | sender, and the hosts and clients that deliver, read or answer | what the human said, `delivered` and `told` (to whom), `readers`, `replies`, `hold`, when it was `released` and whether that was a mere *Go on* (`goOn`); `resumes` is the word that released one. A comment also says where it is: `comment`, `instance`, `project`, `folder`. Ids are never reused |
| `requests/<id>.json` | `live.show`, `live.listen`, the icon | what the window is asked to do; it deletes them |
| `viewer.json` | the window | its process and version: `live::viewerRuns()`, `live::viewerVersion()` |
| `settings.json` | the window, `live.set`, `live.show`, the icon | sound (*Live*), with the song, volume, automatic, on top, position, when the human closed it |
| `app/`, `listen/` | whoever starts the window; the window | a copy of the program; what the version of now needs |
| `Open MaxDaw Live.exe` | whoever starts the window; `live.shortcut` | what the icon on the desktop starts, a copy of `maxdaw-open.exe` |

Every `.json` is replaced as a whole, those that several processes change under an inter-process
lock. What cannot be written is written the next time: nothing of this ever fails or delays a
command. The window cleans up when it starts and every half hour, a host and `live.say` when nobody
has for a day: what is a week old, recordings above 2 GB, handed-over audio above 4 GB, and with less
than 5 GB free on the drive all audio but the newest mixes. Only files with names of these kinds are
deleted. No recording is copied when that would leave less than 3 GB free.

**Whose song.** Hosts, sentences, recordings and messages carry `keys`, and what shares a key is about
the same song (`live::Identity`): the name an agent gives it (`MAXDAW_SONG`, `live.say --song`), else
the folder of the project (one text for every path that leads there: `live::folderKey`) together with
the instance, else the instance alone, without what follows its
last dash: `ni-samuel-violinos` is the part "Violinos" of "Samuel". Two kinds of names are not taken for
a family: one that ends in the number of a folder, as the hosts of a project's own window have it
(`Demo-63474b`), and one that says nothing about the project: `opus-neblina` with a project "Refrão" in
a folder "Refrão" is who works, not what on. Where it does say so (`ni-samuel-violinos` in
`Samuel/cordas`), it goes on being that part. An instance whose name says nothing of a part (`default`)
has a new song with each project that has no folder yet. A client asks the host file of its instance,
also of a host that has ended, so `live.say` means the same song. What was said to or by an agent in the
quarter of an hour before its project got a folder moves to the new name with it. A name that is lost
that way stays in `awaited` as long as something the human said under it holds the agents or was not read:
they still hear it, and it ties no songs together. A project
that is saved to another folder is another song from then on. When an agent names the song of a sentence
(`live.say --song`) while a project of another name is open, that is this song or the one before it ("Vou
começar a Neblina"). The sentence keeps the open project apart from its `keys`, as `beside`, and
`LiveReader::meantBy` finds out which: the first project of that name that the instance worked on
afterwards is meant, else the last one of that name before, else the open one if work on it went on
before that on another began, or nothing else did. What is handed over belongs to one that there was work
on before. So that nothing the human answers meanwhile is lost, a host also hears what is said to a song
that is called like its own (`Identity::heardAs`).
Edits, sounds and recordings count as work, saving does not (`worked`, and `before` for the projects a
host has had open). A message belongs to every song it was sent to and never makes one of two.

**What a host tells.** `HostLink` (created in `host/Main.cpp`) wraps every command that comes over RPC
and listens to the `Session`. `ActivityWords` puts edits and results into words for somebody who makes
music, "Violas: 48 notes in bars 1-8", in Portuguese where Windows is, else in English (`MAXDAW_LANG`);
`ActivityLog` keeps them and what runs right now.

**Messages.** An agent cannot be called, only answered. `live.tell`, the window's message box, and a
comment or reply that a human writes for the agent in a host in which an agent works, all make a message.

1. A host sends an agent those of its song that it has not read as the notification `human` (section 2)
   with its next response: a new one at once, all of them again at most every 30 s. That makes it
   `delivered`. A `comment.wait` ends for it as if its time were over. Nothing is told with `help`, which
   the clients ask for themselves, nor to a client whose connection has ended meanwhile.
2. It is **read** when an agent runs `live.messages` or answers with `live.reply`. One that is a comment
   is read as well when the result of a comment command has shown its whole text, or when an agent that
   had been told of it answers or resolves it. The text counts only as a whole and in that very comment:
   "no" is in "piano" too. Every project has an `n2`: only the comments of the very
   project that is open count (`Message::project`, `folder`). **Each agent reads for itself**: agents are
   told apart by name (`MAXDAW_AUTHOR`). One that joins later is not told what others had read before,
   unless that was in the last ten minutes, and nobody is told after an hour what somebody else has read.
   An agent that goes from host to host has joined when it began in the first of them (`agents`).
   An agent is never told what it wrote itself.
3. A message with `stop` makes `HostLink::run` refuse an agent that has not read it, with `E_STATE` and
   the human's words, whatever `mutates`, is `lockedByExport`, or is `render`, `analyze` or `batch`. An
   export of that agent is cancelled within a second and ends with that same error, also when it reads the
   message beside the export before that. Reading, saving, comments and `host.quit` stay possible.
4. With `hold` it is not enough to read it: all agents wait until the human writes again, presses *Go on*,
   or has told an agent elsewhere to go on (`live.reply --goOn`). They wait with `live.messages --wait`.
   When the human writes, those words (`resumes`) still have to be read before the work goes on, as with a
   stop; *Go on* (`goOn`) settles the message, and there is nothing left in it to be told.
5. Several scripts of one name in several hosts are one agent to this. What one of them read while another
   worked elsewhere is told to that one too (`readElsewhere`), and a stop refuses it once.
6. When an agent has had a message for two minutes and works on, the window offers to make it a stop.

**The window** is `maxdaw-host --live`, one for each live folder (an inter-process lock), without session,
engine or RPC server. `live::startWindow` starts it from a copy, `app/<version>-<hash>/MaxDaw Live.exe`, since
a running program can be neither rebuilt nor deleted, and without the agent's `MAXDAW_AUDIO`, data root,
instance and names. A `maxdaw-host --live` that is not such a copy starts one, or has the window that runs
come to the front, and ends (`live::showWindow`, as `live.show` does). That is what the human's icon on the
desktop runs (`LiveShortcut.h`; `live.shortcut`, *Options* in the window), and what Windows runs when they
have pinned the window to the taskbar (`tellTaskbar`), by way of `Open MaxDaw Live.exe --live` in the live
folder. That is a copy of the launcher: it finds the MaxDaw the human has opened last, so icon and button
outlive an update into another folder, and it opens the window of the live folder it is in. `LiveModel` reads
the folder five times a second on a thread of its own; `LiveReader` turns it into songs. A host starts the
window once in its life, 1.5 s after the first edit or export of an agent in it, unless its own window is
visible, `automatic` is off, the human closed MaxDaw Live in the last 12 hours, or the process is on another
Windows desktop (with `MAXDAW_LIVE_DIR` set it does so there too). Started that way (`--automatic`) it does
not take the keyboard, and while a game or a presentation fills the screen it comes up minimised, plays
nothing by itself and ignores an agent's `live.show`.

It shows the song agents work on. When they turn to another one it follows, but not while the human
selects, writes, listens or waits for an answer (ten minutes), and a song they chose themselves stays for
half an hour. `SongLines` makes one line for each instrument out of all the hosts of a song. The project
last worked on in which at least four tracks have music is the song itself; other such projects are earlier
states of it and are left out. A host whose part is an instrument or a section (`Cordas`, by
`live::familyOf`) is neither, unless there is no other and its project is named after the song. To its tracks come the newest project with music of each other instance,
and what was handed over without a project; what is called the same is one line, so the host that records the
violas and the violas of the mix are one, also when its only track is called `Violas Legato`, and `Trompas` of the
mix is the track `Trompas` of the host for the brass. Tracks through which others only go (buses) have no line, and
the muted notes from which an audio track was recorded (`MIDI - Violas`) belong to that track's. Lines stand
by families (`live::familyOf`, by the words of the name) and keep their places whichever host is at work.
`SongStrip`, the song itself, and `LivePicture`, the lines, have the same time scale (`look::TimeScale`). An export
that runs is shown on the lines of the instruments that sound in it. One of everything at once, all of the song or
some bars of it, is the song being mixed (`Doing::ofSong`, as the host says) and grows on the strip alone. It is not
when a solo silences something, when far more is muted than sounds (then it is not kept as a mix either), or when the
project is that of a part. That is one with fewer than four tracks which is not called like the song, in a host or a
project named after something else, or a larger one in a host for an instrument or a section, unless most of its
tracks are of other families.
`SongWaves` looks at the audio files on a thread of its own. What is selected is a line and its bars, not
a row and seconds: it stays when lines come and go, when the tempo changes and when the project gets a
folder. `LiveThought` is the one place for what the agent does and thinks, for the whole song: the newest of
its sentences and answers, whichever host it came from. One line above the message box says what wants an answer: first the answer to what the human did
last, then that the work waits for them (with the version of now, if one is being made), else that version
or a message nobody has read. `live.listen` for another song does not change songs while they write or
select: it is offered.

**Listening** never touches an agent's host: `TakePlayer` plays finished files with a device of its own,
opened with the first sound and closed 20 s after the last. `RecordingWriter`, the `RenderMonitor` of a
host, writes the copies as 32-bit float WAV of the mix before `normalize`. An export of the whole song
is a mix when two tracks sound in it, or when it is a named project of a host that is about no single
part (named like the song, when the song was given a name); every other one is a recording, and one in
which nothing sounds is neither. Recordings play by themselves only when that is switched on (`sound`;
off at first): each while it is made, or, when the window came later, if it is at most five minutes old; one
after the other, of those that wait only the newest. `GrowingFile` reads the `.part` that `RecordingWriter`
writes, opened so that its host can rename and delete it, and the player waits where there is no more of it
yet. `withSong` adds the other lines, with the recording where it belongs in the song. *Hear the song* (`live.listen`) plays the newest mix, else all finished parts together, else the
audio tracks of the project that is the song, else the last recording. When a running host has the whole song open and there is no mix, or it was edited since,
it renders the version of now first if all its instruments and effects are built in, and else offers to. For a song that was not shown before, that
waits until its projects have been read (`Snapshot::followed`). The parts are those that were handed over,
and of every other instrument the newest recording from the beginning that is not a mere try
(`Song::together()`). A recording is of a part that was handed over when its track or its host has that
name, or when the part was made of the same file. When one of them is newer than the mix, the window offers to play them instead.

**Single instruments.** An item of the player has a take for each line and, if there is one, the mix of
them. As long as nothing is muted or alone (`TakePlayer::Hearing`, kept for each song) the mix is heard, else
the lines, as loud together as the mix is; the change is heard at once and the song goes on. The takes of
the lines are the tracks of the version of now when that is what plays, else, in the project that is the song,
its audio tracks as they are there (`TrackSound`: clips, fades, faders, automation of volume and pan, but
no effects), which needs no host and no memory; else the parts and recordings. One recording of a
section is a single voice for all of its lines (`Voices::with`), which are muted together; heard while it
is made, it is silent only when all of them are muted, and what the human has chosen stays as it is
(`TakePlayer::Item::with`). A passage of the whole song is of no line. A line that has none of these
is only in the mix: the window says so instead of muting it, and offers the version of now with each track by
itself when a host has the song open and there is the memory for it.

**The version of now** (`NowRenderer`). The window asks the agent's host for `project.snapshot`: a copy
of the project as it sounds, saved or not, with the states of the live plugins, audio by its full path
and no media id (`Session::copyToListen`). That takes the host a moment; `E_STATE` while an export or
analysis runs, or a sample player still loads, and the window tries again. A second host of the window's
own (`--headless --instance live-listen`, data root `listen/data`, `MAXDAW_LIVE=off`, no audio device,
priority below normal, ended with the window at the latest) opens the copy and renders it to a file, which
is played again as long as the project is the same. One at a time; when the human listens to something
else or is at another song by the time it is ready, the window says so instead of playing it. With
third-party plugins this is refused when less memory is free than the agent's host uses, plus 4 GB.

**What it does not do.** The window does not edit: *Open in MaxDaw* shows a saved project in the
agent's own host, and nothing that is muted or alone in it changes the project. Without the window no
recording is copied, and only the agent's own files, as long as they are unchanged, can be played. An agent that runs
no command hears nothing until it asks with `live.messages`. Messages are not part of the project: they
do not go into Git, and not to another computer.
