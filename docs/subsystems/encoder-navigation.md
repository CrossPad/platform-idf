# Encoder Navigation

> Source of truth for this subsystem. `CLAUDE.md` holds one pointer row for it; when behaviour changes, update this file.

The knob has sixteen detents to a turn. The STM32 reports them;
`Stm32MessageHandler::takeEncoderSteps()` gives one step per detent, and
`encoderTop_read()` (`components/bsp/crosspad/include/indev/encoder.h`) hands
them to LVGL once per read window (~33 ms) as `enc_diff`. LVGL turns each unit
into one event: in edit mode one `LV_KEY_LEFT`/`LV_KEY_RIGHT`, in navigate mode
one focus step. Nothing repeats on its own.

## In short

One detent is one LVGL unit (`encoderTop_read()`, `components/bsp/crosspad/include/indev/encoder.h`).
**A fast turn steps x2/x4/x8** by its detent rate (crosspad-gui
`encoder_accel_steps()`): Settings → Display → Encoder speed-up = Off / Editing
(default) / Always (`CrosspadSettings::encoderAccel`). A reversal or
a pause is one unit again. **A control with its own FINE/FAST sets
`crosspad_gui::kOwnEncoderSteps`** and is never multiplied while edited.
`ENC_ROTATE` stays exact.

## Speed-up

A fast turn steps further: crosspad-gui's `encoder_accel_steps()`
(`components/encoder_accel.h`, host tests in crosspad-gui `tests/test_encoder_accel.cpp`).

| Part | Value |
|---|---|
| Rate | detents per second, averaged over every read window (moving or not), τ = 200 ms |
| Step | x2 from 7/s, x4 from 18/s, x8 from 36/s (the cap) |
| Down a tier | only under 3/4 of the tier's rate, so a hand at a boundary does not flicker |
| Reversal, or the first detent after 0.5 s | one unit, and the rate starts over: correcting an overshoot is exact |

Where it applies is **Settings → Display → Encoder speed-up**
(`CrosspadSettings::encoderAccel`, NVS `cfg_display/enc_accel`):

| Setting | Effect |
|---|---|
| Off | one unit a detent everywhere |
| Editing (default) | multiplied while a value is edited (`lv_group_get_editing()`); the focus walk stays one object a detent |
| Always | the focus walk is multiplied too |

**A control with its own FINE or FAST is never multiplied while edited**: it
sets `crosspad_gui::kOwnEncoderSteps` (`LV_OBJ_FLAG_USER_3`). Today that is the
pad editor's and the Recorder's START/END, the Slicer's MOVE and Pitch Play's
EDIT fields. A new control with its own stepping sets the flag too.

`ENC_ROTATE n` (HIL) is added after the speed-up and stays exact. The browser
twin receives the board's `enc_diff` as reported, already multiplied.

## Knob touch (PCB 2.1)

On PCB 2.1 the encoder's metal body (net `ENC_TS`) reaches ESP GPIO 8 through
R126, a capacitive touch channel (TOUCH8). On PCB 2.0 the same pin went to the
back-cover header through R117, which 2.1 does not fit. Both boards run the v2
image, so the pin's function is decided at run time: `main.cpp` reads the PCB
revision from the STM (`REG_IDENT_PCB_REV`) once the wake gate has passed and
calls `bsp_enc_touch_start(pcb)`. The BSP takes the pin only on 21 or later;
on 2.0 and on rev 1 GPIO 8 is left alone.

The S3 touch controller scans the channel on its own every 10 ms and a
`bsp_worker` job (`enc_touch`) reads its filtered value as often. The state has
hysteresis: a touch starts when the reading rises 25 % above the untouched
level and ends when it falls back under 15 %, so a finger hovering about one
level counts once. Both levels come from the untouched level read at start, so
the knob is calibrated untouched during boot; the controller's own threshold
sits at the release level, which keeps its benchmark from following a finger.
Measured on PCB 2.1: about 68000 at rest with ±5 of noise, +88 % under a
finger, +12 % with a hand close by. `bsp_enc_touch_active()` says whether a
finger is on it; no event is posted yet.

`ENC_TOUCH` over CDC answers
`ENC_TOUCH: started= active= touches= benchmark= smooth= press= release=`;
`smooth` minus `benchmark` against `press` and `release` is how to set the
levels, `touches` counts touch starts.

GPIO 8 in the RTC mux once broke SD reads on PCB 2.0 (a pull-up the ULP took,
see [ulp-coprocessor](ulp-coprocessor.md)). After any change to this channel
count `sdmmc_read` errors over a few restarts before trusting it.
