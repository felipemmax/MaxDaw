<p align="center">
  <img src="assets/banner.svg" alt="MaxDaw — the agent-first DAW" width="100%">
</p>

<p align="center">
  <a href="https://github.com/felipemmax/MaxDaw/actions/workflows/ci.yml"><img alt="CI" src="https://github.com/felipemmax/MaxDaw/actions/workflows/ci.yml/badge.svg"></a>
  <a href="LICENSE"><img alt="License: AGPL-3.0" src="https://img.shields.io/badge/license-AGPL--3.0-4f9dde"></a>
  <img alt="C++20" src="https://img.shields.io/badge/C%2B%2B-20-8f6cf2">
  <img alt="JUCE 8" src="https://img.shields.io/badge/JUCE-8-72dcf7">
  <img alt="Platform: Windows" src="https://img.shields.io/badge/platform-Windows-555">
  <img alt="MCP server" src="https://img.shields.io/badge/MCP-server-46a758">
  <a href="https://github.com/felipemmax/MaxDaw/releases/latest"><img alt="Latest release" src="https://img.shields.io/github/v/release/felipemmax/MaxDaw?color=4f9dde&label=download"></a>
</p>

<p align="center">
  <b>English</b> · <a href="README.pt-BR.md">Português</a>
</p>

**MaxDaw** is a digital audio workstation built for AI agents and the humans who work with
them. Everything the DAW can do is a **command** in one registry, and the same commands are
reachable from a **CLI**, an **MCP server** and the **GUI**. An agent composes, arranges and
mixes; you watch, tweak and play along — in the same project, at the same time.

![MaxDaw arrange view with mixer](docs/images/screenshot-mixer.png)

## Why

DAWs are built for mouse and eyes. Agents have neither: they have text, and they cannot
hear. MaxDaw is designed around that:

- **One command registry.** No feature exists only in the GUI. A drag in the window and a
  line from an agent are the same command, with the same undo.
- **Token-efficient.** Short stable ids (`t1`, `c4`, `p2`), a compact note notation,
  terse JSON results and errors that carry a `hint` for the next try.
- **Agents cannot hear, so MaxDaw measures.** Offline render returns peak, RMS, LUFS,
  spectrum balance, stereo width, clipping and silence, per track; it can also draw
  waveforms, spectrograms, piano rolls and screenshots of the window for the agent to read.
- **Text project format.** A project is a folder with a diffable `project.json`, ready for Git.
  Audio stays out of it, in a media folder on the drive you choose.
- **Headless and deterministic.** Everything works with no window and no audio device;
  rendering the same project always gives the same result.

## Features

| | |
|---|---|
| **Composition** | MIDI clips, a compact text notation for notes, chords and drums, quantize, humanize, transpose, velocity and CC editing, music theory helpers (scales, chords, GM drums) |
| **Sound** | Built-in synth, drum and sampler instruments with a library of ready-to-play presets; built-in effects (EQ, compressor, limiter, reverb, delay, chorus, gain); VST3 and VST2 plugin hosting (VST2 through the open FST headers, can be switched off at build time) with scan, parameters, presets and editor windows; sample-player sounds (Kontakt, BBC Symphony Orchestra) set up once and reused by name |
| **Mixing** | Volume, pan, mute/solo, sends, sidechain, separate plugin outputs, master bus, automation, markers, tempo and time-signature maps |
| **Audio** | Realtime playback and recording, audio and MIDI device selection, metronome, MIDI import/export |
| **Render & analysis** | Offline bounce to WAV/FLAC with stems; loudness, true peak, spectrum, stereo and per-track levels; waits for sample players to finish loading before it plays (render settle) and warns about instruments or notes that made no sound; a card shows the progress while MaxDaw is locked, whoever started the export, so the file is exactly the project you see |
| **Projects** | A double-click on `Open in MaxDaw.exe` in the project folder opens it; versions with a message, kept in Git, and back to any of them; audio, exports and older exports in a media folder, best on a separate SSD |
| **Collaboration** | Comments anchored to the project, a bar range, a track, a clip, a few notes or a plugin parameter, with replies, questions and resolutions; agents work through them as a queue and the human sees every agent edit live |
| **MaxDaw Live** | A window in which you follow the agents while they compose and record: progress, notes and recordings as they are made; listen to the song so far without disturbing them, and tell them what to change while they work |
| **GUI** | Arrange view, piano roll with velocity lane, mixer, comments panel — all driving the same commands |
| **Agents** | CLI with JSON I/O and meaningful exit codes, stdio MCP server, atomic `batch`, undo/redo, project overview in one call, progress reports for long commands, screenshots of the window |

![MaxDaw piano roll](docs/images/screenshot-pianoroll.png)

> **Status: early development (0.1).** The core model, command registry, CLI, MCP server,
> audio engine, built-in instruments, plugin hosting, render and the main GUI views work.
> Expect rough edges and breaking changes. Windows only for now.

## Download (just use it)

1. Go to the **[latest release](https://github.com/felipemmax/MaxDaw/releases/latest)** and
   download `MaxDaw-<version>-windows-x64.zip`.
2. Unzip it anywhere (your Desktop, `C:\Programs\MaxDaw`, a USB stick…).
3. Double-click **`MaxDaw-App.exe`**. Nothing to install, no extra runtime needed.

Windows 10/11, x64. Windows SmartScreen may warn the first time because the program is not
signed: click *More info → Run anyway*. The zip also has `maxdaw.exe` for the command line
and MCP, the demo project and a short `README.txt`. To update, replace the folder with the
new one; your projects and settings are stored elsewhere.

## Build from source

**Requirements**

- Windows 10/11, x64
- [Visual Studio 2022](https://visualstudio.microsoft.com/vs/) with the **Desktop development
  with C++** workload (it includes CMake and Ninja)
- Git and PowerShell 7 (`pwsh`) or Windows PowerShell
- About 2 GB of disk for dependencies and the build

**Build**

```powershell
git clone https://github.com/felipemmax/MaxDaw.git
cd MaxDaw
scripts/build.ps1        # first run downloads JUCE, nlohmann_json and Catch2 into .deps/
scripts/test.ps1         # optional: run the test suite
```

The binaries land in `build/bin`:

| Binary | What it is |
|---|---|
| `maxdaw-host.exe` | Owns the project, audio engine, plugins and the window. Started for you when needed. |
| `maxdaw.exe` | Thin client: the CLI and the MCP server. Talks to the host over local JSON-RPC. |
| `maxdaw-open.exe` | Copied into every project folder as `Open in MaxDaw.exe`. Keep it next to `maxdaw-host.exe`. |

Add `build/bin` to your `PATH` to type `maxdaw` from anywhere. To make the same portable
zip as the Releases page: `scripts/build.ps1 -BuildDir build-release -Config Release
-StaticRuntime`, then `scripts/package.ps1`.

## Your first song in two minutes

```powershell
maxdaw project.new --name First --bpm 100 --dir C:/Music/First

maxdaw track.add --name Keys                                  # -> {"id":"t1",...}
maxdaw track.setInstrument --track t1 --instrument "Warm Pad"
maxdaw clip.write --track t1 --notes "[C4 E4 G4]:w | [A3 C4 E4] | [F3 A3 C4] | [G3 B3 D4]"

maxdaw track.add --name Drums                                 # use the id it returns
maxdaw track.setInstrument --track <id> --instrument "Deep 808"
maxdaw clip.write --track <id> --notes "(kick:e hh snare hh)*8"

maxdaw fx.add --track t1 --plugin builtin:reverb
maxdaw project.overview --text      # the whole project in a few lines
maxdaw render                       # -> renders/First.wav, plus loudness and balance
maxdaw host start --gui             # open the window on the same project
maxdaw project.save                 # from now on: double-click "Open in MaxDaw.exe" in its folder
```

Ids such as `t1` or `c4` come back from every command and are never reused, so always use
the id a command returned. `maxdaw instrument.list --tag bass` shows the available sounds,
`maxdaw help` lists every command, and [`docs/COMMANDS.md`](docs/COMMANDS.md) is the full
reference.

### Note notation in one minute

```text
C4:q E4 G4        notes: pitch + duration (w h q e s t), durations are sticky
[C4 E4 G4]:h      a chord
r:e               a rest
C4:q!mf           velocity (!1..!127 or ppp..fff)
(kick:e hh)*4     repeat a group; drum names: kick snare hh ohh clap crash ride ...
|                 bar line (checked against the time signature)
```

`maxdaw help clip.write` has the complete grammar.

## Your projects, audio and versions

- **Open a project** with a double-click on **`Open in MaxDaw.exe`** in its folder; every save puts
  it there. You can also drop the folder on `MaxDaw-App.exe`. A project that is open already, also
  by your agent, comes up in the same window. On a new computer open MaxDaw once first, so that the
  launcher knows where it is. Projects made with an older version get theirs, a whole collection
  at once, with `maxdaw project.prepare --dir C:/Music --recursive`.
- **Choose where audio lives**: *File > Media folder...* shows your drives and recommends one, best
  a separate SSD with free space. Recordings, exports and older exports of every project go there,
  and *Move this project's audio there* takes along what a project already has. Without a media
  folder they stay in the project folder.
- **Keep versions**: *File > Save version...* (Ctrl+Alt+S) keeps notes, sounds, mix and comments
  under a message, *Versions...* goes back to any of them. They are ordinary Git commits, in a
  repository of the project's own or in the one its folder is in (one for all your songs works
  too). Audio is never committed and nothing is pushed. Needs [Git](https://git-scm.com); the rest
  of MaxDaw works without it.
- **Export audio** (Ctrl+Alt+R): the card shows how far it is and nothing can be edited until it
  ends; *Cancel* leaves the older file as it was, and *Keep the previous version* moves it to the
  media folder's `history`.

Your agent knows all this too, and does it with the same commands (`media.info`, `version.save`,
`maxdaw open`, `render.status`, ...).

## Use it from an AI agent (MCP)

`maxdaw mcp` is a stdio MCP server with six tools: `maxdaw_overview`, `maxdaw_help`,
`maxdaw_run`, `maxdaw_comments`, `maxdaw_write_notes` and `maxdaw_render`.
[`docs/MCP.md`](docs/MCP.md) has the exact setup for Claude Code, Claude Desktop, Codex CLI,
Cursor, VS Code with Copilot and Gemini CLI, and a sample session.

**Claude Code**

```powershell
claude mcp add maxdaw -- C:/path/to/MaxDaw/build/bin/maxdaw.exe mcp
```

**Claude Desktop, Cursor and other MCP clients** — add to the client's MCP config:

```json
{
  "mcpServers": {
    "maxdaw": {
      "command": "C:/path/to/MaxDaw/build/bin/maxdaw.exe",
      "args": ["mcp"]
    }
  }
}
```

Then ask for music: *"Make a 16-bar lo-fi loop at 82 bpm with Rhodes chords, a sub bass and
a dusty drum groove, then render it and tell me if the mix is balanced."* Run
`maxdaw host start --gui` to watch the agent work in the window and edit along with it.

To ask for a change at an exact spot, select it in the window and press **Ctrl+Alt+M**
(*Add comment*): "fill mais agressivo" on the drums in bars 5-6, "voicing embolado" on two
notes. The agent reads its open comments, does the work, and resolves each one with a
sentence saying what it changed; when it needs a decision from you, it asks with a question
comment. See [`docs/COLLABORATION.md`](docs/COLLABORATION.md).

Agents that prefer a shell can use the CLI directly: stdout is the JSON result, errors go to
stderr as `{"error":{"code","message","hint"}}` (and what you say in MaxDaw Live as
`{"human":...}`), and the exit code is 0 ok, 1 command failed, 2 usage, 3 host unreachable.
`maxdaw batch` runs many commands as one atomic undo step. Every agent, whatever its tool, starts
at [`AGENTS.md`](AGENTS.md).

### Follow the agent while it works: MaxDaw Live

Agents often work out of sight, in several MaxDaws without a window at once. **MaxDaw Live** shows
all of it in one place, and nothing you do in it holds them up:

- **See** the song and below it a line for each instrument, whichever MaxDaw works on it: what is being
  written and recorded and how far it is; and in one place what the agent does, why, and what comes next.
- **Hear the song**: the newest mix, or the parts together. *M* mutes an instrument, *S* lets you hear it
  alone among the lines, the arrow plays it by itself; a click in the waveform goes to that place.
- **Live** lets you hear each recording while the agent makes it, alone or *With the song*; it starts off.
- **Talk to the agent**: write in the box at the bottom and press *Send*. It gets the message with its
  next command and can answer. *Stop and send* also ends the recording that runs, and the agent cannot
  go on before it has read you; with nothing written it waits for your next word. Drag over the notes first to say which bars you mean.

It opens by itself when an agent begins to work without a window on screen (*Options* switches that off; once
you close it, it stays closed for 12 hours). To open it yourself at any time, get an icon for it: *Options >
Icon on the desktop*, or `maxdaw live.shortcut`, or ask your agent for it. A double-click on it brings the
window back, and you can pin the window to the taskbar. *View > Follow the agents (MaxDaw Live)* in a MaxDaw
window and `maxdaw live` open it too. It speaks Portuguese on a Portuguese Windows, and English otherwise.

## Host and data

- One host owns one open project. The CLI starts a headless host when none is running;
  `maxdaw host start --gui` shows the window on that same host.
- `maxdaw host stop --save` (or `--discard`) ends it. An agent needs `--discard` while the human works
  in its window.
- Data (settings, plugin cache, instrument library, running instances) lives in
  `%USERPROFILE%\.maxdaw`; set `MAXDAW_DATA_DIR` to use another folder. `MAXDAW_MEDIA_DIR` sets the
  media folder instead of the window. What MaxDaw Live shows is in `%USERPROFILE%\.maxdaw\live`, with
  copies of the recordings; it cleans up after itself (about a week, at most 2 GB of
  recordings and 4 GB of parts and mixes that agents hand over).
- Several hosts can run side by side with `--instance <name>`; `maxdaw host list` shows them and
  their projects.
- `examples/demo` is a small project you can open with
  `maxdaw project.open --dir examples/demo`.

## Documentation

| Document | For |
|---|---|
| [`AGENTS.md`](AGENTS.md) | The entry point for every agent (and a quick start for humans): using MaxDaw or developing it |
| [`docs/AGENT-GUIDE.md`](docs/AGENT-GUIDE.md) | Composing with MaxDaw as an agent: workflow, media folder and versions, notation, instruments, mixing by measurement, working while the human follows |
| [`docs/COLLABORATION.md`](docs/COLLABORATION.md) | Comments between the human and agents, step by step; talking while the agent works |
| [`docs/MCP.md`](docs/MCP.md) | Connecting MCP clients, the tools, a sample session |
| [`docs/COMMANDS.md`](docs/COMMANDS.md) | Every command, its parameters and examples (generated) |
| [`docs/DEVELOPING.md`](docs/DEVELOPING.md) | Changing MaxDaw: commands, devices, UI, tests, threads, releases |
| [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) | Processes, RPC, project model, threading, undo — the contract |
| [`CONTRIBUTING.md`](CONTRIBUTING.md) | How to contribute |
| [`CHANGELOG.md`](CHANGELOG.md) | What changed in each version |

## Staying up to date

- **[CHANGELOG.md](CHANGELOG.md)** lists what changed in every version; each
  [release](https://github.com/felipemmax/MaxDaw/releases) shows its part as release notes.
- **Get notified:** on the repository page click **Watch → Custom → Releases**, and GitHub
  will tell you (by e-mail or in your notifications) whenever a new version comes out.
- **Feed reader:** subscribe to <https://github.com/felipemmax/MaxDaw/releases.atom>.
- **Every change, not only releases:** <https://github.com/felipemmax/MaxDaw/commits/main.atom>.

## Roadmap

- macOS and Linux builds
- An installer and code signing
- Audio clip editing (warp, fades, comping)
- More built-in instruments and effects
- CLAP plugin support

Ideas and bug reports are welcome in [Issues](https://github.com/felipemmax/MaxDaw/issues).

## Contributing

Contributions are welcome — see [CONTRIBUTING.md](CONTRIBUTING.md). In short: build with
`scripts/build.ps1`, keep `/W4` warnings at zero, add tests, run `scripts/test.ps1`, and
regenerate `docs/COMMANDS.md` with `scripts/gen-docs.ps1` when you change a command.

## License

MaxDaw is free software under the [GNU Affero General Public License v3.0](LICENSE).
It is built on [JUCE](https://juce.com), used under its AGPLv3 option. Third-party
dependencies: [nlohmann/json](https://github.com/nlohmann/json) (MIT),
[Catch2](https://github.com/catchorg/Catch2) (BSL-1.0, tests only) and, for VST2
hosting, [FST](https://git.iem.at/zmoelnig/FST) (GPL-3.0-or-later). Details in
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

VST is a registered trademark of Steinberg Media Technologies GmbH.
