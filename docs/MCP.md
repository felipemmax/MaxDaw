# MaxDaw over MCP

`maxdaw mcp` is a Model Context Protocol server on stdio (newline-delimited JSON-RPC 2.0;
protocol versions 2025-06-18, 2025-03-26 and 2024-11-05). Any MCP client can drive MaxDaw
through it: Claude Code, Claude Desktop, Codex CLI, Cursor, VS Code with Copilot, Gemini CLI,
and local-model front-ends that speak MCP. Agents with a shell can also use the CLI directly
(same commands, see [AGENT-GUIDE.md](AGENT-GUIDE.md)).

The server is the thin client `maxdaw.exe`. On the first tool call it connects to the host of
its instance (`default` unless `MAXDAW_INSTANCE` says otherwise), starting a headless one if
none runs, and reconnects if the host was restarted. So the MCP client, the CLI and the window
all work on the same project when they use the same instance; `maxdaw host start --gui` (or
`host.showWindow` through `maxdaw_run`) shows the window on it.

## Register it

The executable is `<MaxDaw>\build\bin\maxdaw.exe` after a build, or `maxdaw.exe` in the
folder where you unzipped a release. The examples use the developer path
`D:\Projetos\MaxDaw\build\bin\maxdaw.exe`; replace it with yours. In JSON write the path with
forward slashes or doubled backslashes. The only argument is `mcp`.

`MAXDAW_AUTHOR` (optional) is the name your comments and undo steps carry; without it the
server uses the client's own name from `initialize` (`claude-code`, ...). Give each agent its
own.

### Claude Code

```powershell
claude mcp add maxdaw --env MAXDAW_AUTHOR=claude-code -- D:/Projetos/MaxDaw/build/bin/maxdaw.exe mcp
claude mcp list                     # check; inside a session: /mcp
```

`--scope project` writes the entry to `.mcp.json` at the repository root instead (shared with
everyone who opens the repo, so only do that with a path that exists on their machines too).
Renders that wait for sample players can take longer than a client's default tool timeout; in
Claude Code raise it with the `MCP_TOOL_TIMEOUT` environment variable (milliseconds).

### Claude Desktop

Settings > Developer > Edit Config opens `claude_desktop_config.json`
(`%APPDATA%\Claude\claude_desktop_config.json`). Add, then restart Claude Desktop:

```json
{
  "mcpServers": {
    "maxdaw": {
      "command": "D:/Projetos/MaxDaw/build/bin/maxdaw.exe",
      "args": ["mcp"],
      "env": { "MAXDAW_AUTHOR": "claude-desktop" }
    }
  }
}
```

### Codex CLI

`%USERPROFILE%\.codex\config.toml`:

```toml
[mcp_servers.maxdaw]
command = 'D:\Projetos\MaxDaw\build\bin\maxdaw.exe'
args = ["mcp"]
env = { MAXDAW_AUTHOR = "codex" }
tool_timeout_sec = 600   # renders of long songs with sample players take a while
```

(Single-quoted TOML strings keep backslashes as they are.) Recent versions can also do it from
the shell: `codex mcp add maxdaw --env MAXDAW_AUTHOR=codex -- D:/Projetos/MaxDaw/build/bin/maxdaw.exe mcp`.

### Cursor

`%USERPROFILE%\.cursor\mcp.json` (all projects) or `.cursor\mcp.json` in a project folder:

```json
{
  "mcpServers": {
    "maxdaw": {
      "command": "D:/Projetos/MaxDaw/build/bin/maxdaw.exe",
      "args": ["mcp"],
      "env": { "MAXDAW_AUTHOR": "cursor" }
    }
  }
}
```

Enable it under Cursor Settings > MCP, and use it from the agent chat.

### VS Code with GitHub Copilot

`.vscode/mcp.json` in the workspace (or *MCP: Open User Configuration* for all workspaces);
the tools appear in Copilot Chat's agent mode:

```json
{
  "servers": {
    "maxdaw": {
      "type": "stdio",
      "command": "D:/Projetos/MaxDaw/build/bin/maxdaw.exe",
      "args": ["mcp"],
      "env": { "MAXDAW_AUTHOR": "copilot" }
    }
  }
}
```

### Gemini CLI

`%USERPROFILE%\.gemini\settings.json` (or `.gemini\settings.json` in a project):

```json
{
  "mcpServers": {
    "maxdaw": {
      "command": "D:/Projetos/MaxDaw/build/bin/maxdaw.exe",
      "args": ["mcp"],
      "env": { "MAXDAW_AUTHOR": "gemini-cli" },
      "timeout": 600000
    }
  }
}
```

`/mcp` inside Gemini CLI lists the server and its tools.

### Any other MCP client

Everything that launches a stdio server needs the same three things: command = the path to
`maxdaw.exe`, arguments = `["mcp"]`, and optionally the environment variables below. With a
generic path:

```json
{ "command": "C:/path/to/MaxDaw/maxdaw.exe", "args": ["mcp"], "env": { "MAXDAW_AUTHOR": "my-agent" } }
```

A local-model agent without MCP support can run the same commands through the CLI.

## Environment

| Variable | Effect |
|---|---|
| `MAXDAW_AUTHOR` | your name on comments, replies, resolutions and undo steps (default: the MCP client's name) |
| `MAXDAW_AUTHOR_KIND` | `agent` (default) or `human` |
| `MAXDAW_INSTANCE` | which host to talk to (default `default`, the one the MaxDaw window normally runs) |
| `MAXDAW_DATA_DIR` | data root (plugin cache, instrument library, running instances); host and clients must agree |
| `MAXDAW_MCP_TOOLS=all` | also expose every command as its own tool (`track_add`, `clip_write`, ... about 130); needs the host at `tools/list` |
| `MAXDAW_AUDIO=off` | read by a host the server starts: no audio device (offline render still works) |

## Tools

| Tool | Arguments | What it does |
|---|---|---|
| `maxdaw_overview` | none | the project as compact text: tempo, markers, tracks, instruments, clips with ids, open comments where they apply. Call it first |
| `maxdaw_help` | `topic?`, `format?` (`json` or `text`) | no topic: every command name; a group (`track`): summaries; a command (`clip.write`): params and examples. `format: "text"` is the compact form |
| `maxdaw_run` | `{command, params}` or `{commands: [{cmd, params}], atomic?}` | run any command, or several as ONE undo step (all-or-nothing by default) |
| `maxdaw_comments` | `action` (`list` default, `get`, `add`, `reply`, `resolve`, `wait`) + that command's params | the work queue with the human (see [COLLABORATION.md](COLLABORATION.md)); `list` defaults to open comments for agents, `wait` to 45 s |
| `maxdaw_write_notes` | the params of `clip.write` (`notes` required) | write notation into a clip |
| `maxdaw_render` | the params of `render` | render and measure; with `spectrogram` the PNG comes back as an image |

A failed command is a normal tool result with `isError: true` and
`{"error":{"code","message","hint"}}`; read the `hint`. Results are the same JSON the CLI
prints. A `tools/call` carrying `_meta.progressToken` gets `notifications/progress` while a
render, analysis or plugin scan runs.

Paths in arguments: a relative path is resolved against the MCP server's working directory,
which the client chooses and you may not know, so pass absolute paths. Only `maxdaw_render`
returns an image (its spectrogram); `ui.screenshot`, `ui.pianoroll.snapshot` and
`plugin.screenshot` return a file path, which a client that can read files can then open.

## A sample session

Lines sent to the server (`>`) and its answers (`<`), shortened with `...`. This is a real
session (Claude Code's `clientInfo`, so the agent's comment is signed `claude-code`).

```
> {"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"claude-code","version":"1"}}}
< {"jsonrpc":"2.0","id":1,"result":{"protocolVersion":"2025-06-18","serverInfo":{"name":"maxdaw","version":"0.1.1"},"instructions":"MaxDaw is a DAW driven by commands. ...",...}}
> {"jsonrpc":"2.0","method":"notifications/initialized"}
> {"jsonrpc":"2.0","id":2,"method":"tools/list"}
< ... maxdaw_help, maxdaw_run, maxdaw_overview, maxdaw_comments, maxdaw_write_notes, maxdaw_render
> {"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"maxdaw_overview","arguments":{}}}
< "Canção Teste" | 92 bpm | 4/4 | key D minor | 48000 Hz | length 20 beats = 5 bars = 13 s | modified
  t1 "Keys" [p2 builtin:synth "Keys"] vol 0 pan 0 -> master | fx p10 builtin:reverb
    c3 midi "Keys" @0 len 16 (bars 1-4) 12 notes pitch 45..57 2 cc
  ...
> {"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"maxdaw_comments","arguments":{}}}
< {"comments":[]}
> {"jsonrpc":"2.0","id":6,"method":"tools/call","params":{"name":"maxdaw_run","arguments":{"command":"track.add","params":{"name":"Lead"}}}}
< {"id":"t24","index":4,"name":"Lead"}
> {"jsonrpc":"2.0","id":7,"method":"tools/call","params":{"name":"maxdaw_write_notes","arguments":{"track":"t24","notes":"A4:q!mf F4 D4 E4 | F4:h E4"}}}
< {"clip":"c25","created":true,"length":8.0,"noteCount":6,"start":0.0,"track":"t24","written":6}
> {"jsonrpc":"2.0","id":8,"method":"tools/call","params":{"name":"maxdaw_render","arguments":{"analyze":false}}}
< {"durationSec":13.174,"file":".../renders/Can____o_Teste.wav","peakDb":-2.4,"perTrack":{"t1":{...},"t24":{"activeSec":0.0,...}},...}
> {"jsonrpc":"2.0","id":9,"method":"tools/call","params":{"name":"maxdaw_comments","arguments":{"action":"add","track":"t24","assignee":"human","tags":["question"],"message":"Melodia no registro agudo ou médio?"}}}
< {"assignee":"human","id":"n26","label":"Lead (t24)"}
```

The render shows `t24` never sounded (`activeSec` 0): the new track has no instrument yet, so
the next call would be `maxdaw_run` with `track.setInstrument`. The tool results are wrapped
as `{"content":[{"type":"text","text":"..."}],"isError":false}`; the text is shown here.

The same session as an agent would plan it: read `maxdaw_overview`, take the queue with
`maxdaw_comments`, act (`maxdaw_run`, `maxdaw_write_notes`), measure with `maxdaw_render`,
then resolve or ask with `maxdaw_comments` and wait for the answer with `action: "wait"`.

## Troubleshooting

| Symptom | Fix |
|---|---|
| the client lists no MaxDaw tools | wrong path or a missing `"args": ["mcp"]`; run the command line yourself: it should wait for input on stdin |
| tool calls fail with `E_CONNECTION` | the host could not start or is on another instance/data dir; `maxdaw host status` with the same environment |
| the window shows another project than the agent edits | the window's host and the MCP server use different `MAXDAW_INSTANCE` or `MAXDAW_DATA_DIR` |
| the client gives up during a long render | raise the client's tool timeout (see above), or render a shorter range |
| comments are signed `mcp` | the client sent no name: set `MAXDAW_AUTHOR` |
| a client installed as a packaged (MSIX/Store) app starts a second host | the data root is `%USERPROFILE%\.maxdaw` rather than `%APPDATA%` because Windows redirects AppData per packaged app; if you set `MAXDAW_DATA_DIR`, set the same value for the window's host and in the client's MCP `env` |
