# Changelog

All notable changes to MaxDaw are listed here, newest first. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and versions follow
[Semantic Versioning](https://semver.org/) (before 1.0, minor versions may break things).

Each release on GitHub shows its section of this file as the release notes. To be
notified of new versions, click **Watch → Custom → Releases** on the
[repository page](https://github.com/felipemmax/MaxDaw), or subscribe to the feed
<https://github.com/felipemmax/MaxDaw/releases.atom>.

## [Unreleased]

## [0.5.1] - 2026-12-28

**After updating:** a MaxDaw Live window that is open stays the one of 0.5.0. Close it and open it again, with
*View > Follow the agents (MaxDaw Live)* or `maxdaw live`; from then on there is an icon for it, too.

### Added

- **An icon for MaxDaw Live on the desktop.** *Options > Icon on the desktop* in the window, or
  `maxdaw live.shortcut`: a double-click opens the window at any time, or brings it to the front, also when no MaxDaw
  is on the screen to open it from. It can be pinned to the taskbar, and opens the MaxDaw that you have opened
  last, so it goes on working after an update.

### Fixed

- The MaxDaw Live window pinned to the taskbar opened an empty MaxDaw. It opens MaxDaw Live now; a button that was
  pinned before has to be pinned again.
- While an agent mixed the song, MaxDaw Live showed it as a recording of every single instrument at the same
  time. It now says *Mixing the song*, and the new mix grows over the song at the top; the lines of the
  instruments show only what is recorded of them, also when the agent solos a bus or mutes most of the others. An
  instrument recorded like that is no longer kept as the newest mix of the song.
- When several agents started the same MaxDaw at once, the note that it was still starting could stay behind.

## [0.5.0] - 2026-12-28

**After updating:** a MaxDaw Live window that is open stays the one of 0.4.0. Close it and open it again with
*View > Follow the agents (MaxDaw Live)* or `maxdaw live`; once closed, it does not come back by itself for 12
hours. MaxDaws that agents have started before go on as they are; their recordings are heard when they are finished.

### Added

- **MaxDaw Live has a new window.** The song itself is at the top, with its waveform, its bars and one
  large button that plays it. Below it is one line for each instrument, by families, whichever of
  the agents' many MaxDaws works on it: its notes or its waveform, what is recorded and what is not.
- **Mute, solo, or play one instrument by itself**, also while the song plays: the buttons on each line.
  It works with the parts and recordings of the agents and, in a project that was put together of audio, at
  once with its tracks, also when no MaxDaw has it open any more. For agents: `live.listen --only`
  and `--without`.
- ***Live* plays a recording while the agent makes it**, from its first seconds on, and its waveform grows
  on its line. *With the song* lets the other instruments play along (`live.set --sound --withSong`).
- **What the agent thinks is in one place** for the whole song: what it does, why, what comes next and at
  which step it is. For agents: `live.say --next`.
- A click in the song's waveform goes to that place and plays from there.

### Changed

- *Recordings* is now called *Live*. The version of now of a song is rendered with each
  instrument by itself when some have no recording of their own and there is the memory for it.
- Runs of small steps in what happened are folded to the last three; a click shows them all.
- Closing MaxDaw Live deletes the version of now that it has rendered.
- A flag that takes a list can be given more than once: `--only Violas --only "Oboé"`. Before, the last one counted.

## [0.4.0] - 2026-12-28

### Added

- **Open a project with a double-click.** Every saved project folder has `Open in MaxDaw.exe`.
  A project folder can also be dropped on `MaxDaw-App.exe`. A project that is already open, also by
  an agent, comes up in the same window; nobody's open work is replaced. A splash shows while the
  project and its plugins load, and what goes wrong is said in a message box.
- `maxdaw open <folder>` does the same from the command line; `maxdaw host list` (`host.list`)
  shows the running hosts and their projects.
- MCP: `maxdaw_run` takes an `instance`: this call and all later ones work in that MaxDaw, such as
  the one whose window the human has open. A name that does not run yet starts one.
- **Media folder.** Audio, exports and older exports can live on another drive, best a separate
  SSD, away from the project folder: *File > Media folder...*, `media.info` (sizes, drives and a
  recommendation), `media.set`, `media.move` (copies, compares, and only then deletes). Files at the
  old place are still found. A copy of a project, a second clone or a worktree gets a media folder of
  its own and still finds the recordings of the others; saving copies the ones it uses (up to 200 MB,
  `media.move` copies more). The worktrees of a repository find each other's recordings with and
  without a media folder, and merging one, or a clone, does not conflict over where its audio is. `media.move`
  leaves a copy of what another project may still need where it was; what this one recorded or
  exported itself moves.
- **Versions in Git**: *File > Save version...* (Ctrl+Alt+S) and *Versions...*, `version.save`,
  `version.list`, `version.restore`. A project can have its own repository or be one of many songs
  in a larger one. Audio is never committed, nothing is pushed, and hooks and programs named by
  a repository do not run; files that such a program should encrypt (git-crypt) are refused, not
  committed as they are. Several MaxDaws can save versions in one repository at the same time.
  Needs Git.
- `project.prepare --recursive` gives existing projects their launcher and `.gitignore`.
- **While audio is exported** a card shows the file, the progress, the time left and *Cancel*,
  whoever started it, also in the window's title and on the taskbar button. When it was the human's
  it ends with the length, loudness, true peak and warnings, *Show in folder* and *Play*.
- `render.status` and `render.cancel`; the new error code `E_CANCELLED`.
- `render --keepPrevious` (*Keep the previous version*) moves the export it replaces to the media
  folder's `history`, named with the time it was written.
- **MaxDaw Live: follow the agents while they compose and record.** One window for everything they do,
  also in many MaxDaws without a window at once: the notes as they are written, what is being recorded
  and how far it is, the step the agent says it is at, and every recording to play again. It opens by
  itself when an agent begins to work out of sight, or with *View > Follow the agents (MaxDaw Live)*,
  `maxdaw live`, `live.show`. In Portuguese on a Portuguese Windows.
- *Hear the song* plays the newest mix, or all finished parts together, without touching the agent's
  MaxDaw. A song that was changed since can be rendered as it is now, by a second MaxDaw. *Recordings*
  mutes and unmutes hearing each recording when it is made. Ctrl+Space and Ctrl+M do the same.
- **Talk to the agent while it works.** What you send arrives with its next command: the CLI prints
  `{"human":...}` on stderr, the MCP server adds a second text. *Stop and send* cancels the recording that
  runs, and edits, renders and analyses are `E_STATE` until the agent has read you; with nothing written
  it waits until you write or press *Go on*. A comment written in
  the window of a MaxDaw an agent works in reaches it the same way.
- For agents: `live.say` (what they do, finished parts, mixes), `live.messages`, `live.reply`,
  `live.status`, `live.tell`, `live.listen`, `live.set`. They need no host and start none. `MAXDAW_SONG`
  names the song, `MAXDAW_LANG` the language, `MAXDAW_LIVE=off` stays out of it.
- `project.snapshot` writes a copy of the open project as it sounds now, unsaved changes and plugin
  states included, to open it in another MaxDaw.
- `ui.showDialog` opens a dialog of the window for the human or for a screenshot.
- *File > Show project folder* and *Show exports folder*.

### Changed

- **MaxDaw is locked while audio is exported**, for the human and for agents: edits, undo, playback
  and closing fail with `E_STATE` until it ends. Reading, comments and saving go on. A recording in
  progress is stopped and its take kept.
- *File > Render...* is now *File > Export audio...*. Exports go to the media folder when there is
  one and keep accents and spaces in their names (`Canção Teste.wav`). A cancelled or failed export
  leaves the older file as it was.
- Saving, and `host stop --save`, no longer overwrite a project that Git, another MaxDaw or an
  editor changed on disk meanwhile: `project.reload` takes over what is there, `--overwrite`
  replaces it. `project.reload` also takes over changed plugin sounds.
- **The project in the window is the human's** from the moment they open, edit, save, play or record
  it there until they close the window, also when an agent had it open first. Agents go on working in
  it, but their `project.new`, their `project.open` of another project and their `host stop` are
  refused unless `--discard` is given. Their `host.hideWindow` and `project.save --dir` to another
  folder always are: the copy would take the project's place. The error says when there are unsaved
  changes. An agent's `project.open` of that same project joins the human (`alreadyOpen`) instead of
  loading it again.
- An agent's `project.open` of a project that another running MaxDaw has open is refused and names
  that one. `--discard` opens it a second time (`alsoOpenIn`).
- `project.new` and `project.open` say when `--discard` dropped something (`discardedUnsavedChanges`).
- A project begun without a name is called like its folder from the first save on, in the window's
  title and in its exports, instead of "Untitled". Undo does not take the name back.
- Imported audio gets a few characters of its content's hash in the name (`vox-3fa2c1.wav`) when
  another copy of the song may have another file of that name.
- A built-in sampler that plays a file of the project finds it there also on another computer, and
  after the project folder was renamed, copied or cloned under another name.
- `project.open`, `project.reload` and `version.restore` say which recordings and samples are not
  there (`warnings`), and so does the window when a project is opened in it.
- `project.save` and `version.save` list under `problems` what could not be written next to the
  project (the launcher, `.gitignore`); the window shows it once.
- Closing the window of a MaxDaw an agent started asks about unsaved changes too.
- Logging off waits for the human's export, and an agent's `host stop` is refused while that export
  waits for its turn.
- MCP: `render.status`, `render.cancel` and `ping` are answered while a render runs, and a call the
  client cancels stops its render. When the human closed the window or opened another
  project in it, a client's calls are refused until it chooses a project, instead of going on in an
  empty or a wrong one. The server's instructions tell agents about the media folder,
  versions, opening projects and the export lock.
- The export dialog offers 16 and 24 bit for FLAC.
- `ui.screenshot` reports `exportCard` when an export's card covers the window.

### Fixed

- `host stop` ends an analysis that runs or waits, instead of failing after 15 seconds.
- *Save project as...* no longer replaces audio of the same name in the target folder.
- `clip.add` of an export of the project copies it to `audio/`, so the next export does not change
  the clip.
- A project that cannot be opened from the window says why, and so do files dropped on the
  arrangement that cannot be imported.
- Two MaxDaws no longer run under one instance name when `MAXDAW_DATA_DIR` is written in two ways
  (`d:/data` and `D:/Data`).

## [0.3.0] - 2026-12-24

### Added

- Sidechain: `fx.setSidechain --slot p9 --from t1` lets one track drive an effect on
  another, such as a kick ducking a pad. Works with `builtin:compressor` and with
  third-party effects that have a sidechain input, and is delay-compensated.
- Separate outputs of an instrument: `plugin.setOutput --slot p1 --output 2 --to new` puts
  an extra output on its own track. `builtin:drums` has one per group of pieces (kick,
  snare, hi-hat, toms, cymbals, percussion); multi-output samplers work too.
- `plugin.buses` lists a plugin's sidechain input or outputs and where they are routed.
- In the window: "Sidechain from" and "Outputs" in the menus of effects and instruments, an
  "SC" button in the FX chain, and routed outputs among a mixer strip's sends.

## [0.2.0] - 2026-12-21

### Added

- Commands take the name of their object for its id and the other way round:
  `track.set --track t1`, `clip.get --id c3`, `fx.set --id p4`. `maxdaw project open`
  works like `maxdaw project.open`, and `--noAutostart` like `--no-autostart`.
- `help <command> --text`: a compact plain-text reference, one line per param.
- `track.get` / `track.set` accept `master` (its level and effects).
- A question someone answers by resolving it goes back to the asker, open and tagged
  `answered`, with the answer shown in `comment.list` and the overview; `--close` closes it.
- `comment.get` shows the places the comment names nearby ("no 14.1"), the loaded
  program of the instrument, the parameters named after words of the comment, and how
  many notes a pitch band hid.
- `clip.get` and `clip.show` take `--bars 12-13` or `--from/--to` for every format, with
  note indices and the `--at` that writes the passage back.
- `transport.play --bars 12-13 --loop` auditions a passage.
- `ui.screenshot --fit` (whole song, all tracks) and `--bars 9-16`.
- `plugin.presets --query lead --limit 20 --offset 40`, with `currentName` and, for long
  lists, the categories of the names; `plugin.slots` and `project.overview` show the
  loaded program.
- Render and analyze report per track `activeSec`/`activeRmsDb` (the level while it
  plays), `notes`, `silentNotes` and `tailSec`, warn when an instrument stays silent or
  notes outside its patch make no sound, and set `tailTruncated` naming the tracks still
  sounding when the automatic tail is cut. The spectrum adds absolute `bandRmsDb`, and
  `loudnessStepSec` chooses the loudness curve's resolution.
- Documentation for every kind of agent: `AGENTS.md` is the single entry point (with
  `CLAUDE.md`, `GEMINI.md`, `.github/copilot-instructions.md` and `.cursor/rules/` pointing
  to it); new `docs/AGENT-GUIDE.md` (composing with MaxDaw), `docs/MCP.md` (setting up
  Claude Code, Claude Desktop, Codex CLI, Cursor, VS Code with Copilot and Gemini CLI) and
  `docs/DEVELOPING.md` (adding commands, devices, UI and tests).

### Fixed

- `plugin.setParam --valueText "-10 dB"` set some VST3 plugins (e.g. Solid Bus Comp) to
  the wrong value and echoed a stale text; the text is now checked against what the
  plugin shows, values outside the range or in other units are refused, and the reported
  text is the one the plugin displays afterwards.
- Hype was silent after a project was opened (it loads its patch only when the program
  changes); its program is reloaded after its state is restored.
- The automatic render tail ends at -60 dBFS, where the silence analysis starts, with a
  short fade, so `silence.trailingSec` and `tailSec` agree.
- Keys pressed on a MIDI keyboard during an offline render no longer burst out (and stick)
  when it ends; a flood of live MIDI waits for the next block instead of being dropped.
- A note recorded while the tempo changes stays where it was played (takes are kept in
  beats).
- An instrument bypassed while it held a note no longer hangs that note when it comes back.
- Notation such as `((r:t*1000)*1000)*1000` or empty nested groups is refused quickly
  instead of hanging the host; nothing can be written past beat 10,000,000.
- Notes hidden by shortening a clip stay hidden when more notes, controllers or bends are
  written into it (only what is written past the end grows the clip).
- Integers beyond 32 bits are refused instead of wrapping around (`timesig.set --bar`,
  comment bars, counts), also in a hand-edited `project.json`.
- `comment.wait` wakes with `reset: true` when another project is opened, created or
  reloaded with other comments.
- `project.new --dir` that cannot create its directory leaves the open project alone.
- Security: a client that never authenticates can no longer crash or exhaust the host
  (deeply nested ids, endless lines, idle or too many connections).
- A host that is slow to answer is no longer mistaken for a dead one (its discovery file
  was deleted and a second host started); a client also waits for a host that is still
  loading a big project instead of failing after 5 s.
- A relative `MAXDAW_DATA_DIR` now means the same directory for the CLI and the host it
  starts.
- `--timeout` expiry is `E_TIMEOUT` (exit 1: the host may still finish), not "host
  unreachable"; `--timeout` refuses negative, malformed and huge values. `--help` after
  `host`, `batch` or `mcp` shows their usage without starting a host, and `--help` given
  as a param value is just a value. `host start --gui` waits long enough for a first window.
- MCP: JSON-RPC batches work under protocol 2025-03-26; wrongly typed fields are invalid
  params instead of internal errors; a request without a method is answered with its id.
- Window: F5 (reload) asks before dropping unsaved changes; logging off or shutting down
  Windows asks the same instead of quitting; an open comment thread or a half-written
  comment closes when another project is opened; agents' edits are announced while a
  render runs; piano-roll edits appear in the command log; cut and paste keeps a clip's
  pitch bend.
- `ui.screenshot --fit` / `--bars` report `tracksInView` and `allTracksInView`: with more
  tracks than fit at the smallest row height, not all of them can be shown.

## [0.1.1] - 2026-12-21

### Fixed

- Closing the window of a MaxDaw an agent started no longer leaves the music playing
  in the background: playback stops (a recording in progress is kept) and the host
  keeps running for the agent.

## [0.1.0] - 2026-12-21

First public release. Windows x64 only.

### Added

- **Command registry** shared by three front-ends: the `maxdaw` CLI (JSON results,
  meaningful exit codes, atomic `batch`), a stdio **MCP server** (`maxdaw mcp`) and the
  **GUI**. Every edit is one undo step; the GUI and agents see each other's edits live.
- **Project model**: tracks, MIDI and audio clips, tempo and time-signature maps,
  markers, loop, sends, master bus and automation, saved as a diffable `project.json`.
- **Composition**: compact note notation (`clip.write`), quantize, humanize, transpose,
  velocity and CC editing, MIDI import/export, music theory helpers (`music.*`).
- **Instruments and effects**: built-in synth, drums and sampler with a library of
  ready-to-play presets; built-in EQ, compressor, limiter, reverb, delay, chorus and gain.
- **Plugin hosting**: VST3 and VST2 scanning, loading, parameters, presets, state and
  editor windows; `selftest.plugins` checks every installed plugin.
- **Audio engine**: realtime playback and recording, audio/MIDI device selection,
  metronome, plugin latency compensation.
- **Render and analysis**: offline bounce to WAV/FLAC with stems, peak, RMS, LUFS,
  spectrum balance, stereo width, clipping and silence; waveform and spectrogram images.
- **GUI**: arrange view, piano roll with velocity lane, mixer, device settings, and
  `ui.screenshot` so agents can see what the human sees.
- **Comments** anchored to the project, a time range, a track, a clip, notes or a plugin,
  with replies and resolution, for human/agent collaboration.
- Portable Windows build on the Releases page (`MaxDaw-App.exe`, no installer needed).

[Unreleased]: https://github.com/felipemmax/MaxDaw/compare/v0.5.1...HEAD
[0.5.1]: https://github.com/felipemmax/MaxDaw/compare/v0.5.0...v0.5.1
[0.5.0]: https://github.com/felipemmax/MaxDaw/compare/v0.4.0...v0.5.0
[0.4.0]: https://github.com/felipemmax/MaxDaw/compare/v0.3.0...v0.4.0
[0.3.0]: https://github.com/felipemmax/MaxDaw/compare/v0.2.0...v0.3.0
[0.2.0]: https://github.com/felipemmax/MaxDaw/compare/v0.1.1...v0.2.0
[0.1.1]: https://github.com/felipemmax/MaxDaw/compare/v0.1.0...v0.1.1
[0.1.0]: https://github.com/felipemmax/MaxDaw/releases/tag/v0.1.0
