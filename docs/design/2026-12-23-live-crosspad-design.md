# Live CrossPad: the computer shows and drives the connected board

Date: 2026-12-23. Status: approved by the owner, 2026-12-23.
Repositories: platform-idf, crosspad-core, crosspad-gui, crosspad-pc, the apps.

## Intent

A person working on a CrossPad has a large, sharp picture of it on the computer
and can drive it from there. It works like a multiplayer game: the board is the
server and owns the truth, the computer is a client that shows it and sends it
inputs. What happens on the board is on the computer at once: the screen, the
pads and their light, the transport, a kit made a second ago, a sample just cut.

Today's desktop view (`CrossPad --follow`) replays the board's inputs
(`docs/subsystems/twin-protocol.md`). That gives an identical screen as long as
the screen follows from inputs. Measured 2026-12-23 on v1.2.2-rc1 at 320x240:

| Screen | Result |
|---|---|
| Home; Arrange's timeline, with the song's files on the computer | same but for the CPU/voices meter (0.4-0.5 % of pixels) |
| Song list | another list and focus: each side reads its own card folder |
| Song started by a verb | the board plays at bar 2.3, the view stands at 1.1 |
| Freezing | the view rendered its own freeze (50 %, the board 95 %) and saved its own `sequences.json` |
| MIDI + Audio profile | the link holds: 49 frames/s, none lost, MIDI echo 1.0 ms median |

So the inputs are right. What is missing is state, files, a way back to the
board, and a view that decides nothing itself.

## Goals

1. The view is right about everything it shows, not only what inputs decide.
2. A kit, sample, song or scene saved on the board shows on the computer by
   itself.
3. Mouse, wheel and keys on the computer drive the board.
4. All of it works in the MIDI + Audio USB profile, which has no CDC.
5. The view is the device: its front with lit pads, or the display alone, sharp
   at any size.
6. One program: `bin/CrossPad` is the live view and the simulator.

Figures to meet, measured on a board:

| What | Target |
|---|---|
| Input on the board to the picture on the computer | 60 ms or less, 95th percentile |
| Mouse on the computer to the picture on the computer | 100 ms or less, 95th percentile |
| Transport position, view against board | within 30 ms |
| Kit or song saved on the board to its name in the computer's list | 1 s or less |
| One-shot of 500 kB saved to its waveform | 3 s or less, also while a song plays |
| Audio on the board | no underrun and no late note more than with no computer attached |

The two file figures rest on the measurement in "What stage 0 found".

## Non-goals

- **Editing without the board.** With the board gone the view keeps its last
  picture, says so, and takes no input. There is no merge and no conflict,
  because there is one owner. (Decided by the owner, 2026-12-23.)
- Writing files to the board's card. Uploads stay with `tools/fs_transfer.py`
  and USB transfer mode.
- Sound from the view. In MIDI + Audio the computer already has the board's
  sound as a USB audio device.
- BLE and Wi-Fi as carriers. The messages do not rule them out.
- Two boards in one window. `--follow <port>` picks one.

It has failed, whatever else works, if the view can show something untrue
without saying so, if it writes to the board's card itself (what the board saves
because a person pressed SAVE from the computer is the board's own write), or if
attaching a computer disturbs the sound.

## Approaches

**A. Inputs, plus the board's state and files (chosen).** Keep the replay for
screens; add a state channel and a file channel; make the view passive. Sharp at
any size, small on the wire, and most screens need no change. Cost: new firmware,
and two kinds of truth (replayed and sent) that have to agree.

**B. Every app sends its whole state**, as REPS does (`twin/app_feed.h`). The most
exact, but it is work in each app, for good. Used here only where A is not enough.

**C. Send the pixels.** Always identical and simple. Rejected: 320x240 stays
320x240 in a large window, it loads the display path, and it competes with files
for the same USB pipe.

## Design

```
 CrossPad (owner)                              computer (client)
 inputs LVGL read ── 09 lockstep ───────────►  replayed at the board's ticks
 state sections   ── 0C state ──────────────►  model -> transport, LEDs, work, meters
 card changed     ── 0E files ──────────────►  mirror of the card -> lists, waveforms
 LVGL indevs      ◄─ 0D input ───────────────  mouse, wheel, keys, pads
```

All of it is `F0 7D 1F <sub> ... F7` on the companion channel. Every addition is
a new sub, so `kProtocol` stays. Older firmware keeps today's behaviour, and the
view says what is missing. The board announces what it has with a new field at the
end of `TWIN_HELLO`: `caps=state,files,input`.

### 1. State channel (`0C`, board to computer)

State is a set of **sections**. Each has an id, a revision and a whole value,
never a difference, so the newest one always suffices.

| Section | Contents | Sent |
|---|---|---|
| transport | stopped / playing / recording, song or pattern mode, position, tempo, loop | on change; every 100 ms while playing |
| song | path, revision, tracks armed, unsaved changes and their revision | on change |
| kit | path, display name, revision, unsaved changes and their revision, per engine | on change |
| work | what runs (loading, freezing, bouncing, exporting, converting), its subject, percent, error | on change, at most 10/s |
| leds | 16 colours and the strip's brightness, as driven | on change, at most 30/s |
| meters | output levels, voices, CPU, memory | 10/s while the screen or the body shows them |
| device | firmware kit, whether it has a top bar, USB profile, card present and its id | on change |

- Frame: sub, section, revision, `lv_tick`, sequence number, bytes packed as in
  kind 4. The layouts live in one header shared by both sides
  (`crosspad-gui/twin/state_sections.h`), with a version byte per section.
- When a computer starts to follow, the board sends every section. A gap in the
  sequence numbers makes the computer ask for all of them again.
- Between two transport frames the computer runs the position on at the tempo,
  from the board's tick.
- **Joining in the middle.** Edits not saved yet are in no file, and a view that
  came late did not see them made. So the board can also send a **draft**: the
  open kit, scenes or song, written by the same code that saves them, but into
  memory and over channel `0E`. The computer asks for the drafts when it starts to
  follow, after a gap, and when the `song` or `kit` section says "unsaved changes"
  with a revision it does not have. An app whose page, tool or selection cannot
  be reached by app, focus and scroll sends that little as its own feed.
- `TWIN_STATE` stays the safety net for app, focus and scroll. `song=` in it is
  used only when there is no state channel.
- Nothing is allocated and nothing is sent while no computer follows, as today.

### 2. A view that decides nothing

In a view, whatever the replay would start is refused, and what a screen asks for
is answered from the model:

- The song engine, the pattern sequencer and the sample tools report the board's
  transport, freeze, bounce and progress. They start no playback, freeze, bounce
  or render of their own.
- The view never writes to the mirror of the card. Edits replayed from inputs
  change the view's memory, so they are visible at once; the board's saved file
  then replaces them.
- When the board's file differs from what the view holds in memory, the board's
  file wins and the screen is rebuilt in place: same app, focus and scroll.

`SongEngine` is `final`, so this is either a wrapper round `ISongEngine` or a
follow mode inside it. That choice is the builder's. The rule is that apps do not
ask "am I a view?"; the services they use already answer correctly.

### 3. File channel (`0E`)

**Noticing a change.** Files are written from many places (core's kit, song,
sequencer and sample tools code, the Mixer app, REPS, `FS_PUT`), partly through
`IFileSystem` and partly through stdio. So the board notices below all of them,
at the FAT layer: a file closed after writing, a rename, a delete, a new folder.
Temporary names (`.part`, `.tmp`, `.bak`) are left out. The result is a **card
journal**: a revision and a path. It lives in RAM and starts afresh on each boot.

**What is mirrored:** `/sdcard/crosspad` and `/sdcard/SONGS`, without firmware
packages, `Backup` folders, freeze renders and `screen.bmp`.

**Messages:**

| Message | Direction | What |
|---|---|---|
| list | computer asks | the mirrored tree in pages: path, size, modified; CRC32 for files up to 64 kB |
| changed | board tells | journal revision, path, size, written / removed / renamed |
| get | computer asks | path, offset, length |
| data | board answers | request id, offset, bytes in 7-bit groups; the last piece has the CRC32 |
| cancel | computer asks | request id |

- Read only: there is no message that writes.
- Paths outside the mirrored folders, or with `..`, are refused.
- The computer checks every length, path and offset it receives, as the rest of
  `src/twin/` does.
- A file goes to a temporary name and replaces the old one when its CRC matches.

**Order**, which is what makes it feel immediate:

1. The names (`changed`).
2. `kit.json`, `song.json`, `sequences.json` and `.pk` waveforms: a few kB each.
3. The WAVs of what is on the screen now.
4. The other WAVs, in the background.

A pad or clip whose WAV has not arrived shows its name and "loading", never an
empty pad. `.pk` files exist for song clips only, so a new one-shot has its
waveform once its WAV is here.

**Sharing the pipe.** Lockstep, state and MIDI notes always go before file data.
File data is sent in pieces that hold the pipe for no more than 2 ms. While the
board plays or records, background WAVs wait and card reads for step 2 and 3 are
made below the streamer's priority.

**The first time.** The official card is about 500 MB and a used one was 2.1 GB in
5643 files: more than an hour over MIDI. The
computer first looks for each file in a local copy of the official card, which a
person picks once in Settings. A file is taken from there when its size and CRC32
match; the board computes the CRC of large files on request, when idle. Folder
names are not used for matching: the official copy says `Author_-_Kit`, a card
says `Author - Kit`. What is not found is fetched when it is first shown.

**Where it is kept:** `<profile>/boards/<card id>/`. Two cards never mix.

**The screens follow.** A change in the mirror calls the same rescan the board
runs after a card is put back, limited to what changed. The board has part
of it: a kit exported on the board appears in its own list at once, one copied to
the card from outside only after a restart or a card reinsert. The rescan goes
into crosspad-core and both sides use it.

### 4. Input channel (`0D`, computer to board)

- Live pointer (down, move, up), encoder steps and press, power click and hold,
  pads with velocity and pressure. They enter the board's own LVGL indevs and
  PadManager.
- The view does not act on them itself. They come back as lockstep frames, which
  keeps one order of events. The picture is therefore a round trip behind the
  mouse; the pointer drawn is the computer's own, so it does not lag.
- A hand on the board wins: while the panel is touched, pointer input from the
  computer is dropped. Both encoders add up.
- Input lapses. Without a frame for 500 ms while something is held, the board
  releases it, so a pulled cable leaves no note or drag hanging.
- **What the computer may do:** everything a hand on the board may, deleting and
  saving included. The board asks its usual "are you sure" and the answer may come
  from the computer.
- **What it may not do:** answer the USB guard prompt, or type while a text prompt
  is open. The board refuses input while either is up, in one place, before the
  indevs. The view shows "answer on the CrossPad".
- Off by default over anything but USB. Settings on the board has a switch,
  "Control from computer", on by default.

### 5. The window

```
 ┌───────────────────────────────────────────┐
 │  ● LIVE  CrossPad v1.3.0   MIDI + Audio   │   strip outside the device
 │ ┌───────────────┐  ┌──┐┌──┐┌──┐┌──┐       │
 │ │               │  │▓▓││  ││  ││▓▓│       │   the pads in the board's
 │ │  the display  │  └──┘└──┘└──┘└──┘       │   colours, pressed ones down
 │ │               │  ...                    │
 │ └───────────────┘  (knob)                 │
 │  Syncing BOOMBAP 01   3 of 16             │   only while it syncs
 └───────────────────────────────────────────┘
```

- Two looks: **device** (the simulator's front with LEDs, pads, knob and power
  button) and **display only**, windowed or fullscreen, in native pixels as
  `--follow` has now. One key switches them.
- The strip has four states: `LIVE`, `CATCHING UP` (connected, the model is not
  complete yet, and what is missing by name), `NOT CONNECTED` (last picture,
  dimmed), `DIFFERENT VERSION` (section 6). The picture never looks live when it
  is not.
- One program, two modes. Started from the desktop entry it opens the live view
  when a CrossPad is connected and the simulator when none is. A button changes
  mode; the program restarts itself into it, as it does for a firmware slot.
- Started plainly from a terminal, by a test or by the MCP tools it stays the
  simulator. The desktop entry passes `--auto`; `--follow` works as today.
- The simulator keeps its own profile and card folder. Nothing in live mode
  touches them.

### 6. Apps

The replay needs the same app on both sides, and the same layout.

- The program contains every official app: those of CrossPad Studio, REPS, and
  ACID, GRAIN, Drift and FX Pad. The first three are not in crosspad-pc today.
  Apps that belong to another firmware kit stay out of the simulator's launcher.
- The kit's layout (top bar or not, a single app or a launcher) is fixed when the
  simulator is compiled. In a view it comes from the `device` section instead.
- **Versions.** One released program serves every firmware that has the state
  channel; there is no program per firmware. The desktop build uses another LVGL
  than the board, so comparing the widget trees by hash does not work there.
  Instead the two compare the versions of crosspad-core, crosspad-gui and the app
  in front. If one differs, the strip says `DIFFERENT VERSION` and names it, and
  the view goes on. The state sections and files are right either way; only a
  layout may differ. A release of the program and of the firmware use the same
  versions.
- **An app the program does not have** (a community app): the view shows its name
  and "not in this program". Pads, encoder and power button still work from the
  computer, the pointer does not.

| App | What it needs |
|---|---|
| Home, Settings, status bar | `leds`, `meters`, `device` |
| Sampler | `kit`, `work`, files; edits not yet saved come from the replay |
| Sequencer, Song, Arrange | `transport`, `song`, `work`, files (`.pk` first) |
| Recorder, Slicer | `work`, live input levels and the growing take (own feed), files |
| Mixer, Pad Mixer | `meters`, files for presets |
| Pitch Play, DAW Control, Instructions | `kit` for Pitch Play; checked, no work expected |
| REPS | has its own feed; checked against the new view |
| ACID, GRAIN, Drift, FX Pad | generators and random choices are not inputs: own feed with the pattern, parameters and playing step |

"Checked" and "done" mean the same for each: a walk through its screens on a real
board with both pictures compared.

**Looks.** Each app is also looked at in the large sizes (`--hires`, 1x to 4.5x):
text cut off, blurred icons, waveforms and meters at their full resolution. Faults
are fixed in crosspad-gui or the app, so the simulator and web twin gain too.

## Constraints

- The board's internal RAM is tight, and v1.2.0 lost Wi-Fi to 19 kB of it.
  Buffers go to PSRAM and are allocated only while a computer follows. The new
  code may cost at most 1 kB of internal RAM at rest.
- USB MIDI has one writer, the MIDI task. That stays.
- The web twin runs on the same `Lockstep.cpp`. The new parts sit beside it and
  do not break it; showing them in the web twin is a later step.
- Platform repos stay thin: the model, the journal's logic and the file protocol
  go to crosspad-core or crosspad-gui; platform-idf and crosspad-pc carry bytes.
- Everything can be tested without a board: a simulator can play the board
  (`CROSSPAD_TWIN_LISTEN`), and it gets the state, file and input channels too.
- Windows gives a MIDI port to one program; a view takes it from the simulator as
  it does now.

## Order of work

Each stage is useful alone and ends with a trial firmware.

| Stage | Contents | Done when |
|---|---|---|
| 0. Measure (done) | throwaway firmware: bytes/s over USB MIDI in both profiles, idle and while a full song plays; the FAT hook seen to catch every writer | figures written into this document; the file targets kept or changed |
| 1. State | channel `0C`, the passive view, the device look with LEDs, the strip | play, record and freeze on the board show the same on the computer; a kit change shows the right name, and its pads too when the kit is in the view's card folder (copied by hand in this stage); the view writes nothing to that folder |
| 2. Files | journal, channel `0E`, the mirror, drafts, local copy, rescan | a view started in the middle of an unsaved edit shows it; a kit and a recorded sample made on the board appear by themselves within the targets |
| 3. Control | channel `0D`, `--auto`, the mode button | a pattern is made, saved and played from the computer only; the guard prompt cannot be answered from there |
| 4. Studio apps | the table above, walked and fixed, at all sizes | every Studio app passes the comparison |
| 5. REPS and synths | ACID, GRAIN and Drift added to the program, feeds for these and FX Pad | each passes the comparison on its own firmware kit |

### What stage 0 found

Measured 2026-12-23 on a PCB 2.1 board, firmware of `main` at v1.2.2-rc1 plus a
throwaway sender, a Linux computer. File bytes a second, after the 7-bit packing;
no frame was lost or damaged in any run. The FIFO sizes were limits set in software
on a 4 kB FIFO.

| Sender | MIDI + CDC, stopped |
|---|---|
| as today: `sendSysEx()`, a byte at a time, 64-byte FIFO | 49 kB/s |
| whole frames through `tud_midi_stream_write()`, FIFO 1 kB or more | 165 kB/s, limited by the CPU |
| ready USB packets through `tud_midi_n_packet_write_n()`, FIFO 400 B | 184 kB/s |
| the same, FIFO 1 kB | **418 kB/s** |
| the same, FIFO 4 kB | 421 kB/s, but the MIDI echo rises from 1.3 to 5.8 ms |

A file read from the card, with the packet sender and 1 kB of FIFO:

| | Stopped | A song plays | MIDI echo while it plays, median / 95 % |
|---|---|---|---|
| MIDI + CDC | 418 kB/s | 339-358 kB/s | 1.6 / 2.4 ms |
| MIDI + Audio, sound both ways | 285 kB/s | **216 kB/s** | 2.6 / 4.3 ms |

- **The sound is untouched.** The board's own output was recorded over USB while a
  song streamed from the same card: every hit before and during the transfer is
  the same sample for sample, the spacing of the hits is the same with and without
  it, and the underrun counters stayed at 0.
- The sender costs about 13 % of one core while it sends.
- 500 kB therefore takes 1.2 s at best and 2.3 s at worst: the target stays, and
  no separate overview of a waveform is needed.
- **The FAT hook works.** `f_open`, `f_close`, `f_rename`, `f_unlink` and `f_mkdir`
  wrapped at link time saw all 7 files that a new song, a recording, a kit made in
  the Slicer, a saved loop and a settings export wrote, and all 11 deletions; a
  listing of the whole card before and after agreed. Not tried: a kit saved in the
  Sampler, the Mixer's state, REPS, `FS_PUT`, freezes.
- A listing of all 5643 files took 4 to 9 s over CDC.

What follows for the build:

- File data goes out as ready USB packets, never through `sendSysEx()`.
- The MIDI FIFO grows from 64 B to 1 kB. That is nearly all of the internal RAM
  allowed below, so everything else lives in PSRAM.
- The card is read with `read()` in 16 kB pieces. `fread()` on an unbuffered file
  gave 33 kB/s.
- At most 500 us of sending in one pass of the MIDI task.

## How it is checked

- `scripts/twin_check.py` compares pictures of simulator and view, headless. It
  gains steps for playing, freezing, a new kit and input from the view. It runs in
  CI.
- `ctest -R twin_fuzz` covers the three new channels, on an ASan build.
- On the board, a HIL scenario per stage. It drives the panel, reads both
  pictures and measures the figures above. Audio runs with and without a computer
  attached, and the underrun and late-note counters must match.
- Pictures are the same when no more than 0.5 % of pixels differ at 320x240, with
  the CPU and memory meters masked.

## Left to the builder

Byte layouts, buffer sizes, task priorities within the limits above, how the song
engine is made passive, where in the FAT layer the hook sits, the look of the
strip, names of settings.
