# MaxDaw

An agent-first digital audio workstation. Everything the DAW can do is a command, and the
same commands are reachable from a CLI, an MCP server and the GUI, so an AI agent can
compose, arrange and mix while a human watches, adjusts and plays along in the same
project.

Status: **foundation**. The project model, undo, the command registry, the CLI, the RPC
host and the MCP server are in place. The audio engine (plugin hosting, playback, render),
clips and notation commands, and the full GUI are being built on top of it;
`maxdaw engine.status` shows what a given build has.

## Quick start (Windows)

```powershell
scripts/build.ps1
build/bin/maxdaw project.new --name Demo --dir C:/Music/Demo
build/bin/maxdaw track.add --name Piano
build/bin/maxdaw project.overview --text
build/bin/maxdaw host start --gui      # open the window on the running host
build/bin/maxdaw host stop --save
```

`maxdaw help` lists the commands; `docs/COMMANDS.md` is the full reference.

## For agents

* MCP: run `maxdaw mcp` as a stdio server (tools `maxdaw_help`, `maxdaw_run`,
  `maxdaw_overview`, `maxdaw_write_notes`, `maxdaw_render`).
* CLI: JSON on stdout, `{"error":{"code","message","hint"}}` on stderr, meaningful exit codes.
* Working on MaxDaw itself: read [AGENTS.md](AGENTS.md), then
  [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

## License

AGPL-3.0, see [LICENSE](LICENSE). MaxDaw uses JUCE under its AGPLv3 option.
