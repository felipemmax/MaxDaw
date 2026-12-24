# Changelog

All notable changes to MaxDaw are listed here, newest first. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and versions follow
[Semantic Versioning](https://semver.org/) (before 1.0, minor versions may break things).

Each release on GitHub shows its section of this file as the release notes. To be
notified of new versions, click **Watch → Custom → Releases** on the
[repository page](https://github.com/felipemmax/MaxDaw), or subscribe to the feed
<https://github.com/felipemmax/MaxDaw/releases.atom>.

## [Unreleased]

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

[Unreleased]: https://github.com/felipemmax/MaxDaw/compare/v0.3.0...HEAD
[0.3.0]: https://github.com/felipemmax/MaxDaw/compare/v0.2.0...v0.3.0
[0.2.0]: https://github.com/felipemmax/MaxDaw/compare/v0.1.1...v0.2.0
[0.1.1]: https://github.com/felipemmax/MaxDaw/compare/v0.1.0...v0.1.1
[0.1.0]: https://github.com/felipemmax/MaxDaw/releases/tag/v0.1.0
