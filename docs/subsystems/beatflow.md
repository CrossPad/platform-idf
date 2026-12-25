# Beat Flow (firmware kit `beatflow`)

A single-app firmware for making a beat fast on one loop, from what the
studio's apps make. Four tracks play at once, which the studio's engines (one
kit and one Pitch instrument live, the rest frozen) do not do:

| Tab | Sound | From |
|---|---|---|
| BĘBNY | a kit | `/crosspad/drums`, `/crosspad/kits` |
| REC | a take (LINE, MIC, MIC + LINE, USB): on a pad while the pad is held, or to SLICER | the Recorder's engine (`ISampleTools`) |
| SLICER | up to sixteen slices | `/crosspad/slicer` kits with their cuts, takes, WAVs |
| 808 | an instrument named 808 or bass | `/crosspad/pitchplay` |
| PITCH | any other instrument, chords too | `/crosspad/pitchplay` |
| SEKW | eight sequences A-H and a chain | |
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
bar, no sample engine, no radio: the app has its own sampler, and the 4.6 MB arena stays
free for the sounds. OTA writes the slot that is **not** running: flash Beat Flow
from the full firmware, and go back (power click with nothing to stop, TAK)
before flashing it again, or the next OTA replaces the full firmware. TAK
switches even to a slot marked rolled back (an OTA's trial can leave the
other slot so), and FW_SWITCH over CDC does not -- from Beat Flow the way back
over USB is an OTA of the full image, which lands in the other slot.

## The screen

Five zones that touch each other: the top bar (PLAY, BPM, the sequence, MENU),
the head (what the tab plays with: tap the name to change it; the value at the
right), the content, four keys, seven tabs. A touch acts on
`LV_EVENT_PRESSED`, wherever in the cell it lands; a value is slid sideways.
`paint()` hashes what each zone shows and invalidates it only when that has
changed: a screen redrawn every tick keeps LVGL from reading the touch.

The encoder walks over everything (`objects()`: the bar, the head, the content,
the keys, the tabs, round the end); a click does what a touch does, or opens a
value to turn and closes it. A tab opens on its first key, REC where there is
one. A hold is PLAY / STOP everywhere; the power button is one step back.

## REC to a pad, and cuts by hand

In REC a held pad records onto itself; let go, the take is trimmed of the
silence round it, brought up to full level (`trimTake`) and stands on the pad
in place of the kit's sound. Under 200 ms it is a tap: the pad only plays and
the take is deleted. NAGRAJ records until pressed again and goes to SLICER.
PUSTY KIT, the last in the kit list, is sixteen empty pads to record on.
A file from the card goes on a pad from MIX / PADY: choose the pad, tap its name.

TNIJ RĘKĄ in SLICER plays the sample whole; each pad hit cuts where it is
heard, GOTOWE or the end of the sample keeps the cuts (the power button does
not). CIĘCIE at the top right moves the chosen slice's start.

## CLEAR

The four pads' tabs end with two keys. CLEAR PAD takes the chosen pad's notes
(a slice's, a note's) out of the sequence. CLEAR ALL opens a list: the track's
notes, all of the sequence's, the pad's sound (BĘBNY; an emptied pad is saved
as such), the whole beat -- which is saved first, as with NOWY BEAT.

## Memory: heads and rings

Every sound keeps its first frames in PSRAM and the rest on the card, as in
[the sampler engine](sampler-engine.md) and with its parts (core `BlockPool`,
`StreamWindow`, `HeadPlan`): a hit plays its head at once, and `audio_bg`, the
engine's own streaming task, fills the voice's ring -- six 16 kB blocks -- ahead
of it. Ten rings (960 kB) are taken at the start. A head is 128 kB, halved
until the kit fits its share: drums 1300 kB, SLICER 1300 kB, each instrument
500 kB. A short sound is held whole and needs no ring; so is SLICER's sample when
all of it fits, else every cut has a head of its own (a moved cut reads one).
A looped zone is held to its loop's end and the release after it.

The picture of the sample and AUTO's cuts come from its level (`Peaks`), read
through once, piece by piece, while the sample can already be played.
A block the card was late for is silence in time, counted (`starved()`).

## MIX

- ŚCIEŻKI: level, mute, solo a track; ZAMROŹ freezes the chosen one.
- PADY: each pad's level (to 150 %), pan and tuning (+-12); the value at the top
  right says which. Loading a kit resets them.
- MASTER: DOCISK (parallel compression), BRUD (saturation), DÓŁ and GÓRA
  (shelves), SZEROKOŚĆ, GŁOŚNO, then a limiter at -0.3 dBFS. Saved with the beat
  and in the export. A new beat starts at DOCISK 35, BRUD 15; the value at the
  top right turns it all off.
- EFEKTY: sixteen on the pads for as long as they are held, on the beat's clock:
  filters, telephone, crush / stutters / tape stop, reverse, gates / echo, dub,
  pump, silence. A finger holds one too, the encoder's click latches it; MOC is
  how much. They are played, not recorded.

## MENU

Saving, a new beat, the beats, the export, the sequence's name, the metronome
while recording, the outputs and the brightness, the USB profile (MIDI + AUDIO, which
the USB input of REC needs, or SERIAL + MIDI, which OTA and the host
tools need; persisted, the board re-enumerates) and the way back to the full
firmware.

## How it is built

| Part | File | Thread |
|---|---|---|
| Sequencer: 96 PPQN, overdub, undo a pass, quantize, swing, queue at the loop's end, chain, freeze | `BeatEngine` | audio node (the only writer of the beat) |
| 24 voices: pads, slices, two pitched instruments (zones, loops, release); 12 of them past their heads | `RamSampler` | audio node |
| Their rings filled from the card | `RamSampler::serviceStreams()` | `audio_bg` (`audio_bg_set_pass()`) |
| A WAV's header, its frames, a copy of a part of it | `CardSound` | worker, `audio_bg` |
| Master chain, limiter, the effects held (2 x 256 kB of PSRAM for the live one) | `MasterBus` | audio node / export |
| Engine + sampler + master + metronome + frozen audio | `BeatPlayer` | audio node / export |
| Chop 16 / 8 / AUTO (attacks), cuts by hand, a pad's take trimmed, waveform | `Chop` | worker |
| `beat.json` + `seq.bin` + `sample.wav` + `pad_NN.wav` | `BeatFile` | worker |
| Export of the chain to WAV, freeze of a track, off the clock | `Export` | worker |
| Lists, heads into PSRAM, save/open, REC take | `BeatFlowWorker` | `bf_work`, 16 kB PSRAM stack |
| Screen, pads, encoder, LEDs | `BeatFlowApp` | LVGL timer, 33 ms |

Pads reach the engine from the pads' task through a ring (a mutex between the
STM task and HIL verbs); commands come only from the LVGL thread. Readers use
a sequence count, so the screen never locks the render. A set of sounds goes
to the sampler by `publish()`; the worker frees the old one only after the
render `acked()` the new one. A freeze is handed to the engine by the screen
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
- Beats: `BEATS/<NAME>/`; `BEATS/.last` is opened at boot. EKSPORT writes
  `BEATS/<NAME>/export_NN.wav`.

## Limits

- SLICER's sample and a take three minutes; an instrument's first 16 zones; ten voices past their heads at once,
  the next one plays only its head.
- 512 events a track a sequence; 32 undo steps over 4096 events.
- A head that would leave less than 512 kB of PSRAM is halved, then left out (LVGL lives there); a freeze leaves 1.5 MB.
- The app on a host, screens to PNGs: `cmake -S components/crosspad-beatflow/tests/ui -B /tmp/bfui && cmake --build /tmp/bfui && /tmp/bfui/beatflow_ui <folder>`.
- Host tests: `cmake -S components/crosspad-beatflow/tests -B /tmp/bf && cmake --build /tmp/bf && /tmp/bf/beatflow_tests`.
