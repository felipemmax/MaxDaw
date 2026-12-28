# Composing with MaxDaw: a guide for agents

This guide is for an agent (any model, any client) that *uses* MaxDaw to make music with a
human. To change MaxDaw itself, read [DEVELOPING.md](DEVELOPING.md). The comment workflow is
covered in depth in [COLLABORATION.md](COLLABORATION.md), MCP setup in [MCP.md](MCP.md), and
every command in `maxdaw help <command> --text` (or [COMMANDS.md](COMMANDS.md), generated).

The examples are CLI lines. Through MCP the same command runs as `maxdaw_run` with
`{"command": "track.add", "params": {"name": "Keys"}}`; see [MCP.md](MCP.md).

## 0. Before you start

* **The binary.** `build/bin/maxdaw.exe` after a build (`scripts/build.ps1`, about 5-10 minutes the
  first time), or `maxdaw.exe` from the release zip. Put its folder on `PATH` or call it by full path.
* **Say who you are.** Every edit, undo step and comment is signed with your name:
  `MAXDAW_AUTHOR=composer` (bash: `export MAXDAW_AUTHOR=composer`; PowerShell:
  `$env:MAXDAW_AUTHOR = "composer"`). Give each agent its own name; under the shared default
  `cli`, `comment.wait` cannot tell your changes from the human's.
* **The human may be following you live**, and may write to you while you work: say what you are
  doing, and read what comes back with your results (section 12).
* **Which host.** One host (`maxdaw-host.exe`) holds one open project; every command except
  `host status`/`host list`/`host stop` and `live.*` starts a headless one when none runs. `maxdaw host list`
  shows every running host with its project: to work in the project the human has open, use that
  instance (`--instance <name>` or `MAXDAW_INSTANCE`; without either it is `default`). To
  experiment without touching it, use one of your own: `--instance sketch`.
* **The project in the human's window is theirs** from the moment they open, edit, save or play it
  there until they close the window. Work in it like in your own: `project.open` of it answers
  `alreadyOpen: true` and leaves what is not saved yet as it is, and `project.save` saves for both.
  What would take it away from them fails with `E_STATE`: `project.new`, `project.open` of another
  project, `project.save --dir` to another folder, `host.hideWindow`, `host stop`. For something else
  use an instance of your own (over MCP the `instance` of `maxdaw_run`), or ask them to save and close
  that window.
* **One project, one host.** `project.open` of a project that another MaxDaw has open fails with
  `E_STATE` and names the instance: work there. `--discard` opens it a second time all the same.
* **After a pause, look again.** When the human may have closed the window or opened another song in
  it, run `project.open` of yours before you go on: a command to a MaxDaw that has ended starts an
  empty one, and one to a window with another song works in that. (Over MCP such calls fail with
  `E_STATE` until you run `project.open`, `project.new` or `project.overview`.)
* **Files.** Audio and exports never go into Git or the project folder, the human opens a
  project with a double-click, and versions are Git commits: section 2, before you start.
* **Output contract.** stdout is the JSON result only; `--text` prints the text form of
  `project.overview`, `clip.show`, `media.info`, `version.list`, `render.status`, `live.status`,
  `live.messages` and `help`. Errors go to stderr as
  `{"error":{"code","message","hint"}}`: read the `hint`, it says how to recover. A line
  `{"human":...}` there is the human speaking to you (section 12). Exit code
  0 ok, 1 command failed, 2 usage, 3 host unreachable.
* **Ids** (`t1` track, `c4` clip, `p2` plugin slot, `s5` send, `m6` marker, `n7` comment) come
  back from every command and are never reused, so there are gaps (`t1`, then `t4`). Always use
  the id a command returned.
* **Time** is in beats (quarter notes) from the project start, beat 0. Bars are 1-based and
  follow the time signatures: `--bars 5-6`, `--at 5.3` (bar 5, beat 3).
* **Quoting JSON params.** Array and object params take JSON: `--events '[[0,1,100]]'`. Single
  quotes work in bash and PowerShell 7. In Windows PowerShell 5.1 escape inner double quotes
  (`'[\"*\"]'`). A batch file (section 10) needs no shell quoting at all.
* **Text is UTF-8 everywhere**: names, comments and notation keep accents
  (`"Refrão"`, `"virada mais agressiva"`). Answer the human in their language.
* **Finish cleanly**: save, resolve what you did, then `maxdaw host stop --save` if you started
  the host. Never stop a host someone else started, nor one whose window the human works in, also
  if you started it: `host stop` then says "The human has ... open", and you are done with
  `project.save`.

## 1. The workflow

```
overview, media folder -> comment queue -> plan -> instruments -> write -> render/analyze -> look -> iterate -> version, report back
```

**1. Orient.** Open or create the project and read it in one call:

```
maxdaw project.open --dir C:/Music/Song           # or: project.new --name Song --bpm 92 --key "D minor" --dir C:/Music/Song
maxdaw project.overview --text
maxdaw media.info --text                          # where its audio goes; no media folder yet: section 2
```

```
"Canção Teste" | 92 bpm | 4/4 | key D minor | 48000 Hz | length 20 beats = 5 bars = 13 s | modified
marker m14 "Intro" @0 len 8 (bars 1-2)
comments: 1 open (1 for agent), 1 resolved
t1 "Keys" [p2 builtin:synth "Keys"] vol 0 pan 0 -> master | fx p10 builtin:reverb
  ! n12 whole track → agent: Rhodes ou piano acústico nas teclas? (agent:composer, 1 reply, #answered) answer (Felipe): Rhodes com tremolo
  c3 midi "Keys" @0 len 16 (bars 1-4) 12 notes pitch 45..57
t4 "Bass" [p5 builtin:synth "Sub Bass"] vol -3 pan 0 -> master
  c6 midi "Bass" @0 len 20 (bars 1-5) 8 notes pitch 29..38
```

**2. Read the queue.** `maxdaw comment.list` gives the open comments assigned to agents;
`maxdaw comment.get --id n12` gives one with its thread and the music at that spot (notes in
notation with clip ids and note indices, the instrument and its program, plugin parameters).
Answered questions come back to you tagged `answered`, with the human's `answer`. The full
loop, including `comment.wait`, is in [COLLABORATION.md](COLLABORATION.md).

**3. Plan.** Decide form, key, tempo and sections, and write them into the project so the
human sees the plan:

```
maxdaw marker.add --beat 0 --name Intro --length 16
maxdaw marker.add --beat 16 --name Verso --length 32
maxdaw tempo.set --bpm 80 --beat 76                 # a tempo change at beat 76 (several steps = a ritardando)
maxdaw timesig.set --num 2 --den 4 --bar 13         # bar 13 is 2/4 ...
maxdaw timesig.set --num 4 --den 4 --bar 14         # ... and 4/4 again from bar 14
```

Subjective choices (which sound, how busy, which voicing) are the human's: ask with a
`question` comment instead of guessing (step 9).

**4. Instruments.** Section 4.

**5. Write.** Section 3. One `clip.write` per part, or a whole arrangement in one `batch`
(section 10).

**6. Render and measure.** Section 5: `maxdaw render`, read `lufs`, `truePeakDb`, `perTrack`,
`spectrum`, `warnings`.

**7. Look.** Section 6: `ui.screenshot --fit`, a spectrogram, a piano-roll picture.

**8. Iterate.** Change one thing, render the range you changed (`--start/--end`), compare.

**9. Keep it and report back.** After each meaningful step, `version.save --message "..."`
(section 2; it saves the project too). Resolve each comment with one sentence saying what you
changed and where (`comment.resolve --id n7 --resolution "..."`), ask with `comment.add --tags
question --message "..."` (an agent's comment is for the human unless `--assignee` says
otherwise), point the human at a spot with `ui.showComment --id n7`, and tell them how to open
the project: a double-click on `Open in MaxDaw.exe` in its folder.

## 2. Files, versions, and showing the project

| What | Where | In Git |
|---|---|---|
| `project.json` (notes, mix, comments), `plugin-state/` (sounds) | the project folder | yes: `version.save` |
| `audio/` (recordings, imports), `renders/` (exports), `history/` (older exports) | the project's folder in the **media folder**, best on a separate SSD | never |
| `Open in MaxDaw.exe`, `.maxdaw/` | the project folder; every save writes them | no, they are of this computer |

### Audio goes to the media folder

Audio is large and grows with every take and export. **When you start on a project, look where
it goes:**

```
maxdaw media.info --text
```

```
media folder: none (audio stays in the project folders)
this project: D:/Music/Song
  audio 0 MB, exports 0 MB, older exports 0 MB
drives:
  C:/ "OS" 159.9 of 931.3 GB free, SSD, nvme  <- recommended for audio
  D:/ "SSD" 353 of 953.9 GB free, SSD, nvme
! No media folder is set: audio and exports are kept in each project's own folder (Git ignores them there).
```

With no media folder, tell the human in a sentence what is recommended and why (a separate SSD
with room, so audio streams from another disk than the project's) and **let them choose the
drive**: ask, or open the choice in their window with `ui.showDialog --dialog media` (*File >
Media folder...*). It holds for every project on this computer, so ask once. Then:

```
maxdaw media.set --root "E:/MaxDaw Media"    # creates and checks the folder; moves nothing
maxdaw media.move --dryRun                   # what this project still has elsewhere ("toMoveMb" in media.info)
maxdaw media.move                            # copies, compares, then deletes the originals; "kept" says what stayed and why
```

* Pass on the `!` warnings of `media.info`: little space left, a drive that is not connected.
* `project.json` names audio as `audio/vox.wav` wherever the media folder is. `audio.import`
  copies files there; never put audio into the project folder yourself. Use the `file` it returns:
  in a Git repository, or next to a copy of the song, the name says what is in it
  (`audio/vox-3fa2c1.wav`), so that it means one recording for everybody.
* Copies, clones and worktrees of a song each have their own media folder (`copyOf` in
  `media.info`). After a merge the audio of the other one plays from there; `project.save` or
  `media.move` copies it (`borrowedFiles` counts what is left).
* **With no media folder, audio is only in the project folder where it was recorded**, and Git
  does not carry it. Worktrees of one repository find each other's while they exist, but
  `git worktree remove` deletes the recordings in it without a word: after the merge run
  `project.reload` and `project.save` in the main folder, see that `borrowedFiles` is 0 in
  `media.info` (`media.move` copies what is too much for a save), and only then remove the
  worktree. Clones do not find each other's audio at all: copy `audio/` from one to the other.
* On another computer the audio has to be copied too: `dir` in `media.info` says where to, on both
  sides. Clips and built-in samplers find it there by its name, such as `audio/kick.wav`.
  `project.open` and `project.reload` name what is not there in `warnings`; tell the human.
* Leave out `render --file` for the song's export: it goes to `renders/` in the media folder.
* A third-party sampler keeps the full path of its samples: do not `media.move` files that one
  plays from `audio/`.

### Versions are Git commits

```
maxdaw version.save --message "Refrão com acordes abertos"    # -> {"commit":"2cafab9","files":1,...}; saves the project too
maxdaw version.list --text
maxdaw version.restore --commit 138a19b                       # keeps the present state first: "backup" in the result
```

```
D:/Music/Song (main)
2cafab9  2026-12-25 21:39  composer: Refrão com acordes abertos
138a19b  2026-12-25 21:39  composer: Primeira ideia: acordes no Rhodes
```

* Save one after every meaningful step (a section written, a mix pass, before a bold change),
  with a message in the human's language that says what is new in the music. `project.undo` is
  for the last steps, a version for the way back tomorrow.
* It commits the project's own files and nothing else. The first one creates a repository in the
  project folder, unless the folder is in one already: **one repository for a collection of
  songs works too**, and each song lists only its own versions. After its folder was renamed there,
  the older ones are under the former name (`formerFolder` in `version.list`): give the folder that
  name again to restore one.
* **Never push** unless the human asks, and never add audio to the repository.
* Audio is not versioned: `version.restore` brings back the notes, sounds, mix and comments. Pass
  on its `warning`: recordings and samples that are not there are silent. `problems` from
  `version.save` or `project.save` is news for the human too: the project is saved, but its
  launcher, say, could not be written.
* A repository that encrypts the project's files (git-crypt) or passes them through another filter
  of its own: `version.*` refuse with `E_STATE`, and such a project is committed with Git itself.
* After a `git pull` or an edit of `project.json` by hand: `project.reload`. Until then saving
  fails with `E_STATE`, so nobody's work is overwritten; `--overwrite` would, so ask first.

### Showing the project to the human

Every saved project has **`Open in MaxDaw.exe`** in its folder: tell the human to double-click
it. **Never write `.cmd`, `.bat` or `.ps1` files to open a project.** For projects made before,
one command gives each its launcher (and `.gitignore`), without opening them:

```
maxdaw project.prepare --dir C:/Music --recursive      # -> {"folders":[...],"prepared":4}
```

To put it on their screen yourself:

```
maxdaw open C:/Music/Song
# -> {"instance":"Song-63474b","pid":76460,"project":"C:/Music/Song","started":true,"window":true}
```

It comes up where it is open already, else in a free MaxDaw, else in a new one, and replaces
nobody's work. Pass that `instance` to your next commands to work in the window they see. Over
MCP without a shell, `host.showWindow` shows the window of your own host.

## 3. Note notation

`clip.write` takes notes as text. Full grammar: `maxdaw help clip.write`.

| Write | Means |
|---|---|
| `C4` `F#3` `Bb2` `60` | a note (C4 = 60 = middle C); a bare number is a MIDI note |
| `:w :h :q :e :s :t` | 4, 2, 1, 1/2, 1/4, 1/8 beats; `q.` dotted, `e3` triplet, `h+e` tied, `:1.5` beats |
| `!pp` ... `!fff`, `!96` | velocity (ppp 16, pp 33, p 49, mp 64, mf 80, f 96, ff 112, fff 127) |
| *sticky* | an omitted duration or velocity repeats the previous one; they start at `q` and 100 |
| `[C4 E4 G4]:h` | chord; a member may have its own velocity `[C4 E4!60 G4]` |
| `r:q` `r:e*3` | rest |
| `x*N`, `( ... )*N` | repeat a note/chord/rest, or a group |
| `~` after a note | do not advance: the next item starts at the same beat |
| `@8` `@+2` `@-1` `@b3` `@b3+1.5` | move the cursor: clip beat 8, relative, start of the clip's bar 3 |
| `\|` | bar line: jumps to the next bar line, and warns when the bar overflowed |
| `kick snare hh ohh phh crash ride tomh tomm toml tomf clap rim` | GM drums (`music.drums` lists all and aliases) |

Examples (each one checked against `clip.write`):

```
D4:q!mf F4 A4 G4:e F4 | E4:h. r:q                 melody, two bars
[D3 F3 A3]:w | [Bb2 D3 F3]:h [C3 E3 G3]           chords
D2:w~ A4:q F4 D4 F4                               a held bass note under four quarters
A4:h G4 | F4:w @0 D3:w | Bb2                      two voices: write one, go back with @0, write the other
(kick:e hh snare hh)*4 | [kick crash]:q hh:e*6    a groove, then a crash on the next bar
C4:e3 D4 E4 F4:q. G4:e A4:h+e                     triplets, dotted, tied
C4:q!pp D4 E4!ff F4 | [C4 E4!60 G4]:w             velocities (sticky) and a chord member's own
@b2 E4:q F4 @b2+2 G4:h                            start writing in the clip's second bar
```

```
maxdaw clip.write --track t1 --notes "[D3 F3 A3]:w | [Bb2 D3 F3] | [C3 E3 G3] | [A2 C#3 E3]"
# -> {"clip":"c3","created":true,"length":16.0,"noteCount":12,"start":0.0,"track":"t1","written":12}
maxdaw clip.write --track t1 --start 16 --name "Refrão" --notes "[F3 A3 C4]:w"   # a new clip at beat 16
maxdaw clip.write --clip c3 --mode append --notes "[D3 F3 A3]:w"        # continue after the last note
```

Modes: `replace` (default) discards the clip's notes first, `merge` adds, `append` continues at
the next bar line. A clip grows to fit what you write and never shrinks (`--length` sets it;
notes hidden by shortening a clip stay hidden until it is lengthened again). A notation error
names the token and column, and nothing is written. A bar that overflows is written but
warned about, because the `|` then skips to the following bar line:

```
"warnings":["token 3 '|' (column 11): bar 1 is overfull: it holds 4 beats but the notes before this '|' reach beat 5 ..."]
```

Durations are sticky, so this usually means a `:w` or `:h` carried over further than meant.

**Editing a passage in place** (what `comment.get` prepares for you):

```
maxdaw clip.get --clip c9 --bars 4
# -> {"at":12.0,"indices":[24,25,26,27,28,29,30,31],"notes":"kick:e hh snare hh kick hh snare hh",...}
maxdaw note.remove --clip c9 --indices "[24,25,26,27,28,29,30,31]"
maxdaw clip.write --clip c9 --mode merge --at 12 --notes "kick:e hh snare hh snare:s!110*4 tomh!115 tomm toml tomf"
```

`at` is the clip beat where the notation starts; `@N` inside it counts from `at`, while `|`
follows the project's bar lines. Other note tools: `note.add/set/move/resize/remove`,
`clip.transpose`, `clip.velocity`, `clip.quantize --grid e --swing 0.667`,
`clip.humanize --timing 0.01 --velocity 8 --seed 7`, `clip.cc`, `clip.bend`, `clip.duplicate
--count 3`, `clip.split`, `track.duplicate`. `music.scale`, `music.chord`, `music.note` and
`music.duration` answer theory questions without guessing.

## 4. Choosing instruments

```
maxdaw instrument.list                       # ready-to-play sounds (built-in and saved by the human)
maxdaw instrument.list --tag bass            # also --query "legato violin"
maxdaw track.setInstrument --track t1 --instrument "Warm Pad"
maxdaw plugin.list --kind instrument         # every instrument plugin on this machine
maxdaw track.setInstrument --track t2 --plugin Hype      # a plugin in its default state
```

**Built in** (no plugin needed, deterministic): synth programs `Keys`, `Warm Pad`, `Strings`,
`Organ`, `Brass`, `Lead`, `Pluck`, `Sub Bass`, `Saw Bass`; drum kits `Standard Kit`, `Tight
Kit`, `Deep 808` (GM notes, so drum names in the notation just work); `builtin:sampler` plays a
WAV across the keyboard. `instrument.get --name Keys` shows a sound's range and notes.

**Synths with programs** (Hype, Electric and the like): search, pick, tune, then save it so it
is reusable by name.

```
maxdaw plugin.presets --slot p29 --query "lead soft" --limit 5     # matched, more, currentName
maxdaw plugin.setProgram --slot p29 --program "Lonely Lead"
maxdaw plugin.params --slot p29 --query glide                      # 2160 params: always filter
maxdaw plugin.setParam --slot p29 --param "Glide Time" --valueText "50 ms"
maxdaw instrument.save --slot p29 --name "Hype Lonely Lead" --category synth --tags '["lead","soft"]' --description "Soft mono lead with glide"
```

`--valueText` must read back as what you asked for: text outside the range or in other units
is refused (`E_INVALID`, nothing changes). The text comes from the plugin, so for some
parameters it can be inverted or coarse; `--value 0..1` is the fallback.

**Sample players** (Kontakt, Komplete Kontrol, BBC Symphony Orchestra) cannot be told through
the plugin API which library or patch to load. That takes a person (or an agent at the editor)
once:

1. `track.setInstrument --track t3 --plugin "vst3:Kontakt 8"` (or BBC Symphony Orchestra).
2. The human opens the plugin's window (`plugin.showEditor --slot p7`, or a click on the
   instrument button in MaxDaw's track header) and loads the library and patch.
   `plugin.screenshot --slot p7 --file shot.png` shows an agent what is loaded.
3. `instrument.save --slot p7 --name "BBC Violins 1 Long" --category strings --range
   '{"low":"G3","high":"C7"}' --notes "CC1 dynamics, CC11 expression"` with a description
   for whoever picks it later (also `--articulations`, `--drumMap`, `--settleSec`). The human
   can do the same from the window: *Save to instrument library...* in the slot's menu.
4. From then on any agent: `track.setInstrument --track t9 --instrument "BBC Violins 1 Long"`.

Ask for this with a comment (`--assignee human --tags question`) when the sound you need is not
in `instrument.list`. Things to know about sample players:

* **CC1/CC11.** Orchestral libraries (BBC Symphony Orchestra, most Spitfire and many Kontakt
  libraries) take the loudness of sustained notes from CC1 (dynamics) and CC11 (expression),
  which start at 0: without them notes can be silent. Write them with the notes, and shape
  crescendos with several points:
  `clip.cc --clip c12 --events '[[0,1,100],[0,11,127]]'`,
  `clip.cc --clip c12 --mode merge --events '[[8,1,60],[9,1,75],[10,1,90],[11,1,110]]'`.
* **One patch, one range.** BBC Symphony Orchestra loads one patch (default: Violins 1, Long)
  and lists no programs; notes outside the patch's range make no sound. Render and analyze warn
  with the pitches and first bar.
* **Settle time.** They stream samples for a while after loading; a render first waits for
  them (`waitedSec`, about 15 s for BBC Symphony Orchestra, 12 s for other third-party
  instruments; `--settleSec` overrides it).

`music.programs --query piano` lists General MIDI program names (what `midi.import` reports
as `gmProgram`), to pick a matching sound after an import.

## 5. Mixing by measurement

You cannot hear the mix, so measure it. `render` bounces offline (faster than realtime, no
audio device, deterministic) and measures; `analyze` measures one track alone or a file.

```
maxdaw render                                        # whole song -> renders/<name>.wav in the media folder (a temp folder if never saved)
maxdaw render --keepPrevious                         # the same, and the export it replaces goes to history/ ("previous")
maxdaw render --start 64 --end 96 --file C:/Temp/chorus.wav    # one section; without --file it would replace the song's export
maxdaw render --tracks '["*"]'                       # also one stem per track (post-fader)
maxdaw analyze --track t4 --start 0 --end 32         # one track, rendered alone
maxdaw render --no-analyze                           # quick: duration, peak and perTrack only
```

| Field | Meaning | Rule of thumb (a start, not a law: the human decides) |
|---|---|---|
| `lufs` | integrated loudness (BS.1770) | streaming masters sit near -14 LUFS; sketches -16..-12 |
| `truePeakDb`, `peakDb` | inter-sample and sample peak | true peak at or below -1 dBTP; `clipping` must be false |
| `crestDb` | peak minus RMS | under ~8 dB sounds squashed; 10-18 dB is open and dynamic |
| `loudness.lufs[]` | loudness over time (`stepSec`) | sections should differ: compare verse and chorus (a few LU) |
| `spectrum.<band>Db` | share of energy per band, dB relative to the total | `highDb` far below -20 often reads as dark; a band near 0 dominates |
| `spectrum.bandRmsDb` | absolute band levels | compare renders before and after an EQ move |
| `spectrum.centroidHz` | spectral centre of mass | lower = darker |
| `stereo.width` | 0 mono, 0.5 uncorrelated, 1 out of phase | a narrow mix often sits below 0.2; `correlation` < 0 is a phase problem |
| `silence` | leading/trailing silence and gaps (below -60 dBFS) | unexpected gaps = a part that did not play |
| `perTrack.<id>.activeRmsDb` | a track's level while it plays | balance parts with this, not with `rmsDb` (averaged over its rests) |
| `perTrack.<id>.silent`, `silentNotes`, `notes` | did it sound | a track with notes and `silent: true` has no sound loaded |
| `perTrack.<id>.tailSec`, `soundingAtEnd`, `tailTruncated` | how long it rang on | a 30 s cut tail means an effect or a patch's own delay never decays |
| `warnings` | what could not be played | read them every time |
| `waitedSec` | time spent waiting for sample players | not part of the song |

Bands: sub 20-60 Hz, bass 60-250, lowMid 250-500, mid 500-2k, highMid 2k-6k, high 6k-20k.

**While a render runs, everything is locked**, for you, other agents and the human, so the file
is exactly the project everybody sees: edits, undo, playback, opening a project and
`host stop` fail with `E_STATE`. Reading, comments, `project.save` and `version.save` go on. Do
not work around it: wait.

```
maxdaw render.status --text      # "Exporting .../Long.wav by composer: 2%, rendering 0:04 of 16:00 (1 s so far)"
maxdaw render.cancel             # stops your own export; the old file stays as it was
```

The human sees the progress on a card in the window and can cancel too; your `render` then fails
with `E_CANCELLED`: ask before you start it again. Never cancel an export that somebody else
started (`by`). A second render waits for the first (`waiting`), which locks nothing. `analyze`
does not lock. Use `--keepPrevious` when the human may want to compare with the last mix.

**Tools.** Built-in effects: `builtin:eq`, `compressor`, `limiter`, `reverb`, `delay`,
`chorus`, `gain` (`plugin.list --format builtin`). Every parameter is in `plugin.params --slot
<slot>`.

```
maxdaw fx.add --track t4 --plugin builtin:compressor
maxdaw track.set --track t4 --volumeDb -3 --pan -0.2
maxdaw track.add --name "Reverb Bus"                              # a bus is an ordinary track
maxdaw fx.add --track t21 --plugin builtin:reverb
maxdaw plugin.setParam --slot p22 --param mix --value 1            # 100% wet on a bus
maxdaw send.add --track t7 --to t21 --gainDb -12
maxdaw fx.add --track master --plugin builtin:limiter              # master effects: --track master
maxdaw plugin.setParam --slot p20 --param ceiling --valueText "-2 dB"
maxdaw automation.add --track t1 --target volume --points '[[0,-12],[16,0]]'
```

**Ducking (sidechain).** Let the kick push the bass or pad down, so both have room. The
compressor sits on the pad and listens to the kick's track:

```
maxdaw fx.add --track t4 --plugin builtin:compressor               # -> slot p9
maxdaw fx.setSidechain --slot p9 --from t1                         # t1 = the kick's track
maxdaw plugin.setParam --slot p9 --param threshold --valueText "-30 dB"
```

The source is taken before its fader and mute, so a muted track with a steady kick pattern
works too (a "ghost" kick). `builtin:compressor` listens to it at once; third-party plugins
usually have a switch to turn on as well, named after SC, Side Chain or External (Native
Instruments' Solid Bus Comp: `plugin.setParam --slot p9 --param "SC Mode" --value 1`).
`plugin.buses --slot p9` says whether a plugin has the input.

**One instrument, several tracks.** To mix the kick apart from the snare, or the parts of a
multitimbral sampler, send the instrument's extra outputs to tracks of their own:

```
maxdaw plugin.buses --slot p1                                      # its outputs and where they go
maxdaw plugin.setOutput --slot p1 --output 2 --to new              # a new track below the instrument's
maxdaw plugin.setOutput --slot p1 --output 3 --to t5               # or one you have
```

`builtin:drums` has an output per group (2 kick, 3 snare, 4 hi-hat, 5 toms, 6 cymbals, 7
percussion). In Kontakt and other samplers the sounds must also be assigned to those outputs
in the plugin's own window. Notes stay on the instrument's track.

The limiter's ceiling limits sample peaks; true peaks can pass it by about 1 dB, so for
-1 dBTP set the ceiling near -2 dB and check `truePeakDb`.

**Iterate like an engineer:** one change, render the range it affects, compare the numbers
with the previous render, keep what improved. When a number and the human disagree, the human
wins: ask.

## 6. Seeing the DAW

| To see | Command |
|---|---|
| The whole song as the human sees it | `ui.screenshot --file song.png --fit` |
| Some bars, all tracks | `ui.screenshot --file chorus.png --target arrange --bars 9-16` (with more tracks than fit, `allTracksInView` is false and `tracksInView` lists the ones shown) |
| The mixer, the comments panel | `ui.screenshot --file mix.png --target mixer` (`--target comments`) |
| A clip in the piano roll | `ui.pianoroll.snapshot --clip c3 --file roll.png` |
| A clip as text (cheap) | `clip.show --clip c3 --bars 4` (ASCII piano roll) |
| The sound over time | `render --spectrogram spec.png --waveform wave.png`, `analyze --track t2 --spectrogram t2.png` |
| A dialog of the window (`export`, `versions`, `media`, ...) | `ui.showDialog --dialog versions`, then `ui.screenshot --file v.png --target dialog` |
| A plugin's own window | `plugin.screenshot --slot p7 --file p7.png` (needs a desktop session) |

These work on a headless host (the window is drawn off screen); the PNGs are 1200x400 for
analysis and the window size for screenshots. `exportCard` in a screenshot's result says that an
export's card covers the window. To show the human something, use
`ui.showComment --id n12` (jumps there and opens the thread) or `ui.timeSelection --bars 5-6
--tracks '["t3"]'` (highlights a range). `transport.play --bars 12-13 --loop` plays a passage
on a loop until `transport.stop` (audible when the window is open or the audio device is in
use).

## 7. MIDI files

```
maxdaw midi.import --file C:/Music/ref.mid                 # one new track per MIDI track/channel
maxdaw midi.import --file riff.mid --track t2 --start 16   # all notes into one new clip on t2
maxdaw midi.export --file C:/Music/song.mid                # every track with MIDI clips (type 1, 480 PPQ)
maxdaw midi.export --file verse.mid --tracks '["t1"]' --range '[0,16]'
```

An import at beat 0 into a project without clips takes over the file's tempo and time
signatures (`--tempo` forces it on or off). Imported tracks have no instrument yet: the result
reports each one's channel (10 = drums) and General MIDI program; choose sounds with section 4.

## 8. Recording from the human's keyboard

What the human does, in the window: arm the track (**R** in its header), press **Record**
in the transport bar, play, press **Stop**. A count-in plays first (`metronome.set
--countInBars 1`). Armed tracks also play the keyboard live without recording.

What an agent can do and see:

```
maxdaw device.midi.list                      # inputs: connected, enabled, open, active, lastMessageMsAgo
maxdaw track.set --track t1 --arm
maxdaw transport.record --from 16 --countInBars 1
maxdaw transport.stop                        # -> "recorded":[{"track","clip","notes"}], one undo step
maxdaw track.set --track t1 --no-arm
```

* To check the keyboard reaches the host, ask the human to press a key and read `active` /
  `lastMessageMsAgo` in `device.midi.list` (inputs open with the audio device: first
  `transport.play`, `midi.send` or a visible window).
* A take is a new MIDI clip per armed track, snapped to bar lines, in one undo step.
  `transport.stop` says "No MIDI arrived ..." when nothing was played. A take the human made
  from the window shows in `project.overview` and in `project.history` as a step `by` the
  human. Nothing wakes an agent for it: ask the human to leave a comment when the take is done
  (`comment.wait` returns on that), then `clip.get` it and tidy it (`clip.quantize --grid s
  --strength 0.6`).
* `midi.send --track t1 --pitch 60` plays one note on a track now, to let the human hear a sound.

## 9. Asking and answering

Everything about comments, with the exact output of each command, is in
[COLLABORATION.md](COLLABORATION.md). In short:

```
maxdaw comment.list                                    # your queue
maxdaw comment.get --id n11                            # request + music there; act on it
maxdaw comment.resolve --id n11 --resolution "Virada no compasso 4: caixa em semicolcheias e tons descendo"
maxdaw comment.add --track t1 --assignee human --tags question --message "Rhodes ou piano acústico nas teclas?"
maxdaw comment.wait --since 7 --timeoutSec 300         # long poll for the human's answer
```

What the human says *while* you work comes to you by itself: section 12.

## 10. Efficient patterns

* **Read little.** `project.overview --text` instead of `project.json`, `track.list` and
  `clip.list`; `clip.get --clip c3 --bars 12-13` instead of a whole clip; `comment.get` (it
  already holds the notes at the spot); `plugin.params --query cutoff` and `plugin.presets
  --query pad --limit 20` instead of full lists; `help <command> --text` instead of
  [COMMANDS.md](COMMANDS.md).
* **Write in one go.** `maxdaw batch --file parts.txt` runs one command per line (CLI style or
  JSON) as ONE undo step, all-or-nothing; lines starting with `#` are comments. A long part is
  easiest to generate with a small script that writes this file.

  ```
  # parts.txt
  marker.add --beat 0 --name Intro --length 8
  marker.add --beat 8 --name Refrão
  track.set --track t4 --volumeDb -3
  clip.write --clip c6 --mode merge --at 16 --notes "D2:w"
  {"cmd":"clip.cc","params":{"clip":"c3","events":[[0,1,100],[0,11,127]]}}
  ```

  A batch cannot use an id created earlier in the same batch: create tracks first, then batch
  the rest with the ids they returned. Long-running commands (`render`, `analyze`,
  `comment.wait`, `media.*`, `version.*`, `live.*`, ...) are refused inside a batch. MCP: `maxdaw_run` with `commands: [...]`.
* **Complex params without quoting.** `--json '{"clip":"c3","events":[[0,1,100]]}'` passes all
  params as one object.
* **Render small.** `--start/--end` for the section you changed, `--no-analyze` for a quick
  level check, `--loudnessStepSec 2` for a shorter loudness curve, stems only when needed.
* **Wait, do not poll.** `comment.wait --since <cursor>` returns as soon as the human
  comments, replies or resolves.

## 11. Common errors and fixes

| You see | Why | Fix |
|---|---|---|
| exit 3, `E_CONNECTION` | no host for this instance/data dir (or `--no-autostart`) | `maxdaw host status`; same `--instance` and `MAXDAW_DATA_DIR` as the host |
| exit 3, `E_CONNECTION` "running but not responding" | the host took the connection but did not answer | wait a moment and retry; if it stays, end that maxdaw-host process |
| exit 1, `E_TIMEOUT` | your `--timeout` ran out; the command may still finish in the host | check the state (`project.overview`) before retrying; allow more time |
| `E_NOT_FOUND` "No track with id 't3'" | ids have gaps; that id never existed or was deleted | use the id the command returned; the hint lists valid ones |
| `E_NOT_FOUND` "Unknown command" / `E_INVALID` "unknown param" | typo | the hint says "Did you mean ...?"; `help <group>` |
| `E_INVALID` "notation: token 4 'H4' (column 12)" | bad note, drum name or duration | fix that token; nothing was written |
| `warnings`: "bar 1 is overfull" | a sticky duration carried over | give the note its duration, or drop the `\|` |
| `E_STATE` "unsaved changes" on `project.new`/`open`, `host stop` | it would lose work | `project.save` first, or `--discard` (`host stop --save`) |
| `E_STATE` "has to wait: an audio export is running" | the project is locked while a render runs | wait (`render.status`); section 5 |
| `E_STATE` "The human says stop: ..." | they want you to change course before you do anything else | read it (`live.messages`), answer with `live.reply`, then go on differently; section 12 |
| `E_CANCELLED` from `render` | somebody pressed Cancel or ran `render.cancel` | nothing was written; ask the human before exporting again |
| `E_STATE` "was changed by something else" on `project.save`, `version.save`, `host stop --save` | Git, another host or an editor wrote the project's files | `project.reload` takes over what is on disk; `--overwrite` replaces it, so ask first |
| `E_STATE` "The human has ... open in this MaxDaw" | `project.new`/`open` or `project.save --dir` would take their project away; "with unsaved changes": `--discard` would drop those too | go on in theirs; for another project your own `--instance` (over MCP the `instance` of `maxdaw_run`), or `maxdaw open <folder>` to show it to them; or ask them to save and close that window, then try again |
| the same on `host stop`, `host.hideWindow` | it would close their window | leave the host running; `project.save` is enough |
| `E_STATE` "... is open in the MaxDaw Song-63474b" on `project.open` | another host has that project open | work there: `--instance Song-63474b` |
| `alreadyOpen: true` from `project.open` | the human has it open here; nothing was loaded again | go on: you see their unsaved edits too |
| `alsoOpenIn` in the result of `project.open` | you opened it with `--discard` although another host has it | close one of the two: the second one to save gets `E_STATE` |
| `media.info` "NOT AVAILABLE", audio missing | the drive of the media folder is not connected | ask the human to connect it; do not choose another folder instead |
| `E_STATE` "cannot run inside a batch" | `render`, `analyze`, ... in a batch | run it on its own after the batch |
| `E_INVALID` "'25 %' is outside the range" on `--valueText` | the text does not match the parameter's display | read `plugin.params --query`; use its unit or `--value 0..1` |
| `E_INVALID` position outside the clip on `comment.add --clip` | positions are project bars, and must lie in the clip | use the clip's bars (the hint names them) |
| render warning: track rendered silent | no patch loaded, CC1/CC11 at 0, samples still loading | load a sound (section 4), write CC1/CC11, keep the settle wait |
| render warning: notes made no sound | outside the loaded patch's range | transpose, or pick a patch that covers them |
| `tailTruncated: true`, `soundingAtEnd` | a delay/reverb or a patch's own delay never decays | lower feedback, turn off the patch's delay, or `--tailSec` |
| `comment.wait` wakes for your own edits, with a `hint` | you kept the default name `cli` | set `MAXDAW_AUTHOR` |
| the window shows another project | the agent and the window use different instances | use the instance the window's host runs (`maxdaw host list`) |
| a relative path lands somewhere odd | relative paths are resolved against the client's working directory (for MCP: the server's) | pass absolute paths |

## 12. While the human follows you: MaxDaw Live

MaxDaw Live is a small window of its own in which the human sees what agents do while they do
it: the notes as you write them, what is being recorded and how far it is, what you say. They
can listen to the song there, to one instrument, or to a recording while you make it, without
touching your host, and write to you. Your edits and
recordings show by themselves, also from headless hosts. The rest is up to you.

### Say what you do

```
export MAXDAW_SONG=Samuel                                                     # PowerShell: $env:MAXDAW_SONG = "Samuel"
maxdaw live.say --message "Gravo os violinos mais suaves, para o oboé aparecer" --next "as violas" --step 3 --of 8   # -> {"song":"Samuel","window":true}
maxdaw live.say --part Violinos --file D:/take/violinos.wav                   # a finished part
maxdaw live.say --mix --file D:/take/mix.wav --message "Primeira mixagem"     # the whole song
```

* **When a step begins, say what you do and why**, in one or two sentences in the human's language, with
  `--next` (what comes after it), `--step` and `--of`. The window has one place for your thought, for the
  whole song and not for each instrument: the newest sentence replaces the one before, from whichever
  host you say it, and it is how the human notices early that something goes the wrong way. Say too
  what MaxDaw cannot see: that you are writing a script, or putting recordings together elsewhere.
  Not every edit: those are shown already.
* **Call things by their instrument.** The window has a line for each instrument of the song, and finds
  it by name: the track of the mix, the track or instance it is recorded in and the part you hand over
  are one line when they are called the same ("Violas"). There the human mutes it or hears it alone.
  An instance for a whole section ("ni-samuel-cordas") has a line for each of its tracks; when you hand over
  one recording of all of it, they can only be muted together.
  The project in which you put the parts together, with a track for each, is the song itself.
* **Hand over every finished part and every mix.** The human's *Ouvir a música* plays the newest
  mix, else all finished parts together, so each file begins where the song begins. It is copied:
  yours may change or go. A part given again replaces the one before. What you render of an
  instrument from its beginning counts as its part too, until you hand one over: give the part the
  name of its track, or the human hears both.
* **Name the song**, so that everything about it is found together. With `MAXDAW_SONG` set before
  you start a host (or `--song` on a `live.*` command) it is that name; else it is the project's
  folder, else the instance. If you record with many short hosts, one per instrument, set
  `MAXDAW_SONG` and call each instance after its instrument (`violinos`), or use instances of one
  family: `ni-samuel-violinos` and `ni-samuel-violas` are the parts "Violinos" and "Violas" of
  "Samuel". Once a project has a folder, an instance name that
  does not occur in its name or folder (`opus-1`) says nothing about the song any more.

### Read what the human says

Their message comes with the result of your next command, on any host of that song. Nothing else
about that command changes:

```
maxdaw track.set --track t1 --volumeDb -3
stdout: {"id":"t1","volumeDb":-3.0}
stderr: {"human":{"hint":"The human follows your work and says this now: ...","messages":[{"about":"Violinos, compassos 2-3","id":"m1","text":"Mais suave aqui, por favor"}]}}
```

* Over MCP it is a second text next to the result.
* **Scripts must not throw stderr away** (`2>/dev/null`, output shown only when a command fails):
  pass on the lines that begin with `{"human"`, or you will never hear them.
* **No command for a while?** You are writing, calculating, waiting: ask with `live.messages`
  between two steps. It needs no host. The `live.*` commands do not bring the words themselves, but
  `unread` in the result of `live.say` says that there are some.
* With `comment` it is a comment they wrote in a MaxDaw, and `instance` says in which: work on it
  there (`maxdaw --instance <that> comment.get --id n4`).
* With `by` it was not the human but another agent at work on the song: a request between
  colleagues, not the human's word.
* Take it into account before you go on, and say what you will do about it with `live.reply`. That, or
  `live.messages`, marks it as read; until then it comes again now and then:

```
maxdaw live.messages --text                                              # m1 (Violinos, compassos 2-3): Mais suave aqui, por favor
maxdaw live.reply --id m1 --message "Certo: regravo com menos ataque"
```

* Without `--id` a reply goes to the last message you were told or have read. `unread` in its result
  lists others that wait for you: read them with `live.messages`.
* **A message can say stop** (*Parar e enviar*). It cancels the render you have running, and
  your edits, renders and analyses fail with `E_STATE` "The human says stop: ..." on every host
  of that song until you have read it with `live.messages` or `live.reply`. Then change course.
  Never go around it with another song name, `MAXDAW_LIVE=off` or by editing `project.json`.
* **`"hold": true` says stop and wait**: they pressed stop without a word and are about to say
  why. Nothing works for anybody until they do, nor for you until you have read what they say. Wait for it, as often as it takes:

```
maxdaw live.messages --wait 45 --text                                    # returns as soon as they write or let you go on
maxdaw live.reply --id m4 --goOn --message "Continuo, como você disse no chat"   # only when they told you so elsewhere
```

* Each agent reads for itself, under its name (`MAXDAW_AUTHOR`): give every one its own. Those that
  share a name are one: `"readElsewhere": true` says that another of your name has read this while
  you worked here, so make sure that this work follows it too.
* A `comment.wait` returns when they write in MaxDaw Live, like one whose time is over.

What must be done at an exact place, or later, is still a comment (section 9);
[COLLABORATION.md](COLLABORATION.md) compares the two.

### The window is theirs

It comes up by itself when an agent begins to edit or record and no MaxDaw window shows that
project, unless the human has closed it or switched that off. Never open or close it unasked: run
`live.show` (or `maxdaw live`) when they want to see it, and `live.listen` (`--only Violas` for
single instruments) and `live.set` when they ask for what these do. When they have closed it and
want a way to open it by themselves, offer `live.shortcut`: an icon on their desktop, which they can
pin to the taskbar. While a game or a film fills their screen it stays out of the way. `live.tell`
is for a human at a terminal, or for writing to other agents. `maxdaw live.status --text` tells what
is going on in every song. When `live.show` answers with a `note`, the open window is that of
another version of MaxDaw: tell the human to close it, then run it again.
