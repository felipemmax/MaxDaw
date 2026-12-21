# Changelog

All notable changes to MaxDaw are listed here, newest first. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and versions follow
[Semantic Versioning](https://semver.org/) (before 1.0, minor versions may break things).

Each release on GitHub shows its section of this file as the release notes. To be
notified of new versions, click **Watch → Custom → Releases** on the
[repository page](https://github.com/felipemmax/MaxDaw), or subscribe to the feed
<https://github.com/felipemmax/MaxDaw/releases.atom>.

## [Unreleased]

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

[Unreleased]: https://github.com/felipemmax/MaxDaw/compare/v0.1.1...HEAD
[0.1.1]: https://github.com/felipemmax/MaxDaw/compare/v0.1.0...v0.1.1
[0.1.0]: https://github.com/felipemmax/MaxDaw/releases/tag/v0.1.0
