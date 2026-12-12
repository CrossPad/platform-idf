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
