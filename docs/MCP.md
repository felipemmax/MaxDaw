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
`host.showWindow` through `maxdaw_run`) shows the window on it. To work in another instance the
agent passes `instance` to `maxdaw_run` (see [Tools](#tools)).

At `initialize` the server tells the agent the essentials: read the comments first, keep audio
in the media folder, listen to the human who follows the work, save versions in Git, have the human
open projects with a double-click, and wait while an export runs. The details are in
[AGENT-GUIDE.md](AGENT-GUIDE.md) sections 2, 5 and 12.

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
Claude Code lets a tool call run for hours by default. If yours gives up during a long render,
raise the `MCP_TOOL_TIMEOUT` environment variable (milliseconds).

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
| `MAXDAW_INSTANCE` | which host to talk to at first (default `default`, the one the MaxDaw window normally runs). The agent can change it later with `instance` of `maxdaw_run` |
| `MAXDAW_DATA_DIR` | data root (settings, plugin cache, instrument library, running instances); host and clients must agree |
| `MAXDAW_MEDIA_DIR` | read by a host the server starts: the media folder, instead of the one chosen with `media.set` (the folder must exist) |
| `MAXDAW_MCP_TOOLS=all` | also expose every command as its own tool (`track_add`, `clip_write`, ... about 150); needs the host at `tools/list` |
| `MAXDAW_AUDIO=off` | read by a host the server starts: no audio device (offline render still works) |
| `MAXDAW_SONG` | name of the song in MaxDaw Live, for the server and the hosts it starts; in the client's configuration it is the same for every session, so `song` of the `live.*` commands is often the better way |
| `MAXDAW_LIVE=off` | no part in MaxDaw Live: the human sees nothing of the work and cannot write to the agent |

## Tools

| Tool | Arguments | What it does |
|---|---|---|
| `maxdaw_overview` | none | the project as compact text: tempo, markers, tracks, instruments, clips with ids, open comments where they apply. Call it first |
| `maxdaw_help` | `topic?`, `format?` (`json` or `text`) | no topic: every command name; a group (`track`): summaries; a command (`clip.write`): params and examples. `format: "text"` is the compact form |
| `maxdaw_run` | `{command, params}` or `{commands: [{cmd, params}], atomic?}`, each with `instance?` | run any command, or several as ONE undo step (all-or-nothing by default). With `instance` this and all later calls work in that MaxDaw |
| `maxdaw_comments` | `action` (`list` default, `get`, `add`, `reply`, `resolve`, `wait`) + that command's params | the work queue with the human (see [COLLABORATION.md](COLLABORATION.md)); `list` defaults to open comments for agents, `wait` to 45 s |
| `maxdaw_write_notes` | the params of `clip.write` (`notes` required) | write notation into a clip |
| `maxdaw_render` | the params of `render` | render and measure; with `spectrogram` the PNG comes back as an image |

A failed command is a normal tool result with `isError: true` and
`{"error":{"code","message","hint"}}`; read the `hint`. Results are the same JSON the CLI
prints. A `tools/call` carrying `_meta.progressToken` gets `notifications/progress` while a
render, analysis or plugin scan runs.

**During a render** the server still answers `render.status` and `render.cancel` (through
`maxdaw_run`, or their own tools with `MAXDAW_MCP_TOOLS=all`); other calls wait until it ends.
`render.cancel` without params stops the render of this connection, also one it has only just asked
for (the answer then has no `id`); when it has none, it does what `maxdaw help render.cancel` says.
Cancelling the tool call in the client (`notifications/cancelled`) stops the render too: nothing is
written, and the older file stays as it was.

**The human speaks while you work.** What they write in MaxDaw Live comes as a second text of the
next result that comes from a MaxDaw (not that of `help`, `render.cancel` or a `live.*` command); the
first text stays the command's own result. `live.say` and `live.reply` list what waits as `unread`: read
it with `live.messages`, also now and then while you use no other command. Words that came with a call you cancelled come again with the next one:

```
{"content":[{"type":"text","text":"{\"clip\":\"c2\",\"created\":true,...}"},
            {"type":"text","text":"The human says (m5, about Violas, compassos 1-2): Violas mais suaves, por favor\nThe human follows your work and says this now: ..."}],"isError":false}
```

Answer with `maxdaw_run {"command": "live.reply", "params": {"id": "m5", "message": "..."}}`. When
they say stop, edits, renders and analyses are tool errors with `E_STATE` "The human says stop: ..."
until `live.messages` or `live.reply` has run, and a render that was running ends like that too; while
it runs, `render.status` brings their words. With "stop and wait" (`hold`) they stay so until the next
word or *Go on*: `{"command": "live.messages", "params": {"wait": 45}}`, again and again. Say what you
do with `live.say` (`{"message": "...", "step": 2, "of": 5}`). The `live.*` commands run in the server
itself: they start no MaxDaw, take their turn like other calls, and are not allowed in a batch.

**Another MaxDaw.** `host.list` shows the running ones and their projects. `{"command":
"project.open", "params": {"dir": "C:/Music/Demo"}, "instance": "Demo-63474b"}` goes to the one the
human has open, and every tool stays there until a call names another `instance`; the answer says so
in a second text. A name that does not run yet starts a headless MaxDaw of your own, with an empty
project: use one when `E_STATE` says that the human has something else open, and end it with
`host.quit {"save": true}` when you are done.

**When the project goes away.** Between two calls the human can close the window, which ends its
MaxDaw, or open another song in it. From then on every call does nothing and answers `E_STATE` "... is
no longer open in the MaxDaw ...", until the agent chooses: `project.open` goes on with its project
(and starts MaxDaw again when it has ended), `project.new` begins one, and `project.overview` shows
what is open now, says so in a second text, and lets the later calls work there. `help` and `host.*`
always work. The error names the folder also when the human saved the project under another name before
closing. A project that was opened again meanwhile is reported in the same way: edits that were not
saved are gone, and ids may name other things. The server remembers all this for each `instance`, so
going to another one and back does not hide it.

**Calls sent together.** When a `project.new` or `project.open` fails, the calls that the client had
already sent after it are refused too (`E_STATE`): they were meant for that project, not for the one
that is still open.

**Showing a project.** The human double-clicks `Open in MaxDaw.exe` in the project folder. An
agent with a shell runs `maxdaw open <folder>` (it is no command of the host, so `maxdaw_run` does
not have it); one without uses `host.showWindow`, which shows the project of the MaxDaw it works in.

Paths in arguments: a relative path is resolved against the MCP server's working directory,
which the client chooses and you may not know, so pass absolute paths. Only `maxdaw_render`
returns an image (its spectrogram); `ui.screenshot`, `ui.pianoroll.snapshot` and
`plugin.screenshot` return a file path, which a client that can read files can then open.

## A sample session

Lines sent to the server (`>`) and its answers (`<`), shortened with `...` and with generic paths.
This is a real session (Claude Code's `clientInfo`, so the agent's comment is signed `claude-code`).

```
> {"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"claude-code","version":"1"}}}
< {"jsonrpc":"2.0","id":1,"result":{"protocolVersion":"2025-06-18","serverInfo":{"name":"maxdaw","version":"0.5.1"},"instructions":"MaxDaw is a DAW driven by commands. ...",...}}
> {"jsonrpc":"2.0","method":"notifications/initialized"}
> {"jsonrpc":"2.0","id":2,"method":"tools/list"}
< ... maxdaw_help, maxdaw_run, maxdaw_overview, maxdaw_comments, maxdaw_write_notes, maxdaw_render
> {"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"maxdaw_overview","arguments":{}}}
< "Canção Teste" | 92 bpm | 4/4 | key D minor | 48000 Hz | length 16 beats = 4 bars = 10.4 s | modified
  t1 "Keys" [p2 builtin:synth "Keys"] vol 0 pan 0 -> master | fx p4 builtin:reverb
    c3 midi "Keys" @0 len 16 (bars 1-4) 12 notes pitch 45..57
  ...
> {"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"maxdaw_comments","arguments":{}}}
< {"comments":[]}
> {"jsonrpc":"2.0","id":5,"method":"tools/call","params":{"name":"maxdaw_run","arguments":{"command":"media.info"}}}
< {"root":"D:/MaxDaw Media","recommended":"C:/","warnings":["Audio and project are on the same disk; C:/ would keep them apart."],...}
> {"jsonrpc":"2.0","id":6,"method":"tools/call","params":{"name":"maxdaw_run","arguments":{"command":"track.add","params":{"name":"Lead"}}}}
< {"id":"t6","index":2,"name":"Lead"}
> {"jsonrpc":"2.0","id":7,"method":"tools/call","params":{"name":"maxdaw_write_notes","arguments":{"track":"t6","notes":"A4:q!mf F4 D4 E4 | F4:h E4"}}}
< {"clip":"c7","created":true,"length":8.0,"noteCount":6,"start":0.0,"track":"t6","written":6}
> {"jsonrpc":"2.0","id":8,"method":"tools/call","params":{"name":"maxdaw_render","arguments":{"analyze":false}}}
< {"durationSec":11.472,"file":"D:/MaxDaw Media/Canção Teste-1c7e5b/renders/Canção Teste.wav","peakDb":-11.1,"perTrack":{"t1":{...},"t6":{"activeSec":0.0,"silent":true,...}},...}
> {"jsonrpc":"2.0","id":9,"method":"tools/call","params":{"name":"maxdaw_comments","arguments":{"action":"add","track":"t6","assignee":"human","tags":["question"],"message":"Melodia no registro agudo ou médio?"}}}
< {"assignee":"human","id":"n8","label":"Lead (t6)"}
> {"jsonrpc":"2.0","id":10,"method":"tools/call","params":{"name":"maxdaw_run","arguments":{"command":"version.save","params":{"message":"Melodia: primeira ideia"}}}}
< {"branch":"main","commit":"8d1ef5c","created":true,"files":5,"message":"Melodia: primeira ideia",...}
```

The render shows `t6` never sounded (`activeSec` 0): the new track has no instrument yet, so
the next call would be `maxdaw_run` with `track.setInstrument`. The tool results are wrapped
as `{"content":[{"type":"text","text":"..."}],"isError":false}`; the text is shown here.

The same session as an agent would plan it: read `maxdaw_overview`, take the queue with
`maxdaw_comments`, see where audio goes with `media.info` (and tell the human its warning), act
(`maxdaw_run`, `maxdaw_write_notes`), measure with `maxdaw_render`, keep a version with
`version.save`, then resolve or ask with `maxdaw_comments` and wait for the answer with
`action: "wait"`.

## Troubleshooting

| Symptom | Fix |
|---|---|
| the client lists no MaxDaw tools | wrong path or a missing `"args": ["mcp"]`; run the command line yourself: it should wait for input on stdin |
| tool calls fail with `E_CONNECTION` | the host could not start or is on another instance/data dir; `maxdaw host status` with the same environment |
| the window shows another project than the agent edits | they are two instances: `host.list` shows them, and `maxdaw_run` with the window's as `instance` goes there. When it is not in the list, `MAXDAW_DATA_DIR` differs |
| the client gives up during a long render | raise the client's tool timeout (see above), or render a shorter range. If the client cancels the call, the render stops |
| `E_STATE` "has to wait: an audio export is running" | another agent or the human is exporting: `render.status` says who and how far, wait for it |
| `E_STATE` "The human says stop: ..." | they want something else: `live.reply` with what you will do, then do that |
| `E_STATE` "The human has ... open in this MaxDaw" | `project.new`, `project.open` or `project.save {dir}` would replace what they work on, or `host.quit` and `host.hideWindow` close their window: work in it and leave it running, pass a new name as `instance` to `maxdaw_run` for another project, or ask them to save and close that window and try again |
| `E_STATE` "... is open in the MaxDaw Demo-63474b" on `project.open` | work there: `maxdaw_run` with that `instance`. `discard: true` opens it a second time, and of the two the second one to save is refused |
| comments are signed `mcp` | the client sent no name: set `MAXDAW_AUTHOR` |
| a client installed as a packaged (MSIX/Store) app starts a second host | the data root is `%USERPROFILE%\.maxdaw` rather than `%APPDATA%` because Windows redirects AppData per packaged app; if you set `MAXDAW_DATA_DIR`, set the same value for the window's host and in the client's MCP `env` |
