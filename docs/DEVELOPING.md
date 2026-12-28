# Developing MaxDaw

How to change MaxDaw itself: build, add commands, devices and UI, test, keep the docs true.
Read [ARCHITECTURE.md](ARCHITECTURE.md) (the contract) before you change a public interface,
and the code you are about to touch. To *use* MaxDaw, see [AGENT-GUIDE.md](AGENT-GUIDE.md).

## 1. Build, test, run

Windows 10/11 x64, Visual Studio 2022 with the C++ workload, Git, PowerShell. The scripts
import the VS toolchain themselves (`cl`, `cmake`, `ninja` need not be on `PATH`).

```powershell
scripts/build.ps1 -BuildDir build-me                          # configure once + build all (first time ~5-10 min)
scripts/build.ps1 -BuildDir build-me -Target maxdaw_core_tests  # one target: maxdaw, maxdaw-host, maxdaw-open, maxdaw_*_tests
scripts/build.ps1 -BuildDir build-me -Config Debug            # RelWithDebInfo by default
scripts/test.ps1  -BuildDir build-me                          # every test through CTest
scripts/test.ps1  -BuildDir build-me -Filter '^core\.'        # CTest regex over <suite>.<test case>
scripts/test.ps1  -BuildDir build-me -Filter '^ui\.'          # the window's tests
scripts/test.ps1  -BuildDir build-me -Filter docs             # the docs/COMMANDS.md staleness test
scripts/gen-docs.ps1 -BuildDir build-me                       # regenerate docs/COMMANDS.md
```

* Dependencies (JUCE 8.0.15, nlohmann_json, Catch2, FST for VST2) are fetched once into
  `.deps/` and shared by every build directory. Pinned versions: `cmake/MaxDawDependencies.cmake`.
* Binaries land in `<build>/bin`: `maxdaw.exe`, `maxdaw-host.exe`, `maxdaw-open.exe` and
  `maxdaw_{core,engine,ui,e2e}_tests.exe`. Keep `maxdaw-open.exe` next to `maxdaw-host.exe`: the
  host copies it into project folders as `Open in MaxDaw.exe` (without it `project.prepare`
  reports a problem). Building `maxdaw-host` builds it.
* VST2 hosting is on by default (`-DMAXDAW_VST2=OFF` turns it off;
  `-DMAXDAW_VST2_SDK_DIR=<dir with pluginterfaces/vst2.x>` uses Steinberg's headers instead of
  FST). `-StaticRuntime` builds the portable release binaries.
* Our code compiles with zero warnings at `/W4 /permissive-`; warnings in `.deps/` are not ours.

**Running what you built without disturbing anyone:**

```powershell
$env:MAXDAW_INSTANCE = 'me'                    # your own host; "default" is the human's
$env:MAXDAW_AUTHOR   = 'dev-me'                # who your edits are signed by
$env:MAXDAW_DATA_DIR = "$PWD\.scratch-data"    # private settings (media folder!), plugin cache, instrument library
$env:MAXDAW_AUDIO    = 'off'                   # optional: no audio device for hosts you start
$env:MAXDAW_LIVE     = 'off'                   # your tries do not show up in the human's MaxDaw Live, nor open it
build-me/bin/maxdaw project.new --name Test
build-me/bin/maxdaw host stop --discard        # always stop the hosts you started
```

Set `MAXDAW_DATA_DIR` in every shell before you try `media.set` or `maxdaw open`: the media folder
is one setting for all projects, and the human's is in the default data directory.
`maxdaw open` and `host start --gui` put a real window on the human's screen.

**Trying MaxDaw Live** (ARCHITECTURE.md section 12): its live folder does not follow
`MAXDAW_DATA_DIR`, so give it one of its own instead of `MAXDAW_LIVE=off`:

```powershell
Remove-Item Env:MAXDAW_LIVE -ErrorAction SilentlyContinue
$env:MAXDAW_LIVE_DIR = "$PWD\.scratch-live"    # an absolute path: the host runs in another directory
$env:MAXDAW_SONG     = 'Teste'                 # name of the song; set it before the host starts
$env:MAXDAW_LANG     = 'en'                    # or pt; without it the language of Windows
build-me/bin/maxdaw live.set --automatic false # no window comes up by itself
build-me/bin/maxdaw track.add --name Violas    # what an agent does ...
build-me/bin/maxdaw live.say --message "Recording the violas" --step 1 --of 3
build-me/bin/maxdaw --as human live.tell --message "Softer, please"   # ... and what the human says
build-me/bin/maxdaw track.set --track t1 --volumeDb -3                # {"human":...} on stderr
build-me/bin/maxdaw-host.exe --live            # the window, on the screen; silent with MAXDAW_AUDIO=off
```

`maxdaw live` and a window that comes up by itself do have sound: they start without the
`MAXDAW_AUDIO` of whoever asked. `maxdaw-host --live` ends at once: the window is a process of its
own. No command closes the window; end the one you opened. Delete the folder afterwards, with the
copy of the program in it.

A host started by an older build keeps running the old code: `host stop` it after a rebuild.
If several people share the machine, each uses their own build directory and instance, stops
only the hosts they started (by pid when in doubt), and never builds into someone else's
directory.

## 2. Where code goes

Dependency direction, never the reverse: `core <- engine <- ui <- host`, `core <- cli`.
Headers are included from `src`: `#include "core/model/Project.h"`. Every directory globs its
sources, so a new file needs no CMake edit.

| You are building | You own | Entry point |
|---|---|---|
| Model commands | `src/core/commands/<Family>Commands.cpp` | `register<Family>Commands(CommandRegistry&)` |
| Engine commands | `src/engine/commands/<Family>Commands.cpp` | `register<Family>Commands(CommandRegistry&, Engine&)` |
| Window-only commands (`ui.*`) | `src/ui/commands/UiCommands.cpp` | `registerUiCommands` (called by the host) |
| Plugin hosting | `src/engine/plugins/` | `createPluginModule` in `plugins/PluginModule.cpp` |
| Audio/MIDI devices | `src/engine/io/` | `createDeviceModule` in `io/DeviceModule.cpp` |
| Transport, recording | `src/engine/io/`, `src/engine/graph/` | `createTransportModule` in `io/TransportModule.cpp` |
| Offline render, analysis | `src/engine/render/` | `createRenderModule` in `render/RenderModule.cpp` |
| Built-in instruments and effects | `src/engine/devices/` | `Devices.cpp` catalogue (section 4) |
| An interface core or UI needs from the engine | `src/core/commands/services/<X>Service.h` | implemented in the engine module |
| GUI | `src/ui/` | `createMainWindow` in `ui/MainWindow.cpp` |
| MaxDaw Live: files, messages, a host's side | `src/core/live/` | `HostLink`, created in `host/Main.cpp`; `LiveFolder.h` has the layout |
| MaxDaw Live: the window | `src/ui/live/` | `LiveWindow.h`; its own process, no `Session`, no engine |
| MaxDaw Live: `live.*` without a host | `src/cli/LiveClient.*` | shared by the CLI and the MCP server |
| Which host shows a project a human opens | `src/host/OpenRequest.*` | `openForHuman` |
| `Open in MaxDaw.exe` | `src/launcher/` | plain Win32: no JUCE, no `maxdaw_core`, never trusts the project folder |
| MCP | `src/cli/mcp/` | `runMcpServer` |
| Media folder, project folder files, Git, moving files | `src/core/session/MediaFolder.*`, `ProjectFolder.*`, `src/core/util/Git.*`, `VerifiedMove.*` | |
| Notation, music theory, MIDI files | `src/core/notation/`, `src/core/music/`, `src/core/midi/` | |

`Engine.h/.cpp` never need editing: each module is created by its own factory, and a factory
returning `nullptr` means "not in this build" (`engine.status` reports it).

## 3. Adding a command

Every capability is a command; the CLI flags, the MCP tool schema, `help` and
`docs/COMMANDS.md` all come from its spec. A model-only family is one new file and nothing
else: CMake finds `*Commands.cpp` by name and generates the call. This complete example
(compiled at `/W4` and tested against the real registry) adds `marker.clear`:

```cpp
// src/core/commands/MarkerToolsCommands.cpp
#include <algorithm>

#include "core/commands/CoreCommands.h"
#include "core/commands/Schema.h"

// marker.clear: remove the markers from a beat on, in one undo step.

namespace maxdaw {

void registerMarkerToolsCommands(CommandRegistry& registry) {
  CommandSpec spec;
  spec.name = "marker.clear";
  spec.summary = "Remove every marker at or after a beat (default: all of them)";
  spec.params = schema::object({
      schema::num("from", "Project beat; markers before it are kept").min(0).def(0),
  });
  spec.mutates = true;  // runs inside one Session transaction = one undo step
  spec.examples = {"maxdaw marker.clear", "maxdaw marker.clear --from 32"};
  registry.add(std::move(spec), [](CommandContext& context, const json& params) {
    Project& project = context.edit();
    const double from = params.at("from").get<double>();
    const auto before = project.markers.size();
    std::erase_if(project.markers, [&](const Marker& marker) { return marker.beat >= from; });
    const auto removed = before - project.markers.size();
    if (removed == 0)
      throw CommandError(errc::notFound, "marker.clear: no marker at or after beat " + std::to_string(from),
                         "marker.list shows the markers and their beats.");
    return json{{"removed", removed}, {"left", project.markers.size()}};
  });
}

}  // namespace maxdaw
```

And its test, in `tests/core/` (any `.cpp` there is picked up):

```cpp
#include "TestSupport.h"

using namespace maxdaw;
using namespace maxdaw::test;

TEST_CASE("marker.clear removes the markers from a beat on, as one undo step", "[commands][marker]") {
  CoreFixture f;
  f.run("marker.add", {{"beat", 0}, {"name", "Intro"}});
  f.run("marker.add", {{"beat", 32}, {"name", "Chorus"}});

  CHECK(f.run("marker.clear", {{"from", 16}}) == json{{"removed", 1}, {"left", 1}});
  CHECK(f.project().markers.size() == 1);

  f.run("project.undo");
  CHECK(f.project().markers.size() == 2);

  const auto error = expectError([&] { f.run("marker.clear", {{"from", 64}}); });
  CHECK(error.code == errc::notFound);
  CHECK(f.project().markers.size() == 2);  // a failed command changes nothing
}
```

Then: build, `scripts/test.ps1 -Filter marker`, try it on your own instance
(`maxdaw --instance me marker.clear --from 32`), `scripts/gen-docs.ps1`, and a line in
`CHANGELOG.md` under `## [Unreleased]`.

**An engine command** goes in `src/engine/commands/` and gets the engine. The smallest real
one, `StatusCommands.cpp`:

```cpp
void registerStatusCommands(CommandRegistry& registry, Engine& engine) {
  CommandSpec spec;
  spec.name = "engine.status";
  spec.summary = "Which parts of the audio engine this host has (plugins, devices, ...)";
  spec.params = schema::none();
  spec.examples = {"maxdaw engine.status"};
  registry.add(std::move(spec), [&engine](CommandContext&, const json&) {
    return json{{"plugins", engine.plugins() != nullptr}, {"devices", engine.devices() != nullptr},
                {"transport", engine.transport() != nullptr}, {"render", engine.renderer() != nullptr}};
  });
}
```

A family that needs a module returns early when it is missing
(`if (engine.transport() == nullptr) return;`) and reaches the concrete module through its
accessor (`pluginHost(engine)`, `transportOf(engine)`, `rendererOf(engine)`).

**What the registry enforces** (a bad spec throws at startup, so every test catches it):

* names are dot-separated lowerCamel segments, normally `group.verbCamel` (`track.setInstrument`;
  also `device.midi.list`, or one word such as `render`); the summary is at most 80 characters;
  every param has a description;
* a param naming a file or directory is `schema::path` (clients make relative paths absolute
  against their own working directory; the host refuses relative ones);
* reserved top-level param names: `json pretty text instance timeout help autostart
  noAutostart gesture as progress` (`schema::kReservedParamNames`); that is why comment text is
  `message`;
* not both `thread = CommandThread::Worker` and `mutates`;
* each command gets its group's alias automatically (`track.set --track t1` = `--id t1`,
  `clip.get --id c3` = `--clip c3`); a param may not also be an alias.

**Conventions every command follows:**

* Schema with `schema::object({...})`: `str`, `path`, `num`, `integer`, `boolean`, `array`
  (`.items(...)`), `object` (`.properties(...)`), `any`; modifiers `.required()`, `.def(v)`,
  `.min()`, `.max()`, `.moreThan()`, `.oneOf({...})`, `.nonEmpty()`. Validation (types, enums,
  ranges, unknown keys with "did you mean") happens before your handler runs, and defaults are
  filled in.
* Results are terse: the ids involved and what changed, nothing the caller did not ask for. A
  command with a human rendering returns `{"text": "..."}`, which `--text` prints raw.
* Errors: `throw CommandError(errc::..., message, hint)`; the hint is one actionable sentence
  (what to run or pass instead). Codes: `E_NOT_FOUND` (unknown id/name), `E_INVALID` (bad
  params), `E_STATE` (valid request, wrong moment), `E_IO`, `E_PLUGIN`, `E_UNSUPPORTED`,
  `E_CANCELLED` (stopped on request); `E_INTERNAL` means a bug.
* `spec.details` is the long help, and the only per-command documentation there is: it flows
  into `help`, MCP and `docs/COMMANDS.md`. Describe the result fields there.
* Edits go through `context.edit()` inside a `mutates` command. A transaction that leaves the
  project invalid is rolled back; a thrown error rolls back too.
* Commands that replace the project or end the host set `allowInBatch = false`.
* **Does it have to wait for an export?** `mutates` commands are refused while one runs,
  without your doing. Set `spec.lockedByExport = true` on any other command that changes the
  project, what a plugin does, or the devices, or that replaces the project or ends the host;
  leave it out for reading, comments and saving.
* **Audio files** are found with `session.resolvePath("audio/vox.wav")` and added with
  `session.storeAudio(file)`, never by joining the project directory: they may be on another
  drive, which may not be connected.
* **Git** runs through `core/util/Git.h` only, which keeps a repository from running programs.
* **Long-running commands** (`thread = Worker`: render, analyze, plugin.scan,
  plugin.screenshot, selftest.plugins, comment.wait, media.*, version.*, project.prepare,
  project.snapshot, live.*, ui.showDialog; anything that walks a disk or starts a program belongs here) read the model
  only through `context.session().snapshotOnMainThread()`, report
  `context.progress(fraction, message)`, and apply changes by running a separate Main command:
  `session.callOnMainThread([&] { result = registry.run(context, "clip.addAudio", params); });`.
  They cannot run inside `batch`.

## 4. Adding a built-in device

Built-in devices (`builtin:<name>`) are ordinary `juce::AudioProcessor`s, so the host and the
graph treat them like plugins. Rules (`engine/devices/BuiltinDevice.h`): deterministic (no
unseeded randomness, no wall clock; the same input after `reset()` gives the same output),
stereo out (effects stereo in), state as small readable JSON.

1. Write the class in a new file in `src/engine/devices/`, deriving from `BuiltinDevice`;
   create parameters in the constructor with `addFloat` / `addChoice` / `addBool` (real-world
   units: `addFloat("gain", "Gain", -60, 24, 0, "dB")`), factory programs with `setPrograms`,
   non-numeric settings with `propertyNames()` / `setProperty()`. `GainDevice` in
   `EffectDevices.cpp` is the shortest complete one.
2. Declare its factory in `Devices.h` (`std::unique_ptr<BuiltinDevice> createXDevice();`) and
   add one entry to the catalogue in `Devices.cpp` (`{{"x", "MaxDaw X", isInstrument,
   "one-line description agents read in plugin.list"}, createXDevice}`). This catalogue is the
   one shared list of devices.
3. An instrument whose programs should be pickable by name in `instrument.list` must be added
   to `builtInInstruments()` in `engine/plugins/PluginHost.cpp` (today: synth and drums).
4. Tests in `tests/engine/DeviceTests.cpp`: add the name to the expected list of "every
   built-in device exists ...", and test what its parameters do with `renderProcessor`,
   `peakOf`, `frequencyOf`, `identical` from `PluginTestSupport.h`.

## 5. Adding a UI component

The GUI holds no project state and has no private features: it reads the `Session`, repaints
on its changes and edits by running commands.

* A component gets the `Shell&` (`ui/util/Shell.h`): `shell.project()` to read,
  `shell.runner` to run commands, `shell.state` for UI-only state (selection, zoom),
  `shell.monitor` for the playhead and meters, `ui/Theme.h` for every colour and metric.
* Listen with `Session::Listener` and look at the `ChangeSet` to repaint only what changed;
  rebuild child components asynchronously (`juce::AsyncUpdater`) because the click that changed
  the project may come from one of them. `MixerPane` is a compact example.
* Every edit is `shell.runner.run("track.set", {{"id", id}, {"volumeDb", db}})`. A drag passes
  one `gesture` key (`shell.runner.newGesture()` on drag start) so the whole drag is one undo
  step. Worker commands go through `shell.runner.runAsync(...)` (`queryAsync` when a failure is
  no news), never from a mouse handler on the message thread; `runner.work("media.move")` says how
  far one is, also after the dialog that started it was closed.
* **Dialogs** open through `MainComponent::openTool`: one window per key, over the main window,
  and out of the way while an export has the window. One that asks a slow command for what it
  shows derives from `ToolContent` (`ui/dialogs/ToolWindow.h`: `refresh`, `isLoading`,
  `minimumSize`), so `ui.showDialog` can wait for its data. Give it a name in `ui.showDialog` when
  an agent should be able to open or picture it.
* **Exports**: never block the window for one yourself. `ExportOverlay` does it, for every export,
  by polling `RenderService`.
* If the window needs something no command does yet, add the command first (section 3); the
  CLI and MCP get it too. Commands that only make sense with a window (`ui.*`) go in
  `ui/commands/UiCommands.cpp`.
* The UI includes `engine/Engine.h` (through `ui/MainWindow.h`) and talks to the engine only
  through the service interfaces it exposes (`core/commands/services/*Service.h`) and through
  commands. Never include engine-internal headers (`engine/plugins/...`, `engine/graph/...`)
  from `src/ui`, and never add UI needs to them; add a method to a service header instead.
* Agent edits must be visible: they arrive as Session changes like your own, and
  `CommandRunner` tells them apart (a change that arrives while no GUI command runs came from
  the CLI or MCP; the status bar lights its agent lamp with the change's label).

**Check it visually.** Rebuild, restart your host, then let a picture show what the human will
see (it works on a headless host, off screen):

```powershell
build-me/bin/maxdaw --instance me ui.screenshot --file shots/window.png --fit
build-me/bin/maxdaw --instance me ui.screenshot --file shots/mixer.png --target mixer
build-me/bin/maxdaw --instance me ui.pianoroll.snapshot --clip c3 --file shots/roll.png
build-me/bin/maxdaw --instance me ui.showDialog --dialog versions
build-me/bin/maxdaw --instance me ui.screenshot --file shots/versions.png --target dialog
```

Open the PNGs (an agent reads them as images). `examples/demo` is a project with content to
look at.

## 6. Tests

Catch2, one executable per directory, CTest names `<suite>.<test case>`. Tests never need a
third-party plugin or an audio device.

| Suite | For | Helpers |
|---|---|---|
| `tests/core` | model, notation, every model command, undo, comments, RPC | `TestSupport.h`: `CoreFixture` (session + registry, `f.run(name, params)`), `expectError`, `TempDir`, `makeRichProject` |
| `tests/engine` | devices, graph, render, analysis, plugin host (with built-in devices), transport | `PluginTestSupport.h` (`renderProcessor`, `peakOf`, ...), `GraphTestSupport.h` (deterministic test processors such as `GateSynth`) |
| `tests/ui` | dialogs, menus, the export card, questions before work is lost | `UiTestSupport.h`: `WindowFixture`, the real window over its own session and engine, on a private Windows desktop (nothing appears on the screen): `menu`, `message`, `agent`, `startAgent`, `waitFor` |
| `tests/e2e` | the real `maxdaw.exe` driving a real host, CLI and MCP; `[open]`: the launcher and `maxdaw open`. Everything they start is on a private Windows desktop (`Main.cpp`), so no window appears on the screen | `Sandbox.h`: a private instance and data dir, `run({...})`, `runWithInput` (stdin, for MCP); always stops its hosts |

* **MSVC gotcha:** never put a raw string literal (`R"(...)"`) inside `CHECK`/`REQUIRE`; put it
  in a variable first.
* Text with accents in tests is how UTF-8 stays correct: use it (`"Baixo elétrico"`).
* `TestEnvironment.cpp` and `Sandbox.h` set `MAXDAW_LIVE=off`, a live folder of their own and
  English, so no test reaches the human's MaxDaw Live. A core test about it takes a `LiveScope`
  (`tests/core/LiveTestSupport.h`): live is on, in an empty folder, until the scope ends.
* An engine test that needs the whole engine builds `Session session; Engine engine(session);`
  and registers the commands (`EngineTests.cpp`).

## 7. Threads

* **Message thread** owns the `Session`; every command runs there unless it is a Worker.
  The RPC server reads on its own threads and marshals.
* **Worker commands** run on the RPC connection's thread (section 3 for their rules).
* **MaxDaw Live** writes its files on threads of its own and never waits for the message thread. A
  `RenderMonitor` is called on the rendering thread: copy the block and return.
* **Audio thread** reads only an immutable `PlaybackGraph` snapshot, swapped in atomically
  after each edit; it never locks, allocates or touches the model.
* **Plugin instances** (VST3 COM objects, editor windows) are created, used and destroyed on
  the message thread; scanning runs in a child process.
* `Session::Listener::projectChanged` must not throw; it runs after the edit is committed.

## 8. Session, undo and comments

* All edits are `Session::transact` (the registry opens it for `mutates` commands); nested
  calls join the outer one; `batch` is one transaction. Undo is a snapshot per step, signed
  with the caller (`project.history` shows `by`).
* `ChangeSet` (computed by diffing, never filled in by commands) tells listeners what changed:
  `reset`, `structure`, `tempo`, `settings`, `transport`, `tracks`, `clips`, `slots`,
  `comments`; `audible()` decides whether the engine recompiles.
* Ids come from `Project::allocId` and are never reused, not after undo or a failed command.
* Comments are outside undo: a comment change is no undo step, but it marks the project dirty
  and is broadcast as `ChangeSet::comments`. Anchors follow clip moves and splits. Every change
  is published to `Session::commentFeed()`, which `comment.wait` long-polls. Details:
  ARCHITECTURE.md section 11.

## 9. The plugin seams

| Piece | Where | Role |
|---|---|---|
| `PluginService` | `core/commands/services/PluginService.h` | what core and the UI may ask (known ids, describe, current program) |
| `PluginHost` | `engine/plugins/PluginHost.*` | catalogue, live instance per slot, state, parameters, editors, instrument library |
| `PluginInstances` | `engine/plugins/PluginInstances.h` | what the playback graph sees: processors per slot, readiness for the settle wait |
| `PluginCatalog`, `PluginScanner` | `engine/plugins/` | scan in a child process, cache in `<data>/plugin-cache.json`, blacklist crashers |
| `pluginparams` | `engine/plugins/PluginParameters.*` | parameters by index/id/name; text values (`setText`) checked against what the plugin shows |
| `StereoAdapter`, `PluginPlayHead` | `engine/plugins/` | mono plugins in a stereo graph; transport position for plugins |
| `InstrumentLibrary` | `engine/plugins/InstrumentLibrary.*` | named sounds in `<data>/instruments/` (built-in programs + `instrument.save`) |
| `PluginSelftest` | `engine/plugins/PluginSelftest.*` | the real-plugin check below |

Plugin-specific behaviour lives in small, commented tables in `PluginHost.cpp`, not in `if`s
scattered around: `kKnownSettle` (how long a sample player streams before it plays every note)
and `kReloadProgramAfterState` (plugins such as Hype that load their patch only on a program
change). Add a plugin there, with the evidence in the comment.

**The real-plugin self-test.** Tests never load third-party plugins; this does, on your
machine:

```powershell
build-me/bin/maxdaw --instance me plugin.scan                                  # once, or after installing plugins
build-me/bin/maxdaw --instance me selftest.plugins --timeout 1800              # every scanned plugin
build-me/bin/maxdaw --instance me selftest.plugins --plugins '["vst3:Kontakt 8"]' --dir C:/Temp/shots
build-me/bin/maxdaw --instance me selftest.plugins --builtin --query reverb --no-editor
```

Each plugin is loaded in its own child process (one that crashes or hangs is reported with
the step it reached; `--inProcess` tests inside the host), laid out as stereo, played (notes
with CC1/CC11 for instruments, a sine for effects), its state saved and restored, its editor
opened and screenshot. The result lists `ok`/`failed` per plugin with details, and the
screenshots are in `--dir`. Run it after touching `engine/plugins/`.

## 10. Keeping the docs true

| You changed | Update |
|---|---|
| a command's name, params, summary, details or examples | `scripts/gen-docs.ps1 -BuildDir <dir>` and commit `docs/COMMANDS.md`; the test `e2e.docs/COMMANDS.md is up to date` fails otherwise |
| a contract (RPC, model, threads, render report, comments) | `docs/ARCHITECTURE.md` in the same change |
| something an agent does differently | `docs/AGENT-GUIDE.md`, `docs/COLLABORATION.md`, `docs/MCP.md`; the MCP `initialize` instructions (`kInstructions` in `cli/mcp/McpServer.cpp`, at most 2,048 characters: clients cut the rest) |
| a rule for contributors or agents | `AGENTS.md` (the tool-specific files only point to it) |
| anything a user notices | `CHANGELOG.md` under `## [Unreleased]`; `README.md` and `README.pt-BR.md` (natural Brazilian Portuguese) when a feature appears |

Documentation examples are real: run every command you write down against a host built from
your tree.

## 11. CI and releases

* **CI** (`.github/workflows/ci.yml`, every push to `main` and every pull request): Windows
  2022, `scripts/build.ps1 -Config Release`, `scripts/test.ps1` with a temporary
  `MAXDAW_DATA_DIR` and `MAXDAW_LIVE=off`; pushes to `main` upload `maxdaw.exe`, `maxdaw-host.exe` and
  `maxdaw-open.exe` as artifacts.
* **Release** (`.github/workflows/release.yml`, on a pushed tag `v<x.y.z>`): checks that the
  tag, `project(MaxDaw VERSION ...)` in `CMakeLists.txt` and the `CHANGELOG.md` section agree,
  builds with `-StaticRuntime`, tests, packages `MaxDaw-<x.y.z>-windows-x64.zip` and publishes a
  GitHub release whose notes are that changelog section. Steps for maintainers:
  [CONTRIBUTING.md](../CONTRIBUTING.md#releasing-maintainers).
* Locally: `scripts/build.ps1 -BuildDir build-release -Config Release -StaticRuntime`, then
  `scripts/package.ps1 -BuildDir build-release` (to `dist/`) and
  `scripts/release-notes.ps1 -Version x.y.z`.
