# Working together: comments between the human and agents

MaxDaw is built for a human and one or more AI agents making music in the same project.
The human listens and decides; agents write, arrange and mix through commands. A
**comment** is how either side says what should happen *at an exact place*:

* "fill mais agressivo" on the drum track, bars 5-6
* "voicing embolado aqui" on the C4-E4 notes of one clip at bar 12, beat 1
* "too much reverb" on the `Mix` parameter of an effect
* "Piano ou Rhodes?" asked by an agent on the keys track before it picks a sound

Each comment has an **anchor** (where), an **assignee** (who should act: `agent`,
`human` or `any`), a **status** (`open`, `done`, `wontdo`), an author, tags and a
thread of replies. Comments are saved with the project, are *not* part of undo, and
follow the music they point at: a comment on a clip moves with the clip, a split clip
takes its comments along, and a comment whose track or clip was deleted is kept and
flagged `orphaned` instead of vanishing.

The reference for the data model and every command is `docs/ARCHITECTURE.md`, section 11
("Comments"), and `docs/COMMANDS.md`.

What should reach the agent *now*, while it is in the middle of its work, is a **live message**:
see [Talking while the agent works](#talking-while-the-agent-works-maxdaw-live).

## The human, in the window

* Set your name once: **Options > Your name**. Agents see it on every comment and reply.
* Select what you mean (a time range, a clip or a track) and press **Ctrl+Alt+M**, or
  right-click: *Add comment on selection*, *Add comment on this track at ...*, *Comment on
  clip...*, *Comment on track / instrument / effect...*, *Add project comment ...*. Write
  the request in a sentence or two and save (Ctrl+Enter). **For:** says who should act:
  *Agent* (preselected), *Human* (a note or question for a person) or *Anyone*.
* **Notes, in the piano roll:** select the notes you mean and press **Ctrl+Alt+M** (or
  right-click an empty spot of the grid: *Comment on the selected notes...*). The comment
  is anchored to the clip, the notes' bars and their pitch range: `Piano (t1) · clip Verse
  (c3) · bars 2-3 · notes C4-E4`. With no note selected, drag a range in the piano roll's
  ruler first: the comment covers those bars of the clip, every pitch. *Comment here*
  (right-click) is one pitch at one point. Agents anchor to notes with
  `pitchLow`/`pitchHigh` (`comment.set --id n7 --pitchLow 60 --pitchHigh 64` narrows one).
* The piano roll shows the comments on its clip, and those on its track or on the whole
  project (dimmer) at the clip's time: a translucent area over the pitch band (every row
  when there is none), a line for a point, and a flag in the strip under the ruler.
  Hover a flag to read it, click it to open the thread. Note editing is unaffected: the
  areas never take a click. Agents see the same with `ui.pianoroll.snapshot --clip c3
  --file roll.png`, whose result counts the comments drawn.
* The **Comments panel** lists the open requests; *Go there* jumps to the spot. Replies,
  *Assign to*, *Reopen* and *Resolve* are in each comment's popover and context menu.
* When an agent resolves a request it says in one sentence what it changed; listen, and
  reopen with a reply if it is not right yet.

Tips for requests agents act on well: say *what* and *how much* ("mais agressivo:
semicolcheias nos tons, prato no 7.1"), anchor as narrowly as you can (the clip and the
bars, a note range for a voicing, the plugin parameter for a sound), one request per
comment.

## The agent's queue, step by step

Every caller has an identity. The CLI sends `--author <name>` (or `MAXDAW_AUTHOR`,
default `cli`) and `--as agent|human` (or `MAXDAW_AUTHOR_KIND`, default `agent`); the MCP
server sends the MCP client's name (e.g. `claude-code`) unless `MAXDAW_AUTHOR` is set.
Your comments and replies, your resolutions and your undo steps (`project.history` →
`by`) carry that name, and `comment.wait` does not wake you for your own changes.

**Give every agent a name of its own** (`MAXDAW_AUTHOR=bass-agent`, ...). Two callers
that both kept the default `cli` (two agents, or an agent and a human typing in a
terminal) cannot be told apart: under a default name (`cli`, or `mcp` for a client
without a name) `comment.wait` wakes you for *every* change, yours included (`by` says
whose it is), and its result carries a `hint` saying so.

### 1. Read what is asked of you

```
maxdaw project.overview --text
```

The overview has a `comments:` line and one `!` line per open comment where it applies:

```
"Canção" | 120 bpm | 4/4 | 48000 Hz | length 24 beats = 6 bars = 12 s | modified
comments: 2 open (1 for agent, 1 for human)
  ! n9 project → human: Piano ou Rhodes? (agent:claude-code, #question)
t1 "Bateria" [p2 builtin:drums] vol 0 pan 0 -> master
  ! n7 bars 5-6 → agent: fill mais agressivo (human:Felipe, 1 reply)
  c3 midi "Groove" @0 len 16 (bars 1-4) 16 notes pitch 36..36
  c4 midi "Fill" @16 len 8 (bars 5-6) 16 notes pitch 38..38
```

The queue itself, sorted by position:

```
maxdaw comment.list --assignee agent
```

```json
{"comments":[{"assignee":"agent","author":"Felipe","authorKind":"human","beats":[16.0,24.0],"id":"n7",
  "replies":1,"status":"open","text":"fill mais agressivo","track":"t1","where":"Bateria (t1) · bars 5-6"}]}
```

In `where` (and in the overview), `bar 6` is all of bar 6 and `bar 6.1` a point on its
first beat; `bars 5.3-7.1` is a range that does not start or end on a bar line.

### 2. Get the comment and the music at that spot

```
maxdaw comment.get --id n7
```

Besides the text and the whole thread you get `context`: tempo and time signature, the
track with its instrument and effects, markers, and for each MIDI clip in the anchored
stretch the notes that start there, in notation, with the clip id, the clip beat where
the window starts (`at`) and the clip's note `indices`. Notes that started earlier and
are still sounding in the window (a held chord, a pad, a tie over the bar line) are
listed apart in `held` (`{index, note, start, length, velocity}`, clip beats), so a
comment on the second bar of a two-bar chord shows the chord. A point comment's window
is its bar; a pitch range limits the notes shown, and `outsideBand` counts the notes it
hid. When the text names another place close by ("a nota no 14.1" on a comment about bars
12-13) the window grows to include it (`windowWidenedFor`); farther places are listed in
`mentionedElsewhere`. With the engine running, a comment on a plugin slot also shows its
parameters (for a plugin with hundreds, those named after words of the comment), and the
track's instrument shows its loaded `program`. For the comment above:

```json
"context": {"tempo": {"bpm": 120.0, "timeSig": "4/4"}, "window": [16.0, 24.0],
  "track": {"id": "t1", "name": "Bateria", "instrument": {"slot": "p2", "plugin": "builtin:drums", "...": "..."}},
  "midi": [{"clip": "c4", "name": "Fill", "start": 16.0, "at": 0.0, "to": 8.0, "noteCount": 16,
            "notes": "snare:e*8 | snare*8", "indices": [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15]}]}
```

### 3. Do the work

Rewrite the passage in place: remove the notes listed in `indices`, then merge new
notation at `at`:

```
maxdaw note.remove --clip c4 --indices "[0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15]"
maxdaw clip.write --clip c4 --mode merge --at 0 --notes "snare:e*4 tomh:s*4 tomm*4 | toml:s*8 snare*4 crash:q"
```

Or use any other command (`note.*`, `clip.*`, `plugin.setParam`, `track.set`, ...). Edits
are undoable as usual; the human can undo your change with Ctrl+Z without touching the
comment. `clip.get --clip c4 --bars 5-6` (or `--from/--to` in clip beats) reads the same
stretch again after your edit, with `at` and `indices`.

To hear the spot, play it on a loop and stop when done (the window must be open or the
audio device in use for it to be audible):

```
maxdaw transport.play --bars 5-6 --loop
maxdaw transport.stop
```

`render --start 16 --end 24` (beats) or `analyze --track t1 --start 16 --end 24` measure it
offline instead.

### 4. Resolve with one sentence

```
maxdaw comment.resolve --id n7 --resolution "Fill nos compassos 5-6 reescrito com tons em semicolcheias e prato no 6.4"
```

Say what you changed and where, in the human's language when the request was in it.
If you decide not to do it, say why: `--status wontdo --resolution "..."`. Resolving an
already closed comment fails with `E_STATE`; the human can reopen it (the old resolution
stays in the thread as a reply).

### 5. Ask instead of guessing

For subjective decisions (which sound, how busy a part should be, which voicing) ask,
anchored where it applies, and wait for the answer:

```
maxdaw comment.add --track t4 --assignee human --tags question --message "Piano ou Rhodes nesta parte?"
```

When the human answers by resolving your question, it is not closed: it comes back to
you, open and tagged `answered`, with the answer as the last reply (`answer` in
`comment.list`, `action: "answered"` in `comment.wait`). Act on it, then resolve it
yourself. (A human who wants it closed at once passes `--close`.)

Use replies to discuss one request (`comment.reply --id n7 --message "Até o 7.1?"`).
Tags are free lower-case words; the conventions are `question` (needs a human answer),
`todo`, `idea`, and the area: `arrangement`, `sound`, `mix`, `timing`.

### 6. Wait for the human

`comment.wait` is a long poll: it returns as soon as someone *else* adds, replies to,
resolves, answers, reopens or removes a comment, or after `timeoutSec` (default 60, at most 600).
It does not block the window.

```
maxdaw comment.wait                         # {"cursor":12,"changes":[],"open":[...your open comments...]}
maxdaw comment.wait --since 12 --timeoutSec 300 --assignee agent
```

```json
{"cursor":14,"changes":[{"id":"n9","action":"replied","by":"Felipe","byKind":"human","text":"Rhodes"}],
 "comments":[{"id":"n9","where":"project","assignee":"human", "...": "..."}]}
```

A change that says something carries it in `text`: the reply, the resolution, or the
note given when reopening (cut at 160 characters).

A loop for an agent that works through the human's requests as they come:

1. `comment.wait` (no cursor): remember `cursor`, work through `open`.
2. For each open comment: `comment.get`, do the work, `comment.resolve`.
3. `comment.wait --since <cursor> --timeoutSec 300`; on `changes`, read what was said
   (`text`), `comment.get` the comments you will act on and go to 2; on `timedOut`, wait
   again with the returned `cursor`.
4. `shutdown: true` means the host is quitting; `reset: true` (with `open`) means the
   cursor came from an earlier host run, or another project was opened, created or
   reloaded with other comments since: work through `open` and wait with the new cursor.

## Talking while the agent works: MaxDaw Live

An agent that composes and records for an hour, often in MaxDaws without a window, does not look at
its comments meanwhile. For that time there is **MaxDaw Live**, a window of its own (an icon on the
desktop, `maxdaw live.shortcut`; *View > Follow the agents (MaxDaw Live)*, or `maxdaw live`; it also
comes up by itself when an agent begins to work out of sight). The human sees there the song with a
line for each instrument, what is being written and recorded, and what the agent thinks; listens, to
the song, to single instruments or *Live* to a recording while it is made; and writes to the agent:

* **Send** (*Enviar*, or Enter): the agent gets the message with its next command and goes on
  working. Under the message stands what has become of it: sent, delivered, read by whom, answered.
* **Stop and send** (*Parar e enviar*): the recording that runs is cancelled, and no agent can edit
  or record for that song before it has read the message.
* **Stop and send with nothing written**: stop and wait. Nobody goes on until the human writes, or
  presses *Go on* (*Pode continuar*).
* Drag over the lanes of the picture first to say what you mean: "Violas, bars 5-8" goes along.
* When the agent has a message for two minutes and works on without reading it, the window offers
  to stop it.

The keyboard is enough: Enter sends, Ctrl+Space plays and stops the song, Ctrl+M switches *Live* on
and off, Esc forgets what was selected.

| | Comment | Live message |
|---|---|---|
| Says | what to do at an exact place | what to know or change now |
| Is kept | in `project.json`, until it is resolved | in the live folder, about a week |
| Needs | the project, open in a MaxDaw | nothing: it finds whichever MaxDaw works on the song next |
| The agent gets it | from its queue: `comment.list`, `comment.wait` | with the result of its next command |
| It ends with | `comment.resolve` and a sentence | `live.messages` (read), `live.reply` (answered) |

The two meet in one place. A comment for the agent, or a reply, that the human writes in the window
of a MaxDaw in which an agent works also goes to it at once as a live message, which names the
comment:

```json
{"human":{"messages":[{"id":"m8","comment":"n4","instance":"default","about":"Bateria (t1) · bars 3-4","text":"virada mais agressiva"}],"hint":"..."}}
```

Work on that one as on any comment, in the MaxDaw that `instance` names: `comment.get --id n4` gives
the music there and marks the message as read, and `comment.resolve` tells the human that it is done.

An agent's side of it, with every command, is in [AGENT-GUIDE.md](AGENT-GUIDE.md) section 12. In
short: say what you do with `live.say`, never swallow stderr, answer with `live.reply`, and do not
wait for an answer there: a question is still a comment (step 5), or one in the chat you were asked in.

## Sharing the project

* **Whose window.** `maxdaw host list` shows which host has which project; work in the
  human's with its `--instance` (over MCP the `instance` of `maxdaw_run`). What they open, edit, save
  or play in the window is theirs until they close it. `project.open` of it joins them
  (`alreadyOpen`); from another MaxDaw it is `E_STATE` and names theirs. `project.new`, another
  project, `project.save --dir` to another folder, `host.hideWindow` and `host stop` fail there with
  `E_STATE`. Use an instance of your own for something else, show it to them in a new window with
  `maxdaw open <folder>`, or ask them to save and close that window.
* **Ask before you overrule.** `--discard`, `--overwrite` and `--allowMissing` throw away or skip
  something that may be somebody's work. Pass them only when the human said so.
* **Choices that are the human's** can be put in front of them: `ui.showDialog --dialog media`
  opens the media folder and the drives, `--dialog versions` the versions, `--dialog export` the
  export settings.
* **While an export runs nobody can edit**, neither the human nor agents. The window shows whose
  export it is, how far it is, and *Cancel*; comments still work, so leave one and go on
  afterwards.
* **Versions** are signed like comments: `version.list` shows who saved each one. When somebody
  else changed the project's files (a `git pull`, another agent editing `project.json`), saving
  fails with `E_STATE` until `project.reload` has taken their work over.
* **Closing the window** of a host an agent started stops playback and hides the window; the agent
  can go on. With unsaved changes the human is asked first.

What goes into Git and what does not, and how to show a project: [AGENT-GUIDE.md](AGENT-GUIDE.md)
section 2.

## The same through MCP

`maxdaw mcp` exposes one tool for all comment commands, `maxdaw_comments`, whose `action` selects
`comment.<action>` (the other arguments are that command's params):

```json
{"name": "maxdaw_comments", "arguments": {}}
{"name": "maxdaw_comments", "arguments": {"action": "get", "id": "n7"}}
{"name": "maxdaw_comments", "arguments": {"action": "resolve", "id": "n7",
  "resolution": "Fill nos compassos 5-6 reescrito com tons em semicolcheias"}}
{"name": "maxdaw_comments", "arguments": {"action": "add", "track": "t4", "assignee": "human",
  "tags": ["question"], "message": "Piano ou Rhodes nesta parte?"}}
{"name": "maxdaw_comments", "arguments": {"action": "wait", "since": 12}}
```

`list` (the default) returns the open comments assigned to agents; pass `assignee: "any"`
or `status: "all"` for more. `wait` defaults to 45 seconds so it stays under the client's
tool-call timeout; call it again with the returned `cursor`. `set`, `reopen` and `remove`
run through `maxdaw_run` (`{"command": "comment.reopen", "params": {...}}`). The server's
`initialize` instructions tell the agent this workflow: read the open comments first,
`get` before acting, resolve in one sentence, ask with a `question` comment instead of
guessing.

## Positions

Every command takes positions in project terms, whatever the anchor:

| Param | Meaning |
|---|---|
| `bars: "5-6"` | from the start of bar 5 to the end of bar 6 (`"5"` = all of bar 5) |
| `bar: 5` | all of bar 5 |
| `at: "5.3"` | bar 5, beat 3 (a point); `"5.2.50"` = halfway through beat 2 |
| `start`, `end` | beats from the project start (`end` exclusive; `start` alone = a point) |

Bars are numbered from 1 and follow the project's time signatures. They are *project*
bars even with `clip`: a clip that starts at bar 5 is `--clip c3 --bars 5`, and a place
outside the clip is refused (`E_INVALID`, the hint names the clip's bars). Comments on a
clip are stored relative to the clip, so they move with it; outputs show `beats`
(project) and a readable `label` such as `Bateria (t1) · clip Fill (c3) · bar 5.3 · notes
C2-D2`.
