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
* **Which host.** One host (`maxdaw-host.exe`) holds one open project; every command except
  `host status`/`host stop` starts a headless one when none runs. To work in the project the
  human has open, use the same instance (`default` unless they chose one). To experiment
  without touching it, use your own: `MAXDAW_INSTANCE=sketch` or `--instance sketch`.
  `maxdaw host start --gui` opens the window on the host you are using, so the human sees
  your edits as you make them.
* **Output contract.** stdout is the JSON result only; `--text` prints the text form of
  `project.overview`, `clip.show` and `help`. Errors go to stderr as
  `{"error":{"code","message","hint"}}`: read the `hint`, it says how to recover. Exit code
  0 ok, 1 command failed, 2 usage, 3 host unreachable.
* **Ids** (`t1` track, `c4` clip, `p2` plugin slot, `s5` send, `m6` marker, `n7` comment) come
  back from every command and are never reused, so there are gaps (`t1`, then `t4`). Always use
  the id a command returned.
* **Time** is in beats (quarter notes) from the project start, beat 0. Bars are 1-based and
  follow the time signatures: `--bars 5-6`, `--at 5.3` (bar 5, beat 3).
* **Quoting JSON params.** Array and object params take JSON: `--events '[[0,1,100]]'`. Single
  quotes work in bash and PowerShell 7. In Windows PowerShell 5.1 escape inner double quotes
  (`'[\"*\"]'`). A batch file (section 9) needs no shell quoting at all.
* **Text is UTF-8 everywhere**: names, comments and notation keep accents
  (`"Refrão"`, `"virada mais agressiva"`). Answer the human in their language.
* **Finish cleanly**: save, resolve what you did, then `maxdaw host stop --save` if you started
  the host. Never stop a host someone else started.

## 1. The workflow

```
overview -> comment queue -> plan -> instruments -> write -> render/analyze -> look -> iterate -> report back
```

**1. Orient.** Open or create the project and read it in one call:

```
maxdaw project.open --dir C:/Music/Song           # or: project.new --name Song --bpm 92 --key "D minor" --dir C:/Music/Song
maxdaw project.overview --text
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

**4. Instruments.** Section 3.

**5. Write.** Section 2. One `clip.write` per part, or a whole arrangement in one `batch`
(section 9).

**6. Render and measure.** Section 4: `maxdaw render`, read `lufs`, `truePeakDb`, `perTrack`,
`spectrum`, `warnings`.

**7. Look.** Section 5: `ui.screenshot --fit`, a spectrogram, a piano-roll picture.

**8. Iterate.** Change one thing, render the range you changed (`--start/--end`), compare.

**9. Report back.** Resolve each comment with one sentence saying what you changed and where
(`comment.resolve --id n7 --resolution "..."`), ask with `comment.add --tags question
--message "..."` (an agent's comment is for the human unless `--assignee` says otherwise),
point the human at a spot with `ui.showComment --id n7`, and `project.save`.

## 2. Note notation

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

## 3. Choosing instruments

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

## 4. Mixing by measurement

You cannot hear the mix, so measure it. `render` bounces offline (faster than realtime, no
audio device, deterministic) and measures; `analyze` measures one track alone or a file.

```
maxdaw render                                        # whole song -> <project>/renders/<name>.wav (a temp folder if never saved)
maxdaw render --start 64 --end 96 --file C:/Music/Song/renders/chorus.wav    # one section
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

## 5. Seeing the DAW

| To see | Command |
|---|---|
| The whole song as the human sees it | `ui.screenshot --file song.png --fit` |
| Some bars, all tracks | `ui.screenshot --file chorus.png --target arrange --bars 9-16` (with more tracks than fit, `allTracksInView` is false and `tracksInView` lists the ones shown) |
| The mixer, the comments panel | `ui.screenshot --file mix.png --target mixer` (`--target comments`) |
| A clip in the piano roll | `ui.pianoroll.snapshot --clip c3 --file roll.png` |
| A clip as text (cheap) | `clip.show --clip c3 --bars 4` (ASCII piano roll) |
| The sound over time | `render --spectrogram spec.png --waveform wave.png`, `analyze --track t2 --spectrogram t2.png` |
| A plugin's own window | `plugin.screenshot --slot p7 --file p7.png` (needs a desktop session) |

These work on a headless host (the window is drawn off screen); the PNGs are 1200x400 for
analysis and the window size for screenshots. To show the human something, use
`ui.showComment --id n12` (jumps there and opens the thread) or `ui.timeSelection --bars 5-6
--tracks '["t3"]'` (highlights a range). `transport.play --bars 12-13 --loop` plays a passage
on a loop until `transport.stop` (audible when the window is open or the audio device is in
use).

## 6. MIDI files

```
maxdaw midi.import --file C:/Music/ref.mid                 # one new track per MIDI track/channel
maxdaw midi.import --file riff.mid --track t2 --start 16   # all notes into one new clip on t2
maxdaw midi.export --file C:/Music/song.mid                # every track with MIDI clips (type 1, 480 PPQ)
maxdaw midi.export --file verse.mid --tracks '["t1"]' --range '[0,16]'
```

An import at beat 0 into a project without clips takes over the file's tempo and time
signatures (`--tempo` forces it on or off). Imported tracks have no instrument yet: the result
reports each one's channel (10 = drums) and General MIDI program; choose sounds with section 3.

## 7. Recording from the human's keyboard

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

## 8. Asking and answering

Everything about comments, with the exact output of each command, is in
[COLLABORATION.md](COLLABORATION.md). In short:

```
maxdaw comment.list                                    # your queue
maxdaw comment.get --id n11                            # request + music there; act on it
maxdaw comment.resolve --id n11 --resolution "Virada no compasso 4: caixa em semicolcheias e tons descendo"
maxdaw comment.add --track t1 --assignee human --tags question --message "Rhodes ou piano acústico nas teclas?"
maxdaw comment.wait --since 7 --timeoutSec 300         # long poll for the human's answer
```

## 9. Efficient patterns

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
  `comment.wait`, ...) are refused inside a batch. MCP: `maxdaw_run` with `commands: [...]`.
* **Complex params without quoting.** `--json '{"clip":"c3","events":[[0,1,100]]}'` passes all
  params as one object.
* **Render small.** `--start/--end` for the section you changed, `--no-analyze` for a quick
  level check, `--loudnessStepSec 2` for a shorter loudness curve, stems only when needed.
* **Wait, do not poll.** `comment.wait --since <cursor>` returns as soon as the human
  comments, replies or resolves.

## 10. Common errors and fixes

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
| `E_STATE` "cannot run inside a batch" | `render`, `analyze`, ... in a batch | run it on its own after the batch |
| `E_INVALID` "'25 %' is outside the range" on `--valueText` | the text does not match the parameter's display | read `plugin.params --query`; use its unit or `--value 0..1` |
| `E_INVALID` position outside the clip on `comment.add --clip` | positions are project bars, and must lie in the clip | use the clip's bars (the hint names them) |
| render warning: track rendered silent | no patch loaded, CC1/CC11 at 0, samples still loading | load a sound (section 3), write CC1/CC11, keep the settle wait |
| render warning: notes made no sound | outside the loaded patch's range | transpose, or pick a patch that covers them |
| `tailTruncated: true`, `soundingAtEnd` | a delay/reverb or a patch's own delay never decays | lower feedback, turn off the patch's delay, or `--tailSec` |
| `comment.wait` wakes for your own edits, with a `hint` | you kept the default name `cli` | set `MAXDAW_AUTHOR` |
| the window shows another project | the agent and the window use different instances | use the instance the window's host runs (`host status`) |
| render file named `Can____o.wav` | the default file name keeps only ASCII letters, digits, `-` and `_` | pass `--file` with the name you want |
| a relative path lands somewhere odd | relative paths are resolved against the client's working directory (for MCP: the server's) | pass absolute paths |
