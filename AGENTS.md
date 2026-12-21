# AGENTS.md

How to build, test, use and extend MaxDaw. Written for coding agents; humans are welcome.
`docs/ARCHITECTURE.md` is the contract (read it before changing a public interface);
`docs/COMMANDS.md` is the generated command reference; `docs/COLLABORATION.md` is how an
agent works through the human's comments (`comment.*`, MCP `maxdaw_comments`).

## What this is

An agent-first DAW in C++20 on JUCE 8. Every capability is a **command** in one registry.
Three front-ends call the same registry: the CLI (`maxdaw`), the MCP server (`maxdaw mcp`)
and the GUI. `maxdaw-host.exe` owns the project, engine and window; `maxdaw.exe` is a thin
client that talks to it over local JSON-RPC and starts it when needed.

## Build and test (Windows, Visual Studio 2022)

```powershell
scripts/build.ps1                       # configure (first time) + build everything into ./build
scripts/build.ps1 -Target maxdaw_core_tests
scripts/test.ps1                        # all tests through CTest
scripts/test.ps1 -Filter '^core\.'      # CTest regex; names are <suite>.<test case>
scripts/gen-docs.ps1                    # regenerate docs/COMMANDS.md after changing a command
```

* The scripts load the VS toolchain themselves; nothing needs to be on PATH.
* Dependencies (JUCE 8.0.15, nlohmann_json, Catch2) are fetched once into `.deps/`.
* Working in parallel with someone else? Use your own build directory:
  `scripts/build.ps1 -BuildDir build-<you>` and `scripts/test.ps1 -BuildDir build-<you>`.
* Our own code must compile with zero warnings (`/W4`).
* VST2 hosting is on by default (`MAXDAW_VST2`, headers from FST fetched into `.deps/`, see `third_party/vst2-fst-shim`); `-DMAXDAW_VST2=OFF` turns it off (VST2 files then appear under `skipped`), `-DMAXDAW_VST2_SDK_DIR=<folder with Steinberg's pluginterfaces/vst2.x>` (or that environment variable before the first configure) uses Steinberg's headers instead.
* Binaries land in `<build>/bin`: `maxdaw.exe`, `maxdaw-host.exe`, `maxdaw_*_tests.exe`.

## Using it

```powershell
maxdaw help                      # command names; `maxdaw help track`, `maxdaw help track.add`
maxdaw project.new --name Demo --dir C:/Music/Demo
maxdaw track.add --name Piano
maxdaw project.overview --text   # compact outline: the cheapest way to see the project
maxdaw host start --gui          # open the window on the SAME host the agent is using
maxdaw host stop --save          # or --discard
```

* stdout is the JSON result only. Errors go to stderr as `{"error":{"code","message","hint"}}`.
  Exit code: 0 ok, 1 command failed, 2 usage, 3 host unreachable.
* `maxdaw batch` runs many commands as one atomic undo step (stdin or `--file`).
* MCP: register `maxdaw mcp` as a stdio server. Tools: `maxdaw_help`, `maxdaw_run`,
  `maxdaw_overview`, `maxdaw_comments`, `maxdaw_write_notes`, `maxdaw_render`.
* Identity: your comments, replies and undo steps are signed with `--author <name>` /
  `MAXDAW_AUTHOR` (`--as human|agent` / `MAXDAW_AUTHOR_KIND`); the MCP server uses the
  client's name. When several agents work on one project, give each its own
  `MAXDAW_AUTHOR`: under the shared default (`cli`) `comment.wait` cannot tell your own
  changes from the others' (it then wakes you for both and says so in a `hint`).
* Never leave a `maxdaw-host` you started running after a test session: `maxdaw host stop`.
  Use `--instance <name>` and `MAXDAW_DATA_DIR=<dir>` to stay away from the user's host.
* Data lives in `%USERPROFILE%\.maxdaw` (`MAXDAW_DATA_DIR` overrides). Host and client must
  agree on it, or they will not find each other.

## Adding a command

1. Model-only command: create or extend `src/core/commands/<Family>Commands.cpp`, which
   defines `void register<Family>Commands(CommandRegistry& registry)`.
   Engine command: `src/engine/commands/<Family>Commands.cpp` with
   `void register<Family>Commands(CommandRegistry& registry, Engine& engine)`.
   **Nothing else to edit**: CMake finds the file by name and generates the call. Do not
   add a list of includes or calls anywhere.
2. Copy the style of `src/core/commands/TrackCommands.cpp`: schema via `schema::object`,
   terse results (ids plus what changed), `CommandError` with a code and an actionable hint.
3. `spec.mutates = true` and edit through `context.edit()`; that is one undo step.
4. Add tests in `tests/core/CommandTests.cpp` (or `tests/engine`).
5. Run `scripts/gen-docs.ps1` and commit `docs/COMMANDS.md`; a test fails if it is stale.

Rules the registry enforces at startup (a broken spec throws, so the tests catch it):

* Names are `group.verbCamel`; summary at most 80 characters; every param has a description.
* A param that names a file or directory uses `schema::path`. Clients resolve relative
  paths against their own working directory; the host rejects relative ones.
* Reserved param names (taken by the front-ends): `json pretty text instance timeout help
  autostart noAutostart gesture as`.
* A command cannot be both `Worker` and `mutates`. A long-running command does its slow
  part on the worker thread, reading `session.snapshotOnMainThread()`, then applies the
  result with a separate Main command through `session.callOnMainThread(...)`.
* Commands that replace the project or end the host set `allowInBatch = false`.

## Rules of the model

* Beats (quarter notes, `double`) are the time unit everywhere.
* Ids (`t1`, `c4`, `p2`, ...) come from `Project::allocId` and are **never reused**; the
  counter does not go back on undo or after a failed command, so expect gaps.
* All edits go through `Session::transact` (the registry does this for `mutates`
  commands). A transaction that leaves the project invalid is rolled back.
* `Session::Listener::projectChanged(changes, before)` must not throw.
* The GUI holds no project state. A drag issues the same command repeatedly with one
  `gesture` key per drag, which folds the whole drag into one undo step:
  `registry.run(context, "track.set", {{"id", id}, {"volumeDb", db}, {"gesture", key}})`.

## Where things plug in (no shared files to fight over)

| You are building | You own | Entry point |
|---|---|---|
| Plugin hosting | `src/engine/plugins/` | `createPluginModule` in `plugins/PluginModule.cpp` |
| Audio/MIDI devices | `src/engine/io/` | `createDeviceModule` in `io/DeviceModule.cpp` |
| Transport, recording | `src/engine/io/`, `graph/` | `createTransportModule` in `io/TransportModule.cpp` |
| Offline render, analysis | `src/engine/render/` | `createRenderModule` in `render/RenderModule.cpp` |
| Engine commands | `src/engine/commands/` | `<Family>Commands.cpp` |
| Model commands | `src/core/commands/` | `<Family>Commands.cpp` |
| An interface core/UI needs from the engine | `src/core/commands/services/<X>Service.h` | |
| GUI | `src/ui/` | `createMainWindow` in `ui/MainWindow.cpp` |
| MCP | `src/cli/mcp/` | `runMcpServer` |

Each `*Module.cpp` starts as a stub returning `nullptr`; replace the stub in your module,
never `Engine.cpp`. Dependency direction: `core <- engine <- ui <- host`, `core <- cli`.

## Conventions

* `.clang-format` and `.editorconfig` describe the style; LF line endings (PowerShell
  scripts are CRLF).
* Comments explain constraints that are not obvious from the code, nothing else.
* If code and `docs/ARCHITECTURE.md` disagree, fix one of them in the same change.
* User-visible changes get a line under `## [Unreleased]` in `CHANGELOG.md`; releases are
  published by pushing a `v<version>` tag (see "Releasing" in `CONTRIBUTING.md`).
* Tests never need third-party plugins or an audio device.
