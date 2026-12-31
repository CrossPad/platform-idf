# USB Transfer mode — the SD card as a USB drive

> Source of truth for this subsystem. `CLAUDE.md` holds one pointer row for it; when behaviour changes, update this file.

Pick Transfer mode on the device, the computer sees the CrossPad's SD card as an
ordinary USB drive, drag kit folders onto it, eject, leave the mode. No host
tool, and nothing to learn: the alternative was `tools/fs_transfer.py` over CDC
(one file per round trip) or pulling the card out of the socket.

Design and the decisions behind it:
[docs/design/2026-09-21-usb-transfer-mode-design.md](../design/2026-09-21-usb-transfer-mode-design.md).

## In short

A third USB profile, **MSC + CDC** (`bcdDevice` profile nibble `0x2`), and a
**boot mode**: Settings → USB → *SD card as USB drive*, or `USB_MSC 1` over CDC, arms a one-shot
`RTC_NOINIT_ATTR` flag and restarts. That boot brings up display, LVGL, USB and
the card raw (`bsp_sdcard_raw_init()`, no FATFS) and starts **no engine, no kit
scan, no kit loader, no BLE, no SD hotplug** — two writers on one FAT volume
corrupt it, so the second one is never created. Leaving is another restart; the
flag never survives a power cycle, and only `ESP_RST_SW` honours it. One
full-screen LVGL screen with the live state and an Exit reachable by touch,
encoder and power click. **The `tud_msc_*` callbacks are ours**
(`main/usb_transfer.cpp`): esp_tinyusb's `tusb_msc_storage.c` `f_mkfs`-es a card
it cannot mount and panics on unplug in every other profile, and `-Wl,--wrap`
cannot reach those callbacks (weak definitions in the TU that calls them), so
`main/CMakeLists.txt` drops that file from the build. PID stays `0x3456` or the
host tools lose the board. No SysEx/BLE entry point, on purpose. Cost: 2112 B of
internal RAM in every profile (`CFG_TUD_MSC_EP_BUFSIZE=2048`), and 52 kB more
only while the mode runs. The card is written in runs of 32 sectors by a task of
its own (`main/msc_card_io.cpp`); see Measured.

Code:

- USB transfer mode (boot flag + MSC callbacks, card runs, screen, descriptors): `main/usb_transfer.cpp`, `main/msc_card_io.cpp` (host test `main/tests/test_msc_card_io.cpp`), `main/include/usb_transfer_state.h` (host test `main/tests/test_usb_transfer_state.cpp`), `main/gui/usb_transfer_screen.cpp`, `main/usb_descriptors_transfer.c`

## It is a boot mode

Entering it arms a one-shot flag and restarts. On that boot the firmware brings
up the STM link, the display, LVGL, USB and the card — and **starts nothing that
opens a file on the card or takes the engine arena**: no sample engine, no kit
scan, no kit loader, no pitched engine, no SD hotplug probe, no BLE, no OTA/STM
overlays. That is the whole reason it is a boot mode: three threads share the
prebuilt sample player (`SamplePlayerAccess.hpp`), the kit loader streams off
the same card, and FATFS is mounted at `/sdcard` for a normal run. Two writers
on one FAT volume corrupt it, so the mode simply never creates the second one.

Leaving is another restart, back into whatever USB profile the settings say.

The flag is an `RTC_NOINIT_ATTR` word in `main/usb_transfer.cpp`: it survives
`esp_restart()` and is uninitialised after a power cycle, so **a cold boot is
always normal**. `usb_transfer_boot_claim()` reads and clears it as the first
statement of `app_main()`, and only honours it when `esp_reset_reason()` is
`ESP_RST_SW` — uninitialised RTC RAM can match the magic by chance, and a board
stranded in transfer mode would have no obvious way out. A panic, a watchdog or
an external reset therefore always comes back normal too.

## Entering and leaving

| Where | How |
|---|---|
| Device | Settings → **USB** → *SD card as USB drive · Start*, then confirm |
| Device | The **Exit and restart** button on the transfer screen — touch, encoder, or a power-button click |
| Host | `USB_MSC 1` over CDC; `USB_MSC 0` to leave; bare `USB_MSC` reports |
| Bench | `tools/bench.py ready` leaves the mode on its own |

There is deliberately **no SysEx and no BLE entry point**. Handing a host the
storage must need the user at the device, which is the same reasoning as the
USB serial guard: the MIDI+UAC2 profile must not be able to open the card.

```
USB_MSC: active=1 card=1 state=mounted size_mb=29820 read_kb=2837 write_kb=0
```

`state` is `no_card | waiting | mounted | busy | ejected`.

Firmware packages for the A/B switch go in `crosspad/firmware/` on the card
(alongside `kits/`) — see [docs/subsystems/firmware-library.md](firmware-library.md).

## The descriptor

Profile nibble `0x2` in `bcdDevice` (`0x0500 | rev<<4 | profile`), beside CDC
`0x1` and audio `0x0` — a v2 board in transfer mode enumerates as `5.22`.

| Interface | Class | Endpoints |
|---|---|---|
| 0, 1 | CDC ACM (its own IAD) | `0x81` notif, `0x02` out, `0x82` in |
| 2 | MSC BOT / SCSI | `0x03` out, `0x83` in |

Three IN endpoints plus EP0, inside the S3 DWC2 budget of EP0 + 5. MIDI is
dropped — nothing plays here. CDC stays, so the bench, `crosspad-hil`, the
`USB_MSC 0` exit verb and OTA all keep working while the card is on the host.

**The PID stays `0x303A:0x3456`.** `crosspad-hil` finds the command port by
VID:PID and would lose the board otherwise, leaving no way out from the host.
It also infers `usb_mode` from which ports enumerate, not from the profile
nibble, so it reports a transfer board as `default` — `tools/bench.py check`
asks `USB_MSC` instead and names the mode itself.

The drive identifies as vendor `CrossPad`, model `SD Card`
(`/dev/disk/by-id/usb-CrossPad_SD_Card_<mac>-0:0`).

## The MSC callbacks are ours, not esp_tinyusb's

`CONFIG_TINYUSB_MSC_ENABLED=y` also compiles esp_tinyusb's
`tusb_msc_storage.c`, a FATFS-backed storage layer this firmware must not have:

- its `tud_msc_start_stop_cb` answers the host's eject by mounting the card on
  FATFS, and that mount calls **`f_mkfs`** when `f_mount` reports no filesystem
  or an internal error. Formatting someone's kit card after an eject is not a
  risk worth taking;
- its `tud_umount_cb` dereferences a storage handle that is null in every
  profile but this one, and `tud_umount_cb` fires on **bus reset** as well as
  unplug. Left linked, an ordinary unplug on a normal boot is a panic.

**`-Wl,--wrap` cannot fix this.** Those callbacks have weak definitions in the
very translation units that call them (`usbd.c`, `msc_device.c`), and ld only
redirects *undefined* references — the wrappers link but are never called, and
`--gc-sections` drops them without a word. The proof is in the map file: a
`--wrap` build had `__wrap_tud_umount_cb` in the discarded-sections list.

So `main/CMakeLists.txt` drops `tusb_msc_storage.c` from the component's
sources and `main/usb_transfer.cpp` defines the `tud_msc_*` callbacks itself,
against the raw card. A strong definition in `libmain` does beat the weak
default in `msc_device.c`; `objdump` shows the class driver's call sites
landing in `libmain`. If a future esp_tinyusb renames that file, the filter
matches nothing and the build fails on duplicate symbols, which is the failure
mode to want.

Nothing in this path ever mounts a filesystem or writes one: the firmware only
moves the sectors the host asks for.

## How a command reaches the card

A card takes about as long to program four sectors as thirty-two (~8 ms on the
card measured below), and the class driver hands a command over in pieces.
Written piece by piece, a 64 kB command was 32 card writes and the USB link stood
idle through each of them. `main/msc_card_io.cpp` moves the card's data in **runs
of 32 sectors**, three of them:

- the runs are the buffers USB itself receives into and sends from
  (`tud_msc_set_rdwr10_buffer()`), so nothing is copied and a piece is a run;
- a card task (`msc_card`, below the TinyUSB task, same core) writes one run
  **while USB receives the next**, and reads one or two ahead of the one being
  sent;
- after a read of 64 kB or more it goes on reading past the command's end: the
  next command, in a file read in order, finds its data ready. Any other command
  drops what was read ahead, a write first of all.

**A write is answered when the card has it.** The last piece of a write returns
only when the card has taken every run, so the status the host gets is the card's
own. That costs the programming time of the last run in every command. Answering
earlier was measured: 7 % on a large file, 20 % on small ones, for a failed write
the host would have believed.

**A card that keeps a run for more than 12 s** fails the command. What was queued
behind that run is dropped, and every command fails until the run is back, so an
old write cannot land on a newer one. Then the drive goes on; the console says
"The card stopped answering" and "The card answers again".

Without the memory for the runs, or on a card with another sector size, it falls
back to one card transfer a piece in the driver's own buffer.

**The file is written for the ESP32-S3 and the ESP32-P4**; the chip picks the runs:

| | Runs | Memory | Why |
|---|---|---|---|
| S3 | 3 x 32 sectors | internal, DMA | its SDMMC cannot DMA to or from PSRAM; full-speed USB is the limit |
| P4 | 2 x 64 sectors | PSRAM, aligned to the cache line | the card is the limit and wants long runs; a third run gained nothing |

A run stays below 64 kB (the class driver counts a transfer in 16 bits) and
divides the 128 sectors Windows puts in a command. The card task's stack comes
from DMA memory, which leaves out the RTC RAM the heap also hands out as
internal: on a P4 short of RAM the stack the heap gave, almost certainly from
there, made every card call 0.6-0.9 ms longer (reads 10.5 instead of 15.3 MB/s).
This file itself has run on the S3 only; the P4's figures below come from a port
of it.

Two patches in `components/tinyusb` carry this (its README.md): the buffer and
progress calls of the MSC class, and **long DMA transfers in chunks**. The S3's
USB core counts packets in 7 bits, so one transfer holds 127 of them (8128 bytes);
a 16 kB transfer armed whole ended half way on the wire while the stack reported
all of it, and the host hung on its first long read.

## Exclusive ownership of the card

`bsp_sdcard_raw_init()` (`components/bsp/crosspad/bsp_sdmmc.c`) runs the same
host and slot configuration as `bsp_sdcard_mount()`, including the 4-bit → 1-bit
retry, and stops after `sdmmc_card_init()` — no VFS, no `f_mount`. It is called
from the transfer profile's TinyUSB install, **before** `tinyusb_driver_install()`,
because the MSC callbacks are answered from the first enumeration.

**Every attempt starts from a fresh host.** A card that fails halfway leaves the
peripheral in a state where the next `sdmmc_host_init_slot()` cannot even update
the clock (`0x107`, `ESP_ERR_TIMEOUT`), so the 1-bit retry must
`sdmmc_host_deinit()` first. The mounted path gets this for free because
`esp_vfs_fat_sdmmc_mount()` deinits on its way out of a failure; the raw path
without it failed every time on a board whose card needs the
1-bit fallback.

If the card does not come up at all, the transfer profile is not installed: the
board enumerates plain CDC + MIDI, and the screen says "No SD card" with Exit as
the only control.

## The screen

One full-screen LVGL screen, no launcher, no status bar, no apps
(`main/gui/usb_transfer_screen.cpp`, branched in `LVGLTask`): title, one line of
instruction, the card size, a live state line and the megabytes moved.

```
no card ─────────────────────────► NO CARD      (MSC is not enumerated at all)
                 tud_mounted() ─┐
WAITING ◄────────────────────────┴─► MOUNTED ──► BUSY (a write within 2 s)
   ▲                                   │  ▲        │
   └────────── host gone ──────────────┘  └────────┘
                      host eject (START STOP UNIT, load_eject, start=0)
                                   └──────────────► EJECTED (safe to exit)
                  MOUNTED ◄── configured again (re-plug), start=1 ──┘
```

An eject takes the medium out of the drive, as a card reader's does: from then
on TEST UNIT READY, READ, WRITE and READ CAPACITY answer NOT READY / MEDIUM NOT
PRESENT, and the computer cannot mount the card again by itself. That is what
makes "safe to exit" true: a drive that still answered was read by Linux within
a second of its own eject (the partition table, 2.5 MB in 20 s, nothing
mounted), and mounted again on request under the green line. The medium comes
back when the device is configured again (`tud_mount_cb`: the cable plugged in
again, a wake from sleep) or on a START STOP UNIT with `start=1`. Losing the
configuration does **not** bring it back: "safely remove" on Linux
(`udisksctl power-off`) ejects, then unconfigures the device and powers the
port off, and pulling the cable looks the same from here. The rule is
`UsbDriveActivity` in `main/include/usb_transfer_state.h`, free of ESP and
TinyUSB includes for its host test (`main/tests/test_usb_transfer_state.cpp`).

The MSC callbacks run on the TinyUSB task and touch only atomics; a 250 ms
`lv_timer` on the LVGL thread is the single reader. Nothing goes near the card
from the LVGL thread.

Exit is reachable by touch, by the encoder (the button joins `encoderTop_group`,
free because there is no launcher) and by the power-button click
(`ui_back_push`, so an open confirm dialog is cancelled first). It asks for
confirmation only in BUSY: "the computer may still be writing".

## Memory

| What | Where | When |
|---|---|---|
| `_mscd_epbuf` 2048 B + `_mscd_itf` 64 B | internal DRAM, static | **every profile**, transfer or not |
| `sdmmc_card_t` ~200 B | internal heap | transfer mode only |
| Three runs of 32 sectors, 16 kB each (DMA) | internal heap | transfer mode only |
| The `msc_card` task's stack, 4 kB | internal heap (DMA) | transfer mode only |

`CONFIG_TINYUSB_MSC_BUFSIZE=2048` (four sectors) is `CFG_TUD_MSC_EP_BUFSIZE`, a
static allocation inside the class driver — it costs its size in internal RAM
in every build, which is why it is not 8192: transfer mode takes its
buffers from the heap. The engines never start in this mode, so the
engine arena, which holds only what the engines ask for, takes no PSRAM.

## Measured (v2, a 2 GB card on the 4-bit bus at 40 MHz, Windows 11, behind a USB hub)

| | One card write a piece (before) | Runs |
|---|---|---|
| Read, a 4 MB file, uncached | 0.49 MB/s | 0.92-1.04 MB/s |
| Write, the same file, flushed | 0.20 MB/s | 0.77-0.83 MB/s |
| Read, 15 files of 20-120 kB | 0.27 MB/s | 0.41-0.47 MB/s |
| Write, the same files, each flushed | 0.17 MB/s | 0.43-0.51 MB/s |
| Read in order, no file system | - | 0.95-1.07 MB/s |
| Write in order, no file system | - | 0.78-0.84 MB/s |

USB full-speed bulk ends at 19 packets of 64 bytes a frame, 1.2 MB/s. Reads got
17 a frame on one day and 15 on the next, the same code on the same port, so
compare two images only within one session. Writes get 15, 17.07 ms for every 16 kB, whatever the transfer length
and with twice the receive FIFO, so it is the host's or the hub's schedule and
not the board; on top of that each 64 kB command waits 9.5 ms for the card. Around
each file Windows writes the directory and both FATs, four or more commands of
5-7 ms, which is what small files cost.

The same design on an ESP32-P4 (another board, high-speed USB, a 32 GB card on the
4-bit bus at 40 MHz, 1 MB unbuffered requests), to see it without that ceiling:

| Runs | Write | Read |
|---|---|---|
| 2 x 64 | 6.26 MB/s | 15.24 MB/s |
| 2 x 32 | 5.35 MB/s | 13.38 MB/s |
| none, 64 sectors a piece | 5.92 MB/s | 8.55 MB/s |
| none, 4 sectors a piece | 1.19 MB/s | 3.37 MB/s |

Reading ahead is worth 80 % there, writing while USB receives 6 %, and the
length of a card write most of all. A board that restarts out of this mode must
reset its USB controller first (`usb_otg_hw_reset()` in `main/main.cpp` does it
for the S3 only).

No difference on the S3: runs of 16 to 56 sectors, announcing the length to the card
(ACMD23), a second packet in the IN endpoint's FIFO.

The first version, on a 29.8 GB card on the 1-bit bus under Linux: 668 kB/s read
(`cp -r` of a 9.26 MB kit, cold), 495 kB/s write (`dd` 4 MB, `conv=fsync`).

`USB_MSC` reports the bus the card came up on
(`width= freq=`, kept at the mount, 0 0 without a card).

`unreadable=1` is a card that is in the slot and answers its commands but that
FatFs could not mount (`bsp_sdcard_unreadable()`: the mount ended in `ESP_FAIL`,
where an empty slot ends in a timeout). It is what a card over 32 GB is out of
the box, exFAT, in a build without `CROSSPAD_SD_EXFAT`. `card=` stays 0, a toast
says "Card not readable: format it as FAT32" once per insertion, and the
Firmware app and the kit list say the same where they said there was no card.
A card with a bad contact can answer and still fail the mount, so the text does
not name exFAT, and such a mount is still retried slower and on 1 bit before the
card is called unreadable (host test `main/tests/test_sd_mount.cpp`).

## Traps

| Trap | What you see | Why |
|---|---|---|
| `udisksctl power-off` takes the whole board off USB | every CDC verb "no reply", `usb_mode=unknown`, the STM bridge VCP still there | that call removes the *USB device*, not just the drive — the CDC port goes with it. `crosspad-hil console --reset` (DTR/RTS on the STM bridge) reboots the ESP and it re-enumerates. Eject properly instead: `gdbus call --system --dest org.freedesktop.UDisks2 --object-path /org/freedesktop/UDisks2/drives/CrossPad_SD_Card_<mac> --method org.freedesktop.UDisks2.Drive.Eject "{}"` — that is a SCSI START STOP UNIT and the board stays on USB |
| `bench.py check` says the profile is `default` while the card is on the host | crosspad-hil names the profile after the ports that enumerate, and this one keeps its CDC | `check` asks `USB_MSC` as well and reports `usb transfer mode` separately |
| `crosspad-hil cdc USB_MSC` refuses with `UNKNOWN_VERB` | `USB_MSC is not in knowledge/cdc.yaml` | the verb is not in the crosspad-hil catalog yet; pass `--expect USB_MSC:` (or `--expect OK` for the setters) |
| Scenarios fail as bench problems | no kit, no engine, `KIT_STATUS current=-1` | that is the mode working as designed; `bench.py ready` leaves it |

## Not in scope

Live switching without a reboot; any path over BLE or SysEx; writing to the card
from the firmware while the host owns it; formatting, partitioning or repairing
the card; a kit-index refresh short of the reboot that leaving the mode already
performs. macOS is untested.
