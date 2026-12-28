# AGENTS.md

The entry point for every agent working with MaxDaw: Claude Code, Codex, Cursor, Gemini CLI,
Copilot, local-model agents, MCP-only clients. (`CLAUDE.md`, `GEMINI.md`,
`.github/copilot-instructions.md` and `.cursor/rules/` only point here.) Humans are welcome.

**MaxDaw** is a DAW where AI agents and humans compose **together**. Every capability is a
**command** in one registry, reached by three front-ends that share it: the `maxdaw` CLI,
the MCP server (`maxdaw mcp`) and the GUI. `maxdaw-host.exe` owns the project, the audio
engine, plugins and the window; `maxdaw.exe` is a thin client that talks to it over local
JSON-RPC and starts it when needed; `maxdaw-open.exe` is what a human double-clicks in a
project folder. The human listens and decides; agents write, arrange, mix and measure; both
see each other's edits live and talk through comments anchored to exact places. C++20, JUCE
8, Windows x64.

## Pick your role

| You want to | Read |
|---|---|
| **Use** MaxDaw: compose, arrange, mix with a human | [docs/AGENT-GUIDE.md](docs/AGENT-GUIDE.md), then [docs/COLLABORATION.md](docs/COLLABORATION.md) (the comment queue) |
| Connect an MCP client | [docs/MCP.md](docs/MCP.md) |
| **Develop** MaxDaw: commands, devices, UI, engine | [docs/DEVELOPING.md](docs/DEVELOPING.md), then [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) (the contract) |
| Look up a command | `maxdaw help`, `maxdaw help <group>`, `maxdaw help <command> --text`; [docs/COMMANDS.md](docs/COMMANDS.md) is generated from the same registry |

## Quick start: using it

Needs `build/bin/maxdaw.exe` (build it below) or `maxdaw.exe` from a release zip. Commands
start a headless host when none runs. CLI lines below; over MCP the same commands run through
`maxdaw_run` (see docs/MCP.md).

```powershell
$env:MAXDAW_AUTHOR = "composer"                                        # sign your edits (bash: export MAXDAW_AUTHOR=composer)
maxdaw project.new --name Demo --bpm 92 --key "D minor" --dir C:/Music/Demo
maxdaw track.add --name Keys                                           # -> {"id":"t1",...}: always use the ids you get back
maxdaw instrument.list --tag keys                                      # ready-to-play sounds; plugin.list --kind instrument for plugins
maxdaw track.setInstrument --track t1 --instrument Keys
maxdaw clip.write --track t1 --notes "[D3 F3 A3]:w | [Bb2 D3 F3] | [C3 E3 G3] | [A2 C#3 E3]"
maxdaw media.info --text                                               # where audio and exports go: see the rules below
maxdaw render --spectrogram C:/Temp/mix.png                            # agents cannot hear: read lufs, truePeakDb, perTrack, spectrum, warnings
maxdaw project.overview --text                                         # the whole project and its open comments, in a few lines
maxdaw live.say --message "Vou gravar as cordas" --step 2 --of 5       # tells the human who follows you in MaxDaw Live
maxdaw comment.list                                                    # the human's requests; comment.get --id n7, act, comment.resolve --id n7 --resolution "..."
maxdaw version.save --message "Primeira ideia: acordes no Rhodes"      # saves, and keeps a version in Git
maxdaw host stop --save                                                # saves and ends the host you started; refused while the human works in its window: it stays
```

* stdout is the JSON result only; errors go to stderr as `{"error":{"code","message","hint"}}`
  (the hint says how to recover); exit code 0 ok, 1 failed, 2 usage, 3 host unreachable.
* A line `{"human":...}` on stderr (over MCP: a second text) is the human speaking to you while you
  work: read it, answer with `live.reply`, change course. Scripts must not throw stderr away. After
  a stop, edits and renders are `E_STATE` until you have read it
  ([docs/AGENT-GUIDE.md](docs/AGENT-GUIDE.md) section 12).
* Time is in beats (quarter notes) from beat 0; bars are 1-based (`--bars 5-6`, `--at 5.3`).
  Ids (`t1`, `c4`, `p2`, `n7`) are never reused, so expect gaps.
* `maxdaw host start --gui` shows the window on the same host, so the human watches you work.
  `--instance <name>` / `MAXDAW_INSTANCE` picks a host (`default` without either);
  `maxdaw host list` shows the running ones and their projects; over MCP the `instance` of
  `maxdaw_run` goes to one. What the human opens, edits, saves or plays in the window is theirs until
  they close it: work in it (`project.open` of it joins them, `alreadyOpen`), but another project in
  its place, `host.hideWindow` or `host stop` is `E_STATE`, and so is opening it in a second MaxDaw.
* Subjective choices (sound, voicing, how busy) belong to the human: ask with
  `comment.add --tags question --message "..."` and wait with `comment.wait`.

**Four rules for every project** (how and why: [docs/AGENT-GUIDE.md](docs/AGENT-GUIDE.md)
sections 2 and 5):

1. **Audio never goes into Git or the project folder.** Recordings, imports, exports and older
   exports belong in the media folder, best on a separate SSD with free space. When you start on
   a project run `media.info --text`, tell the human what it recommends and let them choose the
   drive; then `media.set --root "E:/MaxDaw Media"`, and `media.move` if the project already has
   audio.
2. **Versions go into Git with `version.save --message "..."`**, after each meaningful step, in
   the human's language; `version.list` shows them, `version.restore` goes back. It commits the
   project's files only, in a repository of its own or in one that holds a collection of songs.
   Never push unless asked.
3. **To show a project**, run `maxdaw open C:/Music/Demo` and tell the human they can double-click
   `Open in MaxDaw.exe` in its folder. Never write `.cmd`, `.bat` or `.ps1` launchers; existing
   projects get theirs with `project.prepare --dir C:/Music --recursive`.
4. **While an export runs, everything is locked** (`E_STATE`): wait, follow it with
   `render.status`, and `render.cancel` only your own. `render --keepPrevious` keeps the mix it
   replaces in the media folder's `history/`.

## Quick start: developing it

```powershell
scripts/build.ps1 -BuildDir build-me                     # first run fetches JUCE, json, Catch2, FST into .deps/ (~5-10 min)
scripts/build.ps1 -BuildDir build-me -Target maxdaw_core_tests
scripts/test.ps1  -BuildDir build-me                     # all tests (CTest); -Filter '^core\.' | '^engine\.' | '^ui\.' | e2e | docs
scripts/gen-docs.ps1 -BuildDir build-me                  # after ANY command change: regenerates docs/COMMANDS.md
```

The scripts import the Visual Studio 2022 toolchain themselves (`cl`, `cmake`, `ninja` are not on
`PATH`). Binaries land in `<build>/bin`. Use your own build directory and host instance, and
stop the hosts you start (`maxdaw --instance me host stop --discard`). VST2 hosting is on by
default (`MAXDAW_VST2`, interface headers from FST fetched into `.deps/`, see
`third_party/vst2-fst-shim`); `-DMAXDAW_VST2=OFF` turns it off (VST2 files are then listed
under `skipped` by `plugin.scan`), `-DMAXDAW_VST2_SDK_DIR=<folder with Steinberg's
pluginterfaces/vst2.x>` uses Steinberg's headers instead. Style: `.clang-format`,
`.editorconfig`; LF line endings (PowerShell scripts CRLF).

## Repository map

```
src/core/       maxdaw_core: model, project.json, notation, session/undo, comments, command registry,
                model commands (commands/<Family>Commands.cpp), engine service interfaces, RPC, MIDI files;
                live/: MaxDaw Live, the files through which the human follows the agents
src/engine/     maxdaw_engine: plugin host + instrument library, playback graph, built-in devices,
                audio/MIDI devices + transport, offline render + analysis, engine commands
src/ui/         maxdaw_ui: the JUCE window (arrange, piano roll, mixer, comments) and ui.* commands;
                live/: the window of MaxDaw Live
src/host/       maxdaw-host.exe: session + engine + RPC server + window; --live: MaxDaw Live instead
src/launcher/   maxdaw-open.exe: copied into every project folder as "Open in MaxDaw.exe"
src/cli/        maxdaw.exe: the CLI; mcp/ is the MCP server
tests/          core/, engine/, ui/, e2e/ (Catch2; CTest names <suite>.<test case>)
docs/           ARCHITECTURE (contract), AGENT-GUIDE, COLLABORATION, MCP, DEVELOPING, COMMANDS (generated)
scripts/        build, test, gen-docs, package, release-notes (PowerShell)
cmake/, third_party/, examples/demo (a small project), .github/ (CI, release, templates)
```

## Non-negotiable rules

1. **One command registry.** Every capability is a command, the same for CLI, MCP and GUI. No
   feature exists only in the window, only in the CLI or only over MCP; the GUI edits by running
   commands. Command families are found by file name (`<Family>Commands.cpp`): there is no
   central list to edit.
2. **Own your module.** Plug in through your module's entry point (docs/DEVELOPING.md section 2);
   never edit `Engine.h/.cpp` to add one. Dependencies point `core <- engine <- ui <- host`,
   `core <- cli`, never back. The UI and core reach the engine only through
   `core/commands/services/*Service.h` and commands: no engine-internal headers
   (`engine/plugins/...`, `engine/graph/...`) in `src/ui` or `src/core`, and no UI-specific
   additions to them.
3. **Threads.** The `Session` lives on the message thread. Worker commands read
   `snapshotOnMainThread()`, never mutate, never run in a batch. The audio thread never locks,
   allocates or touches the model. Listeners never throw.
4. **Tests with every change**, in `tests/core`, `tests/engine`, `tests/ui` or `tests/e2e`.
   Tests never need a third-party plugin or an audio device. MSVC: never put a raw string
   literal inside a Catch2 `CHECK`/`REQUIRE`.
5. **Docs stay true.** Changed a command: `scripts/gen-docs.ps1` (a test fails on a stale
   `docs/COMMANDS.md`). Code and `docs/ARCHITECTURE.md` disagree: fix one in the same change.
   User-visible change: a line under `## [Unreleased]` in `CHANGELOG.md`. Examples in docs are
   run against a real host before they are written down.
6. **Zero warnings** at `/W4` in our code; no TODO stubs or placeholder code; comments explain
   constraints the code cannot show.
7. **UTF-8 everywhere.** Names, comments, notation, paths and output round-trip accents
   (`"Refrão"`, `"virada mais agressiva"`); the human speaks Brazilian Portuguese.
8. **Token-cheap, unambiguous I/O.** Terse results (ids and what changed), stable short ids,
   errors with a code and one actionable hint, summaries of at most 80 characters, every param
   described, file params as `schema::path`, a `--text` form where a human-readable one helps.
9. **Agent edits are visible to the human.** Everything goes through the `Session`, so the
   window repaints, the status bar names the change, and undo steps are signed (`by`). Agents
   sign with `MAXDAW_AUTHOR`, one name per agent.
10. **Shared machines.** Your own build directory and `--instance`; never use, stop or build into
    someone else's (`default` and `build/` belong to the human); stop every host you started.
    **Delete your build directory when you finish** (each one is ~3 GB): only `build/` stays in the
    repository folder. Same for scratch projects and renders you created.

## Where to find what

| Topic | Where |
|---|---|
| Every command, params, examples | `maxdaw help <command> --text`, docs/COMMANDS.md |
| Note notation (full grammar) | `maxdaw help clip.write`; cheat-sheet in docs/AGENT-GUIDE.md section 3 |
| Media folder, versions in Git, showing a project | docs/AGENT-GUIDE.md section 2; how it works: docs/ARCHITECTURE.md section 6 |
| Instruments, sample players, BBC SO CC1/CC11, `instrument.save` | docs/AGENT-GUIDE.md section 4 |
| Render/analyze fields, mix targets, the export lock | docs/AGENT-GUIDE.md section 5, `maxdaw help render` |
| Comments, questions, `comment.wait` | docs/COLLABORATION.md, docs/ARCHITECTURE.md section 11 |
| MaxDaw Live: saying what you do, the human's messages | docs/AGENT-GUIDE.md section 12, docs/ARCHITECTURE.md section 12 |
| MCP clients, tools, environment | docs/MCP.md |
| Processes, RPC, project.json, threading, engine | docs/ARCHITECTURE.md |
| Adding a command, device, UI component, test | docs/DEVELOPING.md |
| Releases, pull requests | CONTRIBUTING.md, docs/DEVELOPING.md section 11 |
| What changed | CHANGELOG.md |

| Environment variable | Meaning |
|---|---|
| `MAXDAW_AUTHOR`, `MAXDAW_AUTHOR_KIND` | who you are (`--author`, `--as agent\|human`); default `cli` / `agent` |
| `MAXDAW_INSTANCE` | which host (`--instance`); default `default` |
| `MAXDAW_DATA_DIR` | data root (default `%USERPROFILE%\.maxdaw`: settings, plugin cache, instruments, instances); host and clients must agree |
| `MAXDAW_MEDIA_DIR` | the media folder of a host started with it: an existing folder, wins over `media.set` |
| `MAXDAW_AUDIO=off` | a host started with it opens no audio device (render still works) |
| `MAXDAW_SONG` | name of the song you work on, for MaxDaw Live; set it before you start hosts for it |
| `MAXDAW_LIVE=off` | no part in MaxDaw Live: for tests and tries, not for work the human follows |
| `MAXDAW_LIVE_DIR` | its folder, an absolute path (default `%USERPROFILE%\.maxdaw\live`, whatever `MAXDAW_DATA_DIR` says) |
| `MAXDAW_LANG=en\|pt` | language of MaxDaw Live (default: that of Windows) |
| `MAXDAW_MCP_TOOLS=all` | the MCP server also lists every command as its own tool |
