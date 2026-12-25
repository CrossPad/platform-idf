# Beat Flow (firmware kit `beatflow`)

A single-app firmware for making a beat fast on one loop, from what the
studio's apps make. Four tracks play at once, which the studio's engines (one
kit and one Pitch instrument live, the rest frozen) do not do:

| Tab | Sound | From |
|---|---|---|
| BĘBNY | a kit | `/crosspad/drums`, `/crosspad/kits` |
| REC | a take (LINE, MIC, MIC + LINE, USB), straight to SLICER | the Recorder's engine (`ISampleTools`) |
| SLICER | sixteen slices | `/crosspad/slicer` kits with their cuts, takes, WAVs |
| 808 | an instrument named 808 or bass | `/crosspad/pitchplay` |
| PITCH | any other instrument, chords too | `/crosspad/pitchplay` |
| BEAT | eight sequences A-H and a chain; tapped again, the mix | |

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

## The encoder's pad

In BĘBNY, SLICER, 808 and PITCH the encoder's turn moves a focus over the sixteen
pads (in SLICER: over the slices); a pad hit moves it too. The focused pad
blinks on its LED and is marked on screen (its lane in BĘBNY, its row in 808 and PITCH,
its slice in SLICER); BĘBNY's CZYŚĆ PAD clears its events, and the source row
says how often it plays. The kit and the instruments are picked with a tap on
the name above the content (the kit with KIT too).

## USTAWIENIA

A tap on the top bar, or pad 16 in MIX: the USB profile (MIDI + AUDIO, which
the USB input of REC needs, or SERIAL + MIDI, which OTA and the host
tools need; persisted, the board re-enumerates), the metronome while
recording, the 1/16 swing (0/25/50/75 %, saved with the beat) and the way back
to the full firmware.

## How it is built

| Part | File | Thread |
|---|---|---|
| Sequencer: 96 PPQN, overdub, undo a pass, quantize, swing, queue at the loop's end, chain, freeze | `BeatEngine` | audio node (the only writer of the beat) |
| 24 voices from RAM: pads, slices, two pitched instruments (zones, loops, release) | `RamSampler` | audio node |
| Engine + sampler + metronome + frozen audio | `BeatPlayer` | audio node / export |
| Chop 16 / 8 / AUTO (attacks), waveform | `Chop` | worker |
| `beat.json` + `seq.bin` + `sample.wav` | `BeatFile` | worker |
| Export of the chain to WAV, freeze of a track, off the clock | `Export` | worker |
| Lists, loading into PSRAM, save/open, REC take | `BeatFlowWorker` | `bf_work`, 16 kB PSRAM stack |
| Screen, pads, encoder, LEDs | `BeatFlowApp` | LVGL timer, 33 ms |

Pads reach the engine from the pads' task through a ring (a mutex between the
STM task and HIL verbs); commands come only from the LVGL thread. Readers use
a sequence count, so the screen never locks the render. A set of sounds goes
to the sampler by `publish()`; the worker frees the old one only after the
render `acked()` the new one. A freeze is handed to the engine by the screen
and returned to the worker once `Status::frozen` no longer names it; any edit
of the frozen track (a hit recorded, undo, clear, copy onto it, a new length)
thaws it, and a tempo change silences the freeze until it matches again.

## On the card

- Kits and instruments: the table at the top. No 808 on the card: a built-in sine. A loop's
  `loop_xfade` is written into the sample when it loads.
- Samples (PLIK): WAVs in `crosspad/recordings`, `BEATS/SAMPLES`, `SAMPLES`,
  `crosspad/samples` (one level of folders). REC records through
  `ISampleTools` (REC cycles LINE, MIC, USB -- what the computer plays
  into the board, only in the MIDI+UAC2 USB profile) and loads the take.
- Beats: `BEATS/<NAME>/`; `BEATS/.last` is opened at boot. EKSPORT writes
  `BEATS/<NAME>/export_NN.wav`.

## Limits

- A pad's sample 10 s, an instrument's zone 8 s, its first 16 zones, the sample 20 s and never more than
  the largest PSRAM block less 512 kB.
- 512 events a track a sequence; 32 undo steps over 4096 events.
- A sound that would leave less than 512 kB of PSRAM is left out (LVGL lives there).
- The app on a host, screens to PNGs: `cmake -S components/crosspad-beatflow/tests/ui -B /tmp/bfui && cmake --build /tmp/bfui && /tmp/bfui/beatflow_ui <folder>`.
- Host tests: `cmake -S components/crosspad-beatflow/tests -B /tmp/bf && cmake --build /tmp/bf && /tmp/bf/beatflow_tests`.
