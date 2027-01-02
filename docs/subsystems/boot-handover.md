# Boot hand-over: the launcher and the slots

> Source of truth for this subsystem. `CLAUDE.md` holds one pointer row for it; when behaviour changes, update this file.

## In short

A **launcher** is a small firmware in a partition of its own (`launcher`, app/factory, `0xC60000`,
`0x1D0000` bytes). It runs at every power-up, shows what is installed and starts a slot: the one that ran
last after 10 s without input, or the one somebody picks. The stock ESP-IDF bootloader does the choosing:
empty otadata starts the launcher, an entry starts its slot. So a firmware in a slot hands a power-up over
by erasing otadata, and the launcher starts a slot by writing it.

**A board has it once somebody installs it.** The launcher is a kit in the Store, `launcher` ("CrossPad Launcher",
`config/profiles/system/launcher.json`): a firmware installs it like any other, and it puts itself in its partition
([its first install](#its-first-install)). Every firmware is built to hand over (`CROSSPAD_LAUNCHER_HANDOVER`, on by
default); on a board without a launcher that changes nothing. The launcher is `launcher/`, a project of its own, with
crosspad-gui's launcher pages on the screen.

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

**The mark.** An image built with the switch says so: `CPFX` and a flag right behind its descriptor
(`fw_image_mark_t`, [firmware-library.md](firmware-library.md#what-an-image-says-about-itself)). An image without
it keeps the board: it starts at every power-up and the launcher is not seen again.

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
- **Its own update** goes through a slot: the new launcher starts there on trial, reaches its menu state, with the home drawn, confirms
  itself, copies itself to `0xC60000`, reads it back, erases otadata, restarts. A power cut while copying copies
  again, up to 8 starts of any cause, then the firmware in the other slot starts. `boot_handover_launcher_menu_up()` comes after the copy, or a copy that crashes has no way out.
- A launcher image is known by the kit id in its descriptor, `launcher`; it is never started as a firmware. The stub
  and launchers from before 1.3 have no such id and are known by their project name, `CrossPadLauncher...`. The
  project is called `CrossPad` since, because Studio up to 1.2.5 installs nothing with another name.

### Its first install

On a board whose table has no launcher the same copy is followed by one more step: the launcher adds its row to the
partition table at `0x8000` (`appendLauncher()` in `flow.cpp`), then erases otadata and restarts.

- Nothing is erased: the rows go into the erased space **behind the MD5 entry**, so the sum over the rows before it
  still holds and a power cut cannot lose a row that was there.
- Two rows are written. The bootloader's count of rows leaves out the MD5 entry while its loop passes over it, so the
  last row behind MD5 is never read. The last one is therefore a filler, `table_end`, and it is written first.
- The launcher's row is written from its byte 4 on, its first four bytes last: until they are there the row does not
  exist for anybody.
- A table with anything unexpected behind MD5 is left alone, and the launcher stays a firmware in its slot.
- It needs `CONFIG_SPI_FLASH_DANGEROUS_WRITE_ALLOWED`, in the launcher's `sdkconfig.defaults` alone.
- A firmware from before 1.3 has no mark and keeps the board once it is started, so the Store's text asks to update
  CrossPad Studio first.

## The launcher project

```
cd launcher && idf.py -B build_launcher build      # CrossPad.bin, at most 0x1D0000 bytes
```

CI builds it as the kit `launcher` beside the others and signs it with them; `tools/launcher_package_inputs.py`
writes the files a package needs beside the image (an assets.bin with nothing in it, for the firmwares that want one).
The shelf's 96x96 icons are in the image: `launcher/main/icons.cpp`, packed by `tools/fw_icon.py bundle` from
`config/profiles/icons/96/`.

It links the components Studio links and none of its own copies: `boot_handover`, `power_gate`,
`crosspad-platform-base` (event bus, settings store, LED strip, STM transport), `crosspad-net` (Wi-Fi),
`crosspad-fw` (catalog, download, slots, card library), `crosspad-core`, the BSP. What a component asks of its
firmware is answered in `launcher/main/hosts.cpp` (`net_host`, `fw_host`), as `main/net_host.cpp` and
`main/fw_host.cpp` answer it in Studio.

- `launcher_main.cpp`: decide, start, the console. `board.cpp`: STM link, power gate, console input.
  `services.cpp`: NVS, settings, card, Wi-Fi, updater, in that order, after the decision.
- `screen.cpp`: display, touch, encoder, pads and their lights, power button, battery. `home.cpp`: the hooks of
  crosspad-gui's launcher home and its pages; `wifi_ui.cpp`: those of the Wi-Fi page; `prefs.cpp`: `view`,
  `recent` and `pads` in the NVS namespace `launcher`.
- What the pages show is worked out without IDF or LVGL, tested in `main/tests/test_launcher_*.cpp`:
  `home_model.cpp` (rows, pads, the slot to install into, progress), `nets.cpp` (networks, a join that is under
  way), `encoder_frames.hpp`.
- Console, a line each: `stay`, `start A|B`, `check`, `catalog`, `install <kit> <version> A|B`, `status`, `off`,
  `restart`. Any line stops the countdown, and to the STM's idle timer it is a touch: the board stays on, and a
  dimmed one lights up. A board whose display does not start has the console alone, countdown
  included, and such a launcher does not install itself.
- `sdkconfig.defaults` is the only configuration kept; each build directory has its own `sdkconfig`. Board, flash,
  PSRAM, FatFs, NVS and pixel format follow `sdkconfig.v2`.
- It never installs over `last_good`, the slot a failed update falls back to, and it saves and restores the
  settings of the firmware it leaves and the one it starts, as a switch in Studio does.
- Threads: the pages and everything in `home.cpp` belong to LVGL's task. What writes otadata or takes long goes to
  `app_main()` as an `Order`; its answer comes back under `lvgl_port_lock()`. The pads, the button and the battery
  are jobs of the BSP worker.
- One row for each kit, and a row starts what it shows, by the countdown too. A version that was rolled back is
  offered on the options page only. A firmware on the card is installed first, then started.
- An install goes to a slot that is not `last_good`. A game is refused one that holds the only main firmware
  (`fw_main_kit.h`): with a game as `last_good`, that firmware has to be started once first. Not when the package and the
  `last_good` firmware both carry the hand-over mark: the launcher comes back by itself and installs the main
  firmware from the card.
  "Get more apps" downloads into an empty slot, where a press starts it; with none it stays on the card and a press
  installs and starts it (`downloadSlot()`). The Updates page installs.
- A firmware that came over USB has no state in the registry; `holdsImage()` goes by what is in the slot.
- **A firmware without the mark takes the board for good, so only a press starts it** (`wayBack()` in `home_model.cpp`).
  There is no question: the page shows how to come back for 1.5 s (`kNoteMs`), then it starts:

  | It is | The other slot holds | The launcher |
  |---|---|---|
  | marked | anything | starts it |
  | a main firmware (`fw_main_kit.h`) | anything | starts it, "To return: use its Firmware app" |
  | another kit | a main firmware that was not rolled back | starts it, "To return: hold pad 16 at power-on": that goes back to that one (`fw_recovery_switch()`) |
  | another kit | a main firmware that came over USB and has not run since | refuses until that one was started once: the recovery finds "other slot is empty" |
  | another kit, or an image without a kit | anything else | refuses |

  The countdown never starts one: the menu waits, also when the newer version in the other slot is the one
  (without a display: the last good one starts). The console's `start` does as it is told and prints a warning:
  who has a console has USB. A charge wake is passed on without a look at the mark.
- **Updates are looked for** of the firmware that ran last, else of what is in the slots (`updatesSlot()`): a main
  firmware before a game, the newer of two. Empty slots count as Studio 0.0.0.
- A check's catalog request that gets no answer is made twice more, 3 s apart (`FwHost::catalogRetries`), and the
  page says "checking" until the last has failed: the first requests after the radio has started stall now and then,
  here as in Studio, for a reason that is not known. Studio does not ask again.
- A start ends a running check first (`services_stop()`, `fw_updater_hold_checks()`): the restart switches Wi-Fi off,
  and a request still open then logs errors. It takes 0.1 s, up to 4 s while a connection does not come up. A name
  lookup cannot be ended: after 4.5 s the start goes on, and the errors are logged.
- No start while a slot is written or a download runs (`services_downloading()`), and the STM is told every 30 s
  that somebody is there, or its idle timer would switch the board off. A download can be cancelled until its
  install begins.
- A person who starts a firmware that did not start tries it with the settings it left in NVS, not with its
  package's older ones (`fw_switch_prepare()`, `again`).
- `status` prints free internal RAM and its lowest, both without the RTC RAM, and what is left of the stacks of LVGL's task and `app_main()`.
- `LAUNCHER: boot ...`, `LAUNCHER: starting slot ...` and `LAUNCHER: on trial in slot ...` are printed at any log
  level: crosspad-hil tells the restarts of a launcher from a crash loop by them. Changing them means changing
  `crosspad_hil/knowledge/markers.yaml`.

## The record

NVS namespace `launcher`, one key per field of `boot_handover::Record`, `handing` written last. `view`, `recent` and
`pads` beside them are the screen's, not the record's. `last_good` is the
confirmed slot that ran last; a slot that finds `handing` set leaves it alone, because the power went between the
two otadata erases and the older entry started it. The entry in charge is erased last.

## Traps

- **Never add the launcher row to `partitions_16mb.csv`**: `idf.py flash` writes the app to the `factory` partition
  if there is one, so a kit would land on the launcher.
- `idf.py flash` and `bench.py recover` with a kit's files take the launcher out of the table. The firmware then
  starts as if there were none; its image at `0xC60000` does no harm.
- A PC that opens the console with DTR/RTS resets the ESP: to the board that is a power-up.
- A firmware without the mark (before 1.3, or built with `-DCROSSPAD_LAUNCHER_HANDOVER=OFF`) starts directly at every power-up. The way back is its own Firmware app, or
  pad 16 when it is a game with a main firmware in the other slot.
