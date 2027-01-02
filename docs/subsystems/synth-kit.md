# CrossPad Synth (firmware kit `synth`)

Five synthesised instruments on one home screen. No samples, no radio. A card is needed only to keep Acid's
patterns and Drift's recordings.

| App | What it is | Pads |
|---|---|---|
| Wire | sixteen modelled strings, struck or bowed, that wake each other | a string each; pressure is the bow, left soft, right bright |
| Choir | up to 24 voices | bottom row four chords, the rest solo notes; pressure opens the mouth, left/right the vowel |
| Medusa | a chord synth: 12 voices and a bass | bottom eight the key's chords, the rest change the one held, as a HiChord's stick does; the encoder voices it, its push locks a change or inverts |
| Acid | a bass line and a drum machine, each with its step sequencer | steps or notes |
| Drift | drones, melodies, textures and pulses that play themselves | each pad turns a layer on or off |

Settings and the Firmware app are beside them on the home screen, as in every kit with one.

## Build and run

```bash
idf.py -B build_v2_synth -DSDKCONFIG=sdkconfig.v2 -DCROSSPAD_FW_KIT=synth build
python3 tools/ota_flash.py --board v2 build_v2_synth/CrossPad.bin
```

The profile is `config/profiles/synth.json`: `apps_only`, home `grid`, no top bar, no sample engine, no song
engine, no radio. Wire, Choir, Medusa, Acid and Drift are also single-app kits of their own (`wire`, `choir`, ...); what differs there is the way back
(their power-button question, their MAIN FW key), which they leave out when the kit has a home screen.

## One at a time

- Each synth renders on the FX insert bus (`IFxBus`), with every send at zero and the return on. One is attached
  at a time: the open one.
- A synth takes its memory when it opens and gives it back when it closes: `detach()`, 8 ms for the block that is
  still being rendered, then `unload()`. Their state is in internal RAM (Wire 34 kB, Choir 32 kB, Drift 14 kB);
  two at once do not fit beside the mixer.
- What the encoder set is kept (NVS `wire`, `choir`, `medusa`, `drift`): handed to the settings queue 2 s after the last
  change and at closing, written 5 s later, or at once when the board is switched off or restarts itself. Acid keeps its
  patterns on the card (`bank.json`, 10 s after the last change).

## Drawing

Wire and Drift paint their pictures by hand in `LV_EVENT_DRAW_MAIN`, straight into the buffer LVGL sends. As LVGL
objects or as a picture in PSRAM they took 50-120 ms a frame. What to know before changing them:

- Every place that is redrawn costs about 0.65 ms of its own, however small. Drift's painter joins neighbours.
- `LVGL_STATS render_us` includes the wait for the panel: CPU time is `render_us - flush_wait_us`.

## Load

Rev 2 boards, audio render of a 1.45 ms block with the mixer, average / worst; average redraw:

| | audio | redraw |
|---|---|---|
| Wire, 16 pads held | 74 / 105 % | 23 ms |
| Choir, 16 pads held | 80 / 109 % | 39 ms |
| Drift, 8 layers | 65 / 92 % | 47 ms |
| Drift, 16 layers | 73 / 104 % | 52 ms |

A worst block over 100 % is caught by the queue: no buffer was played unrefilled in any of these (`LATTX:` line of
`LAT_TRACE`, compared before and after; it counts about 980 at a boot).

## Tests

Each app has host tests of its engine: `cmake -S tests -B tests/build && cmake --build tests/build && ctest
--test-dir tests/build` in its folder. Drift's cover its painter too.
