# Screen Brightness: the floor, and what stays dark on purpose

> Source of truth for this behaviour. `CLAUDE.md` carries only the summary; when it
> changes, update this page and the summary together.

The panel's backlight is not driven by the ESP on a v2 board: `sendBrightness(pct)` goes
to the STM32 over I2C (`components/stm32_hal`), which owns the LED driver. On v1 and the
P4 devboard it is `bsp_display_brightness_set()`. Both paths leave through one function,
`IGuiPlatform::setLcdBrightness()` (`main/include/IdfGuiPlatform.hpp`), and that is where
the hardware-facing guard sits.

## The floor is 10, and it is a measured number

`crosspad-core` owns the constant -- `kLcdBrightnessMinPct` / `kLcdBrightnessMaxPct` in
`include/crosspad/settings/CrosspadSettings.hpp` -- so the loader (`loadFrom`), the JSON
settings import (`SettingsIo`) and the UI sliders cannot drift apart again. It used to be
**5**, and 5 turned out to be inside a dead band: the panel produces no readable content
there. Measured on a v2 board, 2026-12-01, with the camera (a webcam is not a photometer --
its gain, iris and white balance move between frames, see the note in
`stratatest/README.md` -- so both numbers below are computed *inside one frame*):

| `LCDbrightness` | panel radiance ÷ same-frame desk radiance | contrast inside the panel (p95-p5) |
|---|---|---|
| 100 | 0.79 | 172 |
| 60 | 0.55 | 164 |
| 40 | 0.37 | 139 |
| 25 | 0.25 | 104 |
| 18 | 0.21 | 81 |
| 12 | 0.17 | 61 |
| **10** | **0.15** | **49** |
| 8 | 0.12 | 31 |
| **5** | **0.090** | **19** |
| 3 | 0.089 | 18 |
| 0 | 0.094 | 19 |

5, 3 and 0 are the same number within noise, and a spread of 18-19 is what an unlit panel
looks like: the bottom of the old range was a screen that reads as broken. 8 still shows
content (31), and 10 is taken with a margin above the band (49, ~2.6x the dead band) that
costs nothing a person notices. The report that started this was a person at the desk:
*"I accidentally set the screen brightness in the menu to zero. Now it is pitch black."*

A prototype measurement on the same frames, reading full-resolution pixels instead of a
32x32 area-averaged grid, gave the same shape and the same dead band (spread 75 at 10, 18
at 5) -- the absolute spread depends on the sampling, the conclusion does not.

Re-measure it with the tool in this repo:

```
python3 tools/panel_ladder.py ladder --levels 100,60,40,25,18,12,10,8,5,3,0 --pad 12 \
        --out /tmp/ladder            # drives the setting, photographs each level
python3 tools/panel_ladder.py judge --dir /tmp/ladder   # the two columns above
```

It holds the pads low during the sweep (`--pad`) because sixteen WS2812s at their default
level (100 of 255) wash the scene out and the camera then re-balances the whole frame green.

## Three enforcement points, and why one is not enough

| where | what it stops |
|---|---|
| `CrosspadSettings::loadFrom` (core) | a dead value saved in NVS by an older firmware: a board that already has 5 stored comes up at 10 on the next boot, without anyone touching the menu |
| `SettingsIo` import (core) | a settings backup -- `Settings -> Backup`, `SETTINGS_EXPORT` / `SETTINGS_IMPORT`, an SD-card file, a hand-edited JSON. **These two used to disagree**: the loader enforced 5..100 while the import allowed 0..100, so a file could put into RAM a value the loader refuses to load -- and the import *applies brightness live* (see the comment above `async_settings_backup` in `main/hil_control.cpp`), so it reached the backlight at once |
| `IGuiPlatform::setLcdBrightness` (here) | any path that never goes through a store: a slider whose own range is a literal in the UI repo, a value a stale core wrote, a hand-poked setting. This is the one that protects the panel rather than the record |

`UI_STATE` over CDC prints the level the settings hold (`lcd=`); the applied level is what
the camera sees. They can legitimately differ -- that is the point of the third row.

## What stays dark on purpose

The floor bounds **what a user can be left with**, not every level the device may show for
a moment:

- the boot splash fades the panel up and down through its own callback (`splash_backlight`
  in `main/include/display.h`), and starts from 0;
- `setupLVGL()` writes 0 while the panel is being set up, to avoid a flicker;
- `PWR_STATE_WOKE` keeps the panel dark until LVGL has flushed the new frame
  (`main/main.cpp`), and soft-off / ship-mode paths write 0 on the way out;
- the dim state (`PWR_STATE_LIGHT`) caps the panel at `min(8, LCDbrightness)`. That is a
  power transition, deliberately below the floor: measured at 8 the panel still shows
  content (spread 43), which is what a dark room needs, and it is what the STM's sleep
  timeout buys. `PWR WAKE` (crosspad-core's `REG_CMD_USER_ACTIVITY`) brings it back.

None of those go through `setLcdBrightness()` -- they call `sendBrightness()` directly,
which is why clamping the store and clamping this function do not fight them.

## Related, still open

- **The UI still offers a lower number than this.** crosspad-gui's two sliders --
  `Settings -> Display -> Brightness` (`src/components/settings_ui_display.cpp`) and the
  quick-settings drawer's "Screen" row (`src/components/status_bar.cpp`) -- carry the range
  as literals `5, 100`. A paired gui change reads the core constant so they cannot drift;
  until it merges, dragging to the bottom leaves the *stored* value at 5 while
  `setLcdBrightness` drives the panel at 10, which is safe but confusing.
- **Pad brightness is not a percent.** `RGBbrightness` is a 0..255 dim factor
  (`kPadBrightnessMax` in core): `PadLedController::applyBrightness()` hands it to
  `RgbColor::Dim()`, which divides by 255, so the default 100 is 39 % of full drive. gui's
  "RGB Brightness" row and the drawer's "Pads" row are `0, 255` to match, and the loader
  reads the byte unclamped. The JSON import clamped it to 0..100 until core 2.56.1, so a
  backup import or a firmware switch back turned brighter pads into 100; it now takes
  0..255.
- Pad levels have no floor question: pads at 0 are a legitimate request (and the idle-dim
  question is a different one -- see `docs/design/2026-11-26-idle-power-ladder-design.md`).

## The pads on battery

While no charger feeds the board, `EspLedStrip::refresh()` adds up the
frame and, over `kBatteryPadsMa` (300 mA, `BatteryLimits.hpp`), dims all pads by one
factor, so colours keep their hue. All pads white at the default brightness (100 of 255)
and all pads in one full primary colour are inside the budget and are not touched; all
pads white at 255 are shown at about half. The setting keeps its value, and
`getPixel()` answers the colour that was asked for. The screen is not limited: it has to
stay readable in sunlight.

A v1 board does not report its power source over I2C and has no limits.
