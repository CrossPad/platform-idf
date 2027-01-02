# Beat Flow (firmware kit `beatflow`)

A single-app firmware for making a beat fast on one loop, from what the
studio's apps make. Four tracks play at once, which the studio's engines (one
kit and one Pitch instrument live, the rest frozen) do not do:

| Tab | Sound | From |
|---|---|---|
| DRUMS | a kit | `/crosspad/drums`, `/crosspad/kits` |
| REC | a take (LINE, MIC, MIC + LINE, USB): on a pad while the pad is held, or to SLICER or PITCH | the Recorder's engine (`ISampleTools`) |
| SLICER | up to sixteen slices | `/crosspad/slicer` kits with their cuts, takes, WAVs |
| 808 | an instrument named 808 or bass | `/crosspad/pitchplay` |
| PITCH | any other instrument, chords too | `/crosspad/pitchplay` |
| SEQ | eight sequences A-H and a song (the chain) | |
| MIX | the tracks, the pads, the master, the effects | |

808 and PITCH share one scale and key (each its own octave). The beat saves
itself 2 s after the last change with the transport stopped -- never while it
plays -- and before a new beat, another beat or leaving; an empty beat is not
kept. A file is swapped in with the old one kept as `.bak`, which opens when a
save was cut short. Code: `components/crosspad-beatflow`.

## Build and run

```bash
idf.py -B build_v2_beatflow -DSDKCONFIG=sdkconfig.v2 -DCROSSPAD_FW_KIT=beatflow build
python3 tools/ota_flash.py --board v2 build_v2_beatflow/CrossPad.bin
```

The profile (`config/profiles/beatflow.json`) is `standalone: BeatFlow`, no top
bar, no kit engine of the platform's, no song engine (`"song_engine": false`: Arrange is not here),
no radio and no Bluetooth in the image (`CONFIG_BT_ENABLED` off): the image runs from PSRAM, so
what is left out of it is memory for sounds (0.9.5: 2.49 MB, 3.08 before). The app makes Studio's engines
itself, four at once, and draws Studio's transport bar itself. OTA writes the slot that is **not** running: flash Beat Flow
from the full firmware, and go back (power click with nothing to stop, YES)
before flashing it again, or the next OTA replaces the full firmware. YES
switches even to a slot marked rolled back (an OTA's trial can leave the
other slot so), and FW_SWITCH over CDC does not -- from Beat Flow the way back
over USB is an OTA of the full image, which lands in the other slot.

## The screen

CrossPad Studio's design: its transport bar with the keys in the same places --
BPM, the position (tap: SEQ), MENU, REC (the tab's track; a take on REC's tab;
the last track on SEQ and MIX), UNDO where Studio has DUB, PLAY, the metronome
(tap: on / off, held for 500 ms: its page), then CPU / voices / battery (the quick settings). The bar is red while something records.
Under it the head (what the tab plays with: tap the name to change it; the value
at the right), the content, the keys, seven tabs, in the kit browser's colours;
MIX has the mixer's channel strips, whose faders slide up and down, other values
sideways. The tiles have air between them; the touch zones have none. A touch
acts on `LV_EVENT_PRESSED`. `paint()` hashes what each tile shows and
invalidates only the tiles that changed, and while it plays only the two columns
the playhead leaves and enters: a screen redrawn every tick keeps LVGL
from reading the touch.

The encoder walks over everything (`objects()`: the bar, the head, the content,
the keys, the tabs, round the end); a click does what a touch does, or opens a
value to turn and closes it. A tab opens on its first key, REC where there is
one. A hold is PLAY / STOP everywhere; the power button is one step back.

## REC to a pad, and cuts by hand

In REC a held pad records onto itself; let go, the take stands on the pad in
place of the kit's sound, from its attack (`trimTake()`, `snapStart()`). Cut at
the front are the knock of the pad pressed for it, clicks as it settles and the
room before the sound; at the end the knock of the pad let go and the room
after. The level is set by the sound, not by the knocks. A MIC take is under
the pad as it was recorded at once; its clean copy is made behind it, gives way
to any other job of the worker and starts over after it, and takes the raw
one's place from the next hit, the pad's edits kept (`doCleanPad()`). Under 200 ms it is a tap: the pad only plays and
the take is deleted. REC records until pressed again and goes where TO SLICER
or TO PITCH, lit, says.

REC SOUND on PITCH opens REC with TO PITCH lit. The take loses the silence round it, to
`<take>_PITCH.wav` beside it (`noteTake()`; a MIC take is cleaned first), and is PITCH's instrument as a
WAV from the browser is: one zone, its note heard out of it, in the beat's scale and key. PITCH comes up, the pads play it.

EMPTY KIT, the last in the kit list, is sixteen empty pads to record on.
GAIN is the preamp of the input chosen (`IInputGain`, the same value Studio's
Mixer has; the first +24 dB of it analog); USB has none.

A take from MIC is cleaned, for SLICER and PITCH before it is used, on a pad behind it (`MicClean`, off the clock on the
worker), CLEAN turns that off until the next start: the two mics averaged when they
hear one sound (the same in both, their own noise up to 3 dB down), a 24 dB/oct
high-pass at 60 Hz, the room's steady noise taken down by up to 17 dB with a gain
per band (1024 points, half over each other), the peak brought to -1 dBFS. The
noise is learned from the quietest twentieth of the take, when that lies 20 dB
under its loud part (or, for one short hit, under its peak and below -36 dBFS); a take without
such a moment is cleaned of the noise an earlier one since the start had (`MicRoom`, scaled
with GAIN), and with none known only the rest is done. A whistle
above 1 kHz (a USB cable brings one near 3.8 kHz, wandering by 100 Hz) that lies 9 dB
over what is around it goes by up to 40 dB. The take
itself stays as it was recorded, the clean one is `<take>_CLEAN.wav` beside it. A take
that hit full scale says `TOO LOUD, turn GAIN down`.
A file from the card goes on a pad from LOAD on DRUMS, or from the name in MIX / PADS.

HAND CUT in SLICER plays the sample whole; each pad hit cuts where it is
heard, DONE or the end of the sample keeps the cuts (the power button does
not). CUT at the top right moves the chosen slice's start.

## A sequence's own sound

FX, EDIT, the pads' mix (level, pan, tuning) and the EQ belong to the sequence (`SeqSound`,
`BeatMeta::sound`); the title of EDIT, FX and EQ begins with its letter. The kit, the pads' own
sounds, the sample and its cuts, the instruments, key and scale, the four track levels, the MASTER
and the tempo are the beat's. NEW and COPY take the sound of the sequence they copy along.

- In the render each sequence has its pads (`StudioSampler::Look`, PSRAM), and a hit is played with those
  of the sequence it is of: a chain changes sound on the frame, what rings goes on as it was. The EQ
  follows the current sequence, SPACE is sent by each slice as its sequence has it.
- A page of EDIT or FX stays on the sequence it was opened on while a chain runs; the pads then play that
  one's sound (`BeatPlayer::setAudition()`).
- What two sequences have alike is there once: the heads, the renders, the files. SLICER has 64 heads: when
  the sequences want more, or the memory is short, a slice plays as sequence A has it and it is said
  (`memory full: slices of C not all as set`).
- In `beat.json` the keys at the top (`eq`, `pads`, `pad_edit`, `slice_edit`, `tone`, `sample_pitch`) are the first
  sequence's, `sounds` has the others: `{"seq": 2, ...}`, or `{"seq": 3, "as": 2}`. A beat without
  `sounds` has the one set in every sequence.

## The effects in a sequence

REC on MIX / EFFECTS records what is held there -- pads, a finger, the encoder's latch -- into the
sequence (`Seq::fx`, at most 128), an overdub as on a track: start and end on the grid of Q, each with the
AMOUNT it had. It plays from the next pass on; by hand is over it, and then the AMOUNT is the one on
screen. A dot marks the effects the sequence has. UNDO takes the last pass back, and brings back what CLEAR took.

- The engine sees what is held once a block (`BeatEngine::holdFx()`, before `process()`) and says what the
  sequence holds after it (`sequencedFx()`): nothing is triggered, so a jump or a STOP leaves none hanging.
  One held over the loop's end is two events, and one there already is not recorded again.
- `BeatEngine` has it as track 4 (`kFxLane`) for REC, UNDO and CLEAR only; `kTracks` stays four.
- `seq.bin` has five lists a sequence, the effects last. 0.12 passes over the fifth: it opens such a beat
  without the effects, and a save there drops them.
- An export has them, with 256 kB for those that look back and as much for the echoes when they are used
  (no room: it says so). A freeze leaves them out, as they are on the whole beat.

## EDIT: a pad's sound, a slice's

EDIT on DRUMS and SLICER is the Sampler's pad editor. The pad last hit is the one edited; its name
opens the browser, ▶ in the head plays it.

- Over the picture: VOL, PAN, PITCH (the beat's `pads` levels), HP and LP (`kFxCutoffs`, OFF at
  the ends), CHOKE 0-7.
- START and END: the encoder in coarse steps (1/200 of the file), a second click by 1 ms, a third
  ends. A finger on the picture slides the nearer line; a tap plays the pad.
- REV, FULL (the whole file again), NORM (up to -0.3 dB, at most `kNormalizeMaxGain`), DEL (twice).

Nothing on the card is changed. `SeqSound::edit` holds only what was changed over the pad as it
comes, `pad_edit` in `beat.json`. The worker rebuilds the pad 150 ms after the last turn
(`Worker::editPad()`, `composePad()`): trim, level and choke are played, filters and reverse are
rendered to `/BEATS/.edit/fxN.wav`, removed once nothing plays them and at the next start.
Another sound on the pad ends its edit (`View::padRev`); an edit made over the sound before is
dropped. The Sampler's 1-SHOT/HOLD/LOOP is left out: a beat's pads play once.

A slice (`SeqSound::slice`, `slice_edit` in `beat.json`) is edited the same way, its frames counted
from its cut, so it moves with CUT. Its VOL, PAN and PITCH are kept in the edit, as MIX / PADS has only
the drums. CHOKE 1 is how slices come (one at a time), 0 lets one ring on. The last key is RESET:
the slice as it was cut. New cuts or another sample end the edits (`View::cutsRev`).

## Quick settings

The device's drawer comes down over the app from the screen's top edge, pulled down or opened with the battery
(`Obj::Battery`; with the drawer turned off in Settings that opens MENU): Beat Flow covers the launcher's status bar, so it
gives the drawer an edge of its own to hang from (`statusbar_set_drawer_anchor()`), and gives it back when it closes.

## PITCH and VOL in SLICER

PITCH stands beside CUT in SLICER's head: the whole sample, -12 to +12 semitones (`SeqSound::samplePitch`,
`sample_pitch` in `beat.json`), a sequence its own. It is played, not rendered
(`StudioSampler::setSamplePitch()`): each slice's hit is transposed by it on top of the slice's own PITCH, so it
costs no memory, is heard from the next hit on and makes a slice shorter as it goes up. PITCH in FX keeps the
length. Turned while the beat stands, the chosen slice is heard. It is in the export and in a freeze; turning it
thaws a frozen SLICER track. New cuts keep it, another sample starts at 0. HAND CUT plays the sample as recorded.
VOL beside it is the track's level, the fader of MIX (`BeatMeta::level`), so the beat's and not a sequence's.

## FX in SLICER

The sample, or single slices of it, given another sound, rendered off the clock (`SampleTone`), so it costs nothing
while the beat plays. Its length stays, so the cuts, the slices' edits and the notes do too.

| Knob | Range | What it does |
|---|---|---|
| DRIVE | 0-100 | saturation, level kept |
| PUNCH | -100-100 | the attacks forward, or softened |
| CRUSH | 0-100 | fewer bits, 14 down to 3 |
| LO-FI | 0-100 | a slower converter, 26 kHz down to 3.4 kHz |
| LOW, HIGH | +-12 dB | the track equalizer's shelves |
| SPACE | 0-100 | a reverb, from a room of 0.7 s to a hall of 4 s; live, see below |
| PITCH | +-12 | semitones, the tempo kept (core `TimeStretch`) |
| CHORUS | 0-100 | two more voices 11 and 19 ms behind, 0.9 Hz |
| FLANGER | 0-100 | a copy 0.4-5 ms behind, fed back, 0.35 Hz |
| PHASER | 0-100 | six all-passes swept 250 Hz-3.5 kHz, 0.6 Hz |
| TREMOLO | 0-100 | the level up and down, 4.5 Hz |

SPACE is not in the sample: rendered into it, it would end where the slice does. `Space` (a feedback
network of eight lines, 78 kB of PSRAM) runs on SLICER's track after its equalizer, so a slice rings on
after its end; a turn of it is heard at once and renders nothing (`Tone::rendered()`), an export has it
and 4 s of tail, a frozen SLICER track has it rendered in (`BeatPlayer::sends()`). A beat of before 0.9.7, which had SPACE in its
`sample_fx.wav`, has that made again as it opens. The four that move are stereo, of a mono sample too
(`toneChannels()`), and stand where the sample's time says, so a slice tried alone moves as in the whole.

ON SLICE / ON ALL, beside APPLY, says whose the knobs are. ON SLICE: a pad brings up the next slice's
own, the ones turned before it are put aside (the title lists them) and APPLY takes them all, CANCEL
none. Each is rendered alone, from the original, to a file in `/BEATS/.edit` (`Worker::sliceSource()`),
and its EDIT goes on top. A slice whose knobs equal the sample's has none of its own; one RESET while
the sample has FX is the original. ON ALL gives every slice the same and ends their own. In `beat.json`
they are `tone` in `slice_edit`, no files: opening the beat makes them again. New cuts drop them, as they
do EDITs; a moved cut renders its two slices again. SPACE is sent into by each slice as its own knob
stands, from its first frame, so its tail rings under the next ones without them in it; the room is one,
as large as the highest of the knobs.

A knob at rest for 120 ms renders the chosen slice alone, its first 2 s at most, and plays it (with
the beat running it sounds in its turn); a pad chooses another slice. The next turn, APPLY or CANCEL
drops a slice still being rendered. Nothing of this touches the card but the first read: the slice's
sound stays in PSRAM from one turn to the next (`holdNear()`), read as the page opens, and the render
is a WAV in memory the sampler streams by its name (`addMemoryFile()`, `ram:N`). As the memory fills
the source is read from the card each time, then the piece gets shorter. PRESET goes round OFF, TAPE, 12 BIT, RADIO, DUB,
SLOWED, HARD, DUST, WIDE, JET, SWIRL, PULSE, HALL. HEAR NEW / ORIGINAL holds one against the other. APPLY ON ALL renders the whole sample
to a file in `/BEATS/.edit`, saved with the beat as `sample_fx_<hash of the knobs>.wav`, one for each setting its sequences have
(`sample_fx.wav` before 0.9.9), beside the untouched `sample.wav`
and `tone` in `beat.json`; the next FX is always made from the original, never on top of the last.
RESET and APPLY bring the original back; CANCEL, the power button or another tab leave things as they were.
A beat whose `sample_fx_*.wav` is missing renders it again. Peaks over 0.8 bend and never reach full
scale. A render goes through the knobs 512 frames at a time, out of internal RAM
while 40 kB of it stay free, and reads and writes the card 64 kB at a time: a sample of minutes takes
no more memory than a short one. PITCH is one pass, read faster or slower as it is stretched, with no
second file. `SampleTone.cpp` is `-O2`.

## The sample browser

LOAD on DRUMS, the name in MIX / PADS, and BROWSE THE CARD at the top of SLICER's,
808's and PITCH's lists open the same browser. It starts with the places that exist on the card: SAMPLES,
Recordings, Drum kits, Kits, Slicer kits, Pitch Play instruments, the whole card. Folders
come first, then the WAVs, at most 600 rows a folder. A row the highlight rests on
for 250 ms is heard, also while the beat plays, not while it records. On DRUMS and in
MIX the title names the pad it loads to and a pad hit chooses another; the browser stays
open after LOAD, so one pad after another can be filled. In SLICER, LOAD puts the file
in as the sample to cut. On 808 and PITCH it makes the WAV an instrument of one zone
(`wavBank()`: mono, at most 768 kB, 8.9 s, brought to -1 dBFS, its note heard out of it, C4 when
it has none); it joins the track's list until the next start, and a beat keeps the file's path.
BACK or the power button goes a folder up; the place is
remembered until the next start. The worker reads the folders (`browse()`).

## Metronome and count-in

The metronome key held, or METRONOME in MENU, opens the page: on / off, count-in (OFF, 1 or 2
bars; 1 at first), clicks in REC only or in REC and PLAY, every 1/4, 1/8 or 1/16, the
sound (BEEP, WOOD, TICK) and its volume. Kept on the board (NVS `beatflow` / `metro`),
not with the beat. The count-in runs when REC starts from a stop: the beats left stand
in the middle of the screen, and REC or STOP during it calls the recording off. A hit
in the last sixteenth before the one is recorded on the one. Engine:
`BeatEngine::countIn()`; the clicks are not in the export.

## STEPS

The key beside REC on DRUMS, SLICER, 808 and PITCH (UNDO is on the bar). A tap
turns the pads into steps and back; held for half a second it opens the encoder's.

**The pads as steps** (`gridding()`). The tab's screen and keys stay (SLICER
shows four slices as rows); the pads are the sixteen steps of one bar of the
chosen sound, step 1 on pad 1. The other rows stand back, a white frame is round
the bar the pads are, the head has the sound and BAR. The LEDs show its steps in
its colour, dimmer when softer, the quarters faintly, the playhead over them.

- A pad sets its step as it goes down; one that was there goes when the pad is
  let go. A new step has the velocity of the encoder's VEL, not the pad's.
- The encoder: the sound, heard while nothing plays; its click, or BAR: the next
  bar. A touch on a row chooses its sound, on the steps also the bar.
- Steps held and the encoder turned: their velocity, 5 a detent.
- 808 and PITCH: a step held (250 ms) and a later pad hit: the note lasts to
  there. A pad inside a long note ends it there. LEN in the head is the next one's.
- STEPS, the power button, REC, LOAD, EDIT or another tab ends it. Note repeat
  waits until the pads play.

**The encoder's steps.** The
grid shows one bar, sixteen steps, the cells as high as their velocity; the pad
played last is the row. The encoder's turn walks the steps, past the row's end
into the next pad's; its click puts a hit on the step or takes it out, also while
it plays. The head has VEL and, for notes, LEN in steps, of the step under the
cursor or of the next one set: slide a finger, or touch it and turn (a click
gives the turning back to the steps). A touch on the grid moves the cursor
there, a second one sets the step. STEPS, the power button or another tab ends it. A
step is every hit of the pad inside its sixteenth, so one played off the grid
keeps its place. Each change of a step in or out is one UNDO (`setStep()`).

## Note repeat

REP in the head of the same tabs, lit while it is on. A touch turns it on and
off at once; held down while pads are played, it lasts as long as the finger. The
encoder's click turns it on with the rate in hand (turn, click to keep), one more
click turns it off. Pads on the other tabs, and on 808 and PITCH in STEPS, where LEN
has its place, play once. A slide or the encoder chooses 1/4, 1/8, 1/8T, 1/16, 1/16T, 1/32, 1/32T. A held pad then plays
on every line of that grid while the beat plays, with its swing (pressed up to a quarter
of the way past a line, that line too), and is recorded there, notes for three
quarters of the way to the next. Where the sequence already has the hit, only the
sequence plays it, so a pad held over the loop's end records once. While stopped
it starts with the finger. The engine does it (`BeatEngine::fireRepeats()`), to
the sample; the screen only says how often. It is not saved with the beat.

## SEQ

The tiles lie as the pads do: A-D (pads 1-4) at the bottom, E-H above.
A pad 1-8 or a tile chooses the sequence (while it plays, at the loop's end; a song
that is on goes off for it). A tile shows where its four tracks play, its length in
sixteen columns (`SeqInfo::pic`; a muted track grey), the playhead, and `IN 2` on the one
that comes next: in how many bars. This tab has no line with the beat's name.
NEW copies the current one to the first free place, COPY to the pad pressed next, both with its sound.
DOUBLE makes the current one twice as long with its notes in both halves: one
bar recorded, then 2, 4 and 8. It works while it plays (the loop runs on
into the new half) and is one UNDO step. The key says what it will make
(`1 > 2`), `MAX 8` at the longest; a track with more than 256 notes refuses.
Pad 14 changes the length alone, 1 / 2 / 4 / 8: the notes
past a shorter end stay until the sequence is doubled.

DELETE waits for a tile or pad 1-8 as COPY does, and takes the sequence and its blocks
out; the last one stays. One that plays gives way at once to what comes next: the song's
next block, else the one queued, else the first there is. Its notes stay in their place,
only no longer `used`, until NEW or COPY takes it, so UNDO costs no memory; a save and an
export get the beat without them (`readBeat()`). A beat without A starts on the first it has.

The song (the chain: up to 32 blocks, a sequence and 1-16 repeats each) is on top, each
block as wide as it lasts beside the others, eight on screen. SONG + adds the current
sequence, SONG ON plays it, pad 15 clears it, pad 16 is ON / OFF. A block touched or
clicked has the keys: TIMES (1 > 2 > 4 > 8), MOVE, REMOVE, DONE. Two blocks of one
sequence that come to stand side by side when one between them goes become one.

UNDO takes back each change of the song, DELETE and NEW too (`BeatEngine::Of`): the
chain as it was lies in the pool of events, 9 places a step.

## CLEAR

On the four pads' tabs CLEAR ALL is the first key from the left, CLEAR PAD the last. CLEAR PAD takes the chosen pad's notes
(a slice's, a note's) out of the sequence. CLEAR ALL opens a list: the track's
notes, all of the sequence's, the pad's sound (DRUMS; an emptied pad is saved
as such), the whole beat -- which is saved first, as with NEW BEAT.

## The sound: Studio's engines

`StudioSampler` runs crosspad-core's own classes, a set for each track, so a
pad sounds as it does in the Sampler and Pitch Play:

| Track | Engine | Voices |
|---|---|---|
| DRUMS | `SamplerEngine` | 12, as a drum kit in Studio |
| SLICER | `SamplerEngine`, choke group 1 | 4 |
| 808, PITCH | `PitchedInstrument` over a `SampleBank` each | 4 each |

A pad is built as the firmware's native engine builds it (`StudioKit`: layers,
envelope, filter, choke, pan at -3 dB). Differences: a kit's Loop and Hold pads
play once here (the sequencer has the loop), and a hit is placed on its sample:
the block is rendered in pieces, split at the hits. The render's overload flag
(85 % of a block) reaches the engines as in Studio, through
`audio_rt_set_overload_hook()`, and stops them adding voices.

Memory: every sound keeps its head in PSRAM (64 kB, less when the kit would not
fit its share: drums 1 MB, SLICER 1 MB) and the rest streams from the card
through core's `BlockPool`, filled by `audio_bg`. Six voices' rings are held and
the pool grows to 24 as voices need them. An instrument is held whole, its zones
cut to a share of 768 kB. Kits are planned and instruments loaded so that 512 kB stay
free; one more sound on a pad or in SLICER may take it down to 256 kB, its head shorter
as it fills (`padHead()`), an instrument at most 256 kB of that (its zones shortened, and
said so); one that cannot be loaded leaves the one before playing; and the work on a mic take to 128 kB, given back at once. HAND CUT plays the whole sample as a voice of its own;
its place is counted from the frames rendered.

The lists (kits, instruments, samples, folders) have one copy, which the worker and the screen
share (`SharedList`); a beat opened (over 100 kB) is given back as soon as the engine has read it
(`Status::loads`, `Worker::beatTaken()`), and a new one is made in the engine's own. MENU shows
what is free.

The picture of the sample and AUTO's cuts come from its level (`Peaks`), read
through once, piece by piece, while the sample can already be played.
A block the card was late for is silence in time, counted (`starved()`).

## MIX

- TRACKS: level, mute, solo a track; FREEZE freezes the chosen one.
- EQ: LOW (a shelf at 120 Hz), MID (a bell at 1 kHz), HIGH (a shelf at 6 kHz),
  +-12 dB on every track; FLAT at the top right zeroes the chosen track. Before
  the master, saved with the beat, in the export; a freeze is taken before it, so it
  still turns on a frozen track. A band at 0 is not run (`TrackEq`).
- PADS: each pad's level (to 150 %), pan and tuning (+-12); the value at the top
  right says which. Loading a kit resets them.
- MASTER: PRESS (parallel compression), DIRT (saturation), LOW and HIGH
  (shelves), WIDTH, LOUD, then a limiter at -0.3 dBFS. Saved with the beat
  and in the export. A new beat starts at PRESS 35, DIRT 15; the value at the
  top right turns it all off.
- EFFECTS: sixteen on the pads for as long as they are held, on the beat's clock:
  filters, telephone, crush / stutters / tape stop, reverse, gates / echo, dub,
  pump, silence. A finger holds one too, the encoder's click latches it; AMOUNT is
  how much. They are played, not recorded.

## MENU

Saving, a new beat, the beats, the export, the sequence's name, the metronome's
page, the outputs and the brightness, the USB profile (MIDI + AUDIO, which
the USB input of REC needs, or SERIAL + MIDI, which OTA and the host
tools need; persisted, the board re-enumerates) and the way back to the full
firmware.

**RENAME**, the first row of the list of beats, opens the keyboard (`ui_text_prompt()`).
A beat on the card is saved, its folder renamed with all that is in it, and it is opened again
from there (`Worker::doRename()`): what plays is read by its path. So it stops the transport and
UNDO starts anew; the sequence on screen stays. The folder is the name in capitals, `A-Z 0-9 _ -`,
24 characters; a name whose folder is there already is refused.

The list of beats says each beat's tempo (read from the first lines of its `beat.json` by the scan,
kept up by every save). **NAME** under it renames the beat chosen without opening it; one whose
sounds are in use (a new beat keeps the pads of the one before) is refused until it is opened.

## How it is built

| Part | File | Thread |
|---|---|---|
| Sequencer: 96 PPQN, overdub, undo a pass, quantize, swing, queue at the loop's end, chain, freeze | `BeatEngine` | audio node (the only writer of the beat) |
| Studio's engines: drums, slices, two instruments | `StudioSampler` | audio node |
| Pads built as the firmware builds them, heads planned | `StudioKit` | worker |
| The rings filled from the card | `StudioSampler::serviceStreams()` | `audio_bg` (`audio_bg_set_pass()`) |
| A WAV's header, its frames, a copy of a part of it | `CardSound` | worker, `audio_bg` |
| Master chain, limiter, the effects held (2 x 256 kB of PSRAM for the live one) | `MasterBus` | audio node / export |
| Engine + sampler + master + metronome + frozen audio | `BeatPlayer` | audio node / export |
| A mic take cleaned | `MicClean` | worker |
| SLICER's FX | `SampleTone` | worker |
| Chop 16 / 8 / AUTO (attacks), cuts by hand, a pad's take trimmed, waveform | `Chop` | worker |
| `beat.json` + `seq.bin` + `sample.wav` + `sample_fx_*.wav` + `pad_NN.wav` | `BeatFile` | worker |
| Export of the chain to WAV, freeze of a track, off the clock | `Export` | worker |
| Lists, heads into PSRAM, save/open, REC take | `BeatFlowWorker` | `bf_work`, 16 kB PSRAM stack |
| Screen, pads, encoder, LEDs | `BeatFlowApp` | LVGL timer, 33 ms |

Pads reach the engine from the pads' task through a ring (a mutex between the
STM task and HIL verbs); commands come only from the LVGL thread. Readers use
a sequence count, so the screen never locks the render. A pad goes to
its engine by `setPad()`, an instrument by `setBank()`; the worker frees an old
sound only once `sweep()` finds no voice left on it, so a kit changes under a
playing loop. A freeze is handed to the engine by the screen
and returned to the worker once `Status::frozen` no longer names it; any edit
of the frozen track (a hit recorded, undo, clear, copy onto it, a new length)
thaws it, and a tempo change silences the freeze until it matches again.

A beat (`BeatData`) is over 100 kB: it is built where it lies (`new (p) BeatData()`),
never assigned from a temporary, which would stand on the task's stack. The build
refuses a frame over 6.4 kB. `BEATS/.last` is removed while the beat it names is
opened at boot, so a beat the board goes down on is not opened again by itself.

## On the card

- Kits and instruments: the table at the top. No 808 on the card: a built-in sine. A loop's
  `loop_xfade` is written into the sample when it loads.
- Samples: WAVs in `crosspad/recordings`, `BEATS/SAMPLES`, `SAMPLES`,
  `crosspad/samples` (one level of folders). REC records through
  `ISampleTools` (USB, what the computer plays into the board, only in the
  MIDI+UAC2 USB profile) and loads the take.
- Beats: `BEATS/<NAME>/`; `BEATS/.last` is opened at boot. EXPORT writes
  `BEATS/<NAME>/export_NN.wav`. After the music 1 s of tail, 4 s with SPACE or ECHO, 8 s with DUB; its last quarter fades out.

## Limits

- SLICER's sample and a take three minutes; an instrument's first 16 zones; voices as in
  the table above, the oldest gives way.
- A sequence is 1, 2, 4 or 8 bars; 512 events a track a sequence; 32 undo steps over 4096 events.
- A head that would leave less than 512 kB of PSRAM is cut down, then left out (LVGL lives there); a freeze leaves 1.5 MB.
- The app on a host, screens to PNGs: `cmake -S components/crosspad-beatflow/tests/ui -B /tmp/bfui && cmake --build /tmp/bfui && /tmp/bfui/beatflow_ui <folder>`.
- Host tests: `cmake -S components/crosspad-beatflow/tests -B /tmp/bf && cmake --build /tmp/bf && /tmp/bf/beatflow_tests`.
