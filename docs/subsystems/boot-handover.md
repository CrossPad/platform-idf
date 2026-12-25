# Boot hand-over: the launcher and the slots

> Source of truth for this subsystem. `CLAUDE.md` holds one pointer row for it; when behaviour changes, update this file.

## In short

A **launcher** is a small firmware in a partition of its own (`launcher`, app/factory, `0xC60000`,
`0x1D0000` bytes). It runs at every power-up, shows what is installed and starts a slot: the one that ran
last after 10 s without input, or the one somebody picks. The stock ESP-IDF bootloader does the choosing:
empty otadata starts the launcher, an entry starts its slot. So a firmware in a slot hands a power-up over
by erasing otadata, and the launcher starts a slot by writing it.

**Off by default**: `-DCROSSPAD_LAUNCHER_HANDOVER=ON` builds a firmware that hands over. Off, nothing here
runs. The launcher is `launcher/`, a project of its own; it has no screen yet and is driven from the console.

Code:

- Decisions, no IDF: `components/boot_handover/src/logic.cpp`; the order of the writes: `src/flow.cpp`; flash,
  NVS, watchdog: `src/boot_handover.cpp`. Interface: `include/boot_handover.h`
- In the firmware: `boot_handover_slot_start()` after `fw_slots_init()`, `kPowerGateHooks.afterMarker`, the wake
  from the charge screen in `app_pwr_state_cb()` (`main/main.cpp`); `reset_log_init()`
- Host tests: `main/tests/test_boot_handover.cpp`, sequences against a model of the bootloader, with the power
  cut after every single write
- The launcher: `launcher/main/`, see [The launcher project](#the-launcher-project)
- Stub launcher and a stub firmware for the slots: `launcher/stub`; type `help` on its console, `talk.py` runs a
  list of steps against it

## In a slot

- Hands over at a power-up (POWERON or DEEPSLEEP), when it is confirmed, the launcher's image verifies **and
  the raw table at `0x8000` lists it**. Without a finished table entry the bootloader does not know the
  launcher, and erased otadata would start slot A whatever is in it. Entries behind the MD5 one count.
- Stays after its own restarts and panics, so the RTC flags of USB transfer and network mode survive. Stays on
  trial. Stays after a brownout, which counts as a failed start.
- Three runs in a row that ended before 60 s, for any cause but a restart on purpose or a power-off: hands over
  with `cause` = crash. So does a slot that finds otadata naming the other one: that image did not load.
- Power-off erases otadata already, which saves the second boot, but only if the launcher itself started this
  slot (`seen`) and otadata names no other one: an update that waits for its first start keeps its entry.

## In the launcher

`boot_handover_launcher_begin()` is the first statement of `app_main()`: count, 30 s RTC watchdog, register the
partition, NVS. Then the STM link with its heartbeat, the wake gate, `boot_handover_launcher_decide()`:

| Outcome | When |
|---|---|
| Menu with a countdown | the normal power-up |
| Menu | opened from a firmware, just updated, or nothing to start |
| Did not start | a trial that failed, three early ends, or the STM's watchdog reset a silent firmware (`REG_ESP_RST_WD_TOTAL` rose). Said again until a firmware is started |
| Charge wake passed on | the last firmware draws the charge screen |
| Install itself | this launcher runs from a slot |

- **Register before any flash write.** With the table entry behind the MD5 one the running app does not see its
  own partition, and every write, NVS too, aborts in `esp_ota_get_running_partition()`.
- Three starts that never reached the menu start a firmware instead. The count is cleared when the menu is up,
  before a start and before a soft-off. A brownout is not counted: a failing supply would send the board round
  between launcher and firmware, two flash erases each time. A crash before `app_main()` is not counted; the
  trial in a slot is what keeps such a launcher out.
- NVS is never erased by the launcher. Without NVS it starts a firmware.
- **Its own update** goes through a slot: the new launcher starts there on trial, reaches its menu state, confirms
  itself, copies itself to `0xC60000`, reads it back, erases otadata, restarts. A power cut while copying copies
  again, up to 8 starts of any cause, then the firmware in the other slot starts. `boot_handover_launcher_menu_up()` comes after the copy, or a copy that crashes has no way out.
- A launcher image is known by its project name, `CrossPadLauncher...`; it is never started as a firmware.

## The launcher project

```
cd launcher && idf.py -B build_launcher build      # CrossPadLauncher.bin, at most 0x1D0000 bytes
```

It links the components Studio links and none of its own copies: `boot_handover`, `power_gate`,
`crosspad-platform-base` (event bus, settings store, LED strip, STM transport), `crosspad-net` (Wi-Fi),
`crosspad-fw` (catalog, download, slots, card library), `crosspad-core`, the BSP. What a component asks of its
firmware is answered in `launcher/main/hosts.cpp` (`net_host`, `fw_host`), as `main/net_host.cpp` and
`main/fw_host.cpp` answer it in Studio.

- `launcher_main.cpp`: decide, start, the console. `board.cpp`: STM link, power gate, inputs.
  `services.cpp`: NVS, settings, card, Wi-Fi, updater, in that order, after the decision.
- Console, a line each: `stay`, `start A|B`, `check`, `catalog`, `install <kit> <version> A|B`, `status`, `off`,
  `restart`. Any key stops the countdown.
- `sdkconfig.defaults` is the only configuration kept; each build directory has its own `sdkconfig`. Board, flash,
  PSRAM, FatFs, NVS and pixel format follow `sdkconfig.v2`.
- It never installs over `last_good`, the slot a failed update falls back to, and it saves and restores the
  settings of the firmware it leaves and the one it starts, as a switch in Studio does.
- `LAUNCHER: boot ...`, `LAUNCHER: starting slot ...` and `LAUNCHER: on trial in slot ...` are printed at any log
  level: crosspad-hil tells the restarts of a launcher from a crash loop by them. Changing them means changing
  `crosspad_hil/knowledge/markers.yaml`.

## The record

NVS namespace `launcher`, one key per field of `boot_handover::Record`, `handing` written last. `last_good` is the
confirmed slot that ran last; a slot that finds `handing` set leaves it alone, because the power went between the
two otadata erases and the older entry started it. The entry in charge is erased last.

## Traps

- **Never add the launcher row to `partitions_16mb.csv`**: `idf.py flash` writes the app to the `factory` partition
  if there is one, so a kit would land on the launcher.
- `idf.py flash` and `bench.py recover` with a kit's files take the launcher out of the table. The firmware then
  starts as if there were none; its image at `0xC60000` does no harm.
- A PC that opens the console with DTR/RTS resets the ESP: to the board that is a power-up.
- A firmware built without the switch starts directly at every power-up. Its own Firmware app is the way back.
