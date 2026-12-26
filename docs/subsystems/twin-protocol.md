# The board ↔ host protocol for the twins and the live stage

The CrossPad mirrors what it does to a program on the host over USB MIDI SysEx:

- the **web twin** ([crosspad-web-twin](https://github.com/CrossPad/crosspad-web-twin)):
  this firmware compiled to WebAssembly, fed the board's inputs in lockstep, so
  the page shows the board's screen without sending a pixel;
- the **desktop view** (`CrossPad --follow`,
  [crosspad-pc](https://github.com/CrossPad/crosspad-pc) `src/twin/`): the same
  in a window or on the whole monitor, on the simulator's own build of the
  shared code;
- **mucha's live stage** ([mucha](https://github.com/CrossPad/mucha)): a 3D
  CrossPad with a fly, driven by the same inputs plus the IMU.

This page is the one description of that protocol. The code is the authority
where they disagree. Fix this page in the same commit.

| Side | Code |
|---|---|
| Board | crosspad-gui `twin/` (`twin_mirror`, `twin_state`, `app_feed`, `state_feed`), crosspad-core `crosspad/live/`, `main/live_feed.cpp`, `main/motion_stream.cpp`, `main/companion_sysex.cpp`, the `TWIN_*` verbs in `main/hil_control.cpp` |
| Host | crosspad-web-twin `web/boardlink.js`, crosspad-pc `src/twin/` (`Lockstep.cpp` in both twins, `BoardLink.cpp` on the desktop), mucha `stage/live.js` |

## In short

The board mirrors its LVGL inputs (crosspad-gui `twin/twin_mirror.h`, SysEx `0x1F 09`) and
its IMU (`main/motion_stream.cpp`, `0x1F 0A`) to a host page while one keeps
asking (`TWIN 1` / `MOTION 1` notifies): the web twin (this firmware in
WebAssembly, crosspad-web-twin) and mucha's live stage. **A twin is only right
when built from the sources the board was flashed from**: `TWIN_HELLO` answers
the protocol (`twin_state.h kProtocol`) and the source id
(`tools/twin_source_id.cmake`, run by both builds), and the twin compares.
Changing `twin_state.h` means a reflash and a twin rebuild; a new `TWIN_STATE`
field goes at the end, within the 470-byte line.

**Nothing is held while no twin is attached.** The mirror's ring (256 events),
the host's and the apps' bytes and the frame buffers are one 12 kB PSRAM block, allocated by
the first `TWIN 1` and freed by the MIDI task's pump once the keepalive has
lapsed (6 s without `TWIN 1`). Until
then each input and each pump turn costs one `esp_timer_get_time()`.

## Versions: `TWIN_HELLO`

The twin is only right when it runs the sources the board was flashed from.
Two numbers say whether it does.

- **`proto`**: `twin_state::kProtocol` in crosspad-gui `twin/twin_state.h`. It goes
  up when a frame or a verb changes shape, so that the old reading is wrong.
  Additions do not count.
- **`src`**: the *source id*, 12 hex digits. It is a hash of the files that
  the board and the twin both compile into the screen. Both builds run
  `tools/twin_source_id.cmake` on every build:
  - the board's build bakes the id into the firmware;
  - crosspad-pc's build bakes it into the twin, against `CROSSPAD_FIRMWARE_DIR`.

  What goes into the hash:
  - the `crosspad-*` components, except `crosspad-platform-idf`, `crosspad-platform-base`, `crosspad-net` and `crosspad-fw`;
  - `main/app/settings` and `main/app/update`;
  - the fonts;
  - the LVGL version;
  - `apps.json`.

  Only code and build files are hashed, and the files themselves rather than
  git, so the same sources give the same id from any clone. Board-only code
  (drivers, the mirror itself) is not in the hash: changing it needs no new
  twin.

`TWIN_HELLO` (request) answers:

```
TWIN_HELLO proto=1 src=9984cd8cab64 ver=v1.1.0-rc1-63-g98ec582-dirty caps=state,files,input
```

`caps` names what this firmware can do beyond the inputs, separated by commas:
`state` = it sends the state sections (`0C`, below), `files` = it answers for
its card (`0E`, below), `input` = that computer may operate it (`0D`, below). A firmware from before them has no `caps`; the desktop
view then says what it cannot show.

The twin carries the same pair (`wasm_twin_hello()`: `proto=1 src=…`). On
every lock, `boardlink.js` compares the two: on the first one, after a reboot
and after a replug. The result goes to `onHello({ board, twin, match })` and
to `link.hello()`.

- **`match: false`**: the twin keeps running, and says so:
  - `twin.html` puts it in its status line;
  - mucha shows it in its panel;
  - the lockstep test exits 2.
- **`match: null`**: a firmware or a twin from before `TWIN_HELLO`; it cannot
  tell.

To see why two ids differ, run the script on both checkouts with
`-DDUMP=<file>` and diff the two dumps.

## Framing

Everything is `F0 7D 1F <sub> … F7`: 7D is the non-commercial manufacturer
id, 1F the companion channel.

| sub | Direction | What |
|---|---|---|
| `01` | host → board | request: an ASCII verb, answered with `02`…`03` |
| `02` / `03` | board → host | reply, in chunks of up to 200 bytes; `03` is the last. The text ends in `\r\n` |
| `04` | host → board | notify: a verb never answered, not even with an error |
| `05` | board → host | touch (legacy mirror, before lockstep): `st x_hi x_lo y_hi y_lo` |
| `06` | board → host | power button (legacy): `1` pressed, `0` released |
| `09` | board → host | lockstep frames (below) |
| `0B` | board → host | `01`: "show me on the computer"; sent once, without a keepalive. A running desktop CrossPad opens its view |
| `0A` | board → host | motion: IMU, its events, OTA progress (below) |
| `0C` | board → host | state sections: what no input decides (below) |
| `0D` | both ways | the computer's pointer, encoder, power button and pads; a refusal (below) |
| `0E` | both ways | the card: its files listed, read, and every change told (below) |

**Replies carry no id.** A host matches a reply to its request by sending one
request at a time, which `boardlink.request()` does.
- A reply that comes after the host gave up answers the next request.
  `TWIN_FW` therefore gets 7 s (the card scan); everything else gets 1.5 s.
- Two pages talking to one board at once cross each other's replies. Use one
  page per board, or close the other one.

**The mailbox holds one request.** A request that finds it busy gets
`ERR busy`; a notify that finds it busy is dropped. The keepalives (`TWIN`,
`MOTION`) are therefore handled on the MIDI task, outside the mailbox.

## Keepalives (notify `04`)

| Verb | Effect | Lapses |
|---|---|---|
| `TWIN 1` / `TWIN 0` | the board sends `09` lockstep frames | 6 s after the last `TWIN 1` |
| `MOTION 1` / `MOTION 0` | the board sends `0A` motion frames | 6 s after the last `MOTION 1` |

The host repeats them every 2 s. `0` stops at once. No host means no cost.

`STATE` (notify, handled on the MIDI task like the keepalives) asks for every
state section again. The host sends it when it missed one.

`DRAFT` (notify) asks for the edits of the open kit that are in no file yet. The
board writes them to `/crosspad/.live/kit.json`, which the host then sees on the
`0E` channel like any other file. Nothing happens for a kit without edits.

## `09`: lockstep frames

```
F0 7D 1F 09 <kind> <t3 t2 t1 t0> <payload> F7      t = lv_tick_get(), 4 x 7 bit
```

| kind | What | Payload |
|---|---|---|
| 0 | touch, one LVGL read | state, x hi, x lo, y hi, y lo |
| 1 | encoder, one LVGL read | state, diff + 64 |
| 2 | pad as it enters the PadManager | pad (0–15), velocity (0 = release) |
| 3 | power button, the resolved gesture | 0 click (back), 1 hold (quick settings) |
| 4 | a MIDI message from the USB host, as its handler got it | 8-bit bytes in 7-bit groups: one byte of high bits, then up to 7 low bytes |
| 5 | clock | nothing before this tick is still to come |
| 6 | lost | the board's ring (256 events) overflowed, or an input it will not mirror (below): resync |
| 8 | status | what the status bar and the host rows show that no input decides (`twin_mirror.h`) |

| 9 | an app's state | the number of pieces still to come, then bytes in 7-bit groups as in kind 4: in the first piece the app's name and a NUL, then the app's own format (crosspad-gui `twin/app_feed.h`) |

Kind 9 is for an app whose screen its inputs do not give: REPS judges hits by
the audio clock and reads its progress from the card, and a host may come in
the middle of a run. A feed with a piece missing is dropped whole; the app
sends its state again within a second. A host that does not know the kind skips
it. While an app's feed comes, the safety net leaves that app's widgets alone.

The twin never runs its LVGL past a tick the board has vouched for. Every
time-dependent decision (a long press, the kit list's acceleration) therefore
comes out the same.

Frames carry no sequence number, so a frame lost on USB is caught only by the
safety net below.

**A text prompt's keyboard is never mirrored.** A touch that starts while
the keyboard (the WiFi password) is up, and every encoder step or press on
it, goes out as a `6` lost frame instead of its coordinates or diff; the twin
resyncs from `TWIN_STATE`, which carries no text. `twin_mirror_text_entry_open()`
is the one check the touch mirror and the twin mirror share.

The pad frames are also the exact pad and velocity for the live stage. Note
numbers depend on the kit's note map.

## `0C`: state sections

```
F0 7D 1F 0C <section> <s1 s0> <t3 t2 t1 t0> <packed> F7
```

The inputs give the screen; they do not give where the song is, what the pads'
LEDs show or how far a freeze has got. Those come as **sections**, sent between
the lockstep frames while the `TWIN` keepalive lasts. A section is a whole
value, never a difference: the newest one is always enough.

| section | What | Sent |
|---|---|---|
| 1 | transport: the pattern's and the song's | when it changes other than by running on |
| 2 | the song: its name, its state, a revision | on a change |
| 3 | the kit: path, name, whether it has edits not saved, how far it is loaded | on a change |
| 4 | work: bounce, freeze per track, edits, the recorder | on a change |
| 5 | the 16 pad LEDs, as driven | on a change |
| 6 | meters: voices, CPU, levels, the status bar's columns | on a change |
| 7 | the device: firmware kit, versions, whether it has a top bar, USB profile, card | on a change |
| 8 | the place: the app in front, the page of the top bar and up to 170 bytes of the app's own (crosspad-gui `twin/place.h`) | on a change |
| 9 | the sockets: outputs with level and mute, inputs with source and gain, the microphone pairs | on a change |
| 10 | the apps the home screens and the MODE map offer, by commas | on a change |

- `s1 s0`: a counter over all sections, 2 × 7 bit. One missing, and the host
  asks for everything again (`STATE`).
- `packed`: bytes in 7-bit groups as in `09` kind 4. The first is the
  section's own version, numbers are little endian. The layouts are
  crosspad-core `src/live/LiveState.cpp`, compiled by both sides.
- A new field goes at the end of its section; a reader takes what it knows.
- The pace of each section is in crosspad-core `src/live/StateFeed.cpp`.
- Paths start at the card's root. What is in the files comes over `0E`.

**The place** is what a hand decided and the screen needs (a tab, a tool, the
song open), never what moves by itself. A host whose copy of the app is
elsewhere for a moment goes there; one that saw every input is there already.
What an app shows and neither inputs nor places give (the synths' sequencers,
the Mixer's and the Pad mixer's levels, REPS) is its own **feed**: a `09` frame
of kind 9 with the app's name and its bytes (crosspad-gui `twin/app_feed.h`),
decoded by the same app on the host, which refuses a message with one field out
of range.

Nothing is held while no computer follows: the feed's 2 kB are in PSRAM and go
with the keepalive.

## `0D`: operated from the computer

```
F0 7D 1F 0D <kind> <a> <b: 2 x 7 bit> <c: 2 x 7 bit> F7
```

One input a frame, 11 bytes, in the order they were made. The computer draws
nothing by itself: the board does what it was told, its mirror sends that back
(`09`), and the view replays it like a hand's.

| kind | From | a, b, c |
|---|---|---|
| `00` Alive | host | nothing new; what is held is still held |
| `01` Pointer | host | a: 0 up, 1 down, 2 move; b, c: x, y on the panel |
| `02` Turn | host | a: 64 + detents |
| `03` Push | host | a: the encoder's button, 1 down |
| `04` Power | host | a: 0 click, 1 hold |
| `05` Pad | host | a: pad; b: velocity, 0 lets go |
| `06` Pressure | host | a: pad; b: 0..255 |
| `11` Refused | board | a: 1 a question or a text for a hand on the board (told every second while it is up), 2 switched off in Settings |

- **What a hand on the board may do, the computer may do**, with two exceptions:
  it cannot answer the USB serial prompt, and it does nothing while a text field
  is open. Settings -> *Control from computer* turns all of it off. All three are
  one gate, `remote_input::refusal()` in crosspad-gui.
- **Nothing stays held.** While something is, the computer sends a frame at least
  every 150 ms; 500 ms without one, and the board lets go of it, without a click.
  It does so at the gate, too.
- A finger on the panel wins over the computer's pointer. Turns add up.
- Taken from USB alone, and only while the `TWIN` keepalive lasts. BLE has no way
  to it.
- A computer that may do this can also open Settings and change them, "Ask before
  USB serial" among them, as it could with the `ENC_*` verbs.
- The layout is crosspad-core `live/InputWire.hpp`; the board's side is
  crosspad-gui `twin/remote_input.h`, started in `main/live_feed.cpp`. Pads go
  through `hil_pad_inject()`, the power button through `power_button_inject()`.

## `0E`: the card

```
F0 7D 1F 0E <message> <id: 2 x 7 bit> <packed> F7
```

A computer that shows the board needs its kits, songs and samples. It reads them
here, and is told of every file written, renamed or removed, so that a kit made
on the board is in the computer's list in under a second. Nothing here writes to
the card: there is no message for it.

| message | From | Payload |
|---|---|---|
| `01` List | host | a folder, or nothing for the whole card. Answered with `11` ..., `13` |
| `02` Get | host | offset, length, path. Answered with `12` ..., `13` |
| `03` Check | host | a path. Answered with `13`: the size and CRC-32 of the whole file, so that a sample the computer has anyway is not sent |
| `11` Entries | board | a folder's path, then its files with size and time |
| `12` Data | board | an offset, then up to 206 bytes |
| `13` Done | board | status, size and time of the file, CRC-32 of the bytes sent |
| `14` Changed | board | written, removed, a folder came, or too many to tell; id 0 |

- The mirrored folders are `/SONGS` and `/crosspad`, without firmware packages,
  `Backup`, `.freeze`, `.bake`, `screen.bmp` and files half written (`.part`,
  `.tmp`, `.bak`). Any other path is refused.
- The layouts are crosspad-core `live/CardWire.hpp`; the board's side is
  `live/CardServer.hpp`, on the port in `main/card_feed.cpp`.
- **Changes are seen at FatFs** (`f_open`, `f_close`, `f_rename`, `f_unlink`
  wrapped at link time), so an app that writes a file has nothing to do for it.
  FatFs does not replace a file on a rename: the old one goes first. A host waits
  a moment before it believes a removal.
- **Order on the port.** The MIDI task sends files last, for at most 500 us a
  pass, as ready USB packets, and leaves 128 bytes of the FIFO free. The card is
  read by a task below everything that plays and draws.
- It works only while the `TWIN` keepalive lasts. Its 50 kB are in PSRAM and go
  with it; at rest there is the MIDI FIFO (1 kB) and the names of the files open
  for writing (PSRAM).

Measured on a board (PCB 2.1, 5555 files), view on Linux:

| | Stopped | A song plays |
|---|---|---|
| kit made in the Slicer, in the computer's list | 0.2-0.3 s | |
| recording of 490 kB, whole on the computer | 1.6 s | 1.8 s |
| rate, MIDI + CDC | 375 kB/s | |
| rate, MIDI + Audio while it records the USB sound | | 170 kB/s, small files among them |
| MIDI echo then, median / 95 % (without: 1.1 / 1.8 ms) | | 1.5 / 2.9 ms |

No underrun and no frame lost or damaged in any of it. The list of the whole
card takes 6 s; what is open on the board is fetched before it.

`/crosspad/help.md` is listed though it is not on the card: the Help text of
this firmware, which differs from the computer's.

## `0A`: motion

| kind | Frame | What |
|---|---|---|
| 0 | `F0 7D 1F 0A 00 <t3..t0> <8 × (hi lo)> F7` | an IMU sample, ~50 Hz |
| 1 | `F0 7D 1F 0A 01 <t3..t0> <ev lo> <ev hi> <d6d> F7` | what the IMU recognised (`bsp_imu_event_t` bits: tap, double tap, free fall, …) |
| 2 | `F0 7D 1F 0A 02 <t3..t0> <phase> <percent> F7` | an OTA over CDC: 1 receiving, 2 written (restarting), 3 failed. On every change, at most 10 a second |

- `t` is `esp_timer` milliseconds, 4 × 7 bit.
- A sample's eight values are 14 bit each, stored as `v + 8192`, high 7 bits
  first:
  - accel x, y, z in mg (the sensor's axes; it sits upside down under pad 1);
  - gyro x, y, z in dps × 4;
  - pitch and roll in degrees × 40 (the fused attitude).

## Request verbs the twin and the stage use

All of them are on the companion allowlist (`hil_control_companion_handle`)
and on CDC. **The twin and the motion stream are a USB host's:** over BLE MIDI
`TWIN`, `TWIN_*` and `MOTION` answer `ERR twin_usb_only`, over the WiFi remote
`ERR not_remote` -- a peer there must not switch the mirror on, and the frames
go out on USB MIDI only. `TWIN_FW L 0` starts one card scan at a time; while
one runs it answers `ERR TWIN_FW busy`.

| Verb | Reply |
|---|---|
| `TWIN_HELLO` | `TWIN_HELLO proto=<n> src=<id> ver=<app version> caps=<list>` (above) |
| `TWIN_STATE` | `TWIN_STATE tick=… app=… cfg=… hash=… geo=… ovl=… focus=… scroll=… lvl=… st=… ar=… sc=… host=… fwl=… song=… set=… ble=… imu=… ring=…`: the safety net (below) |
| `TWIN_SETTINGS <offset>` | `TWIN_SETTINGS <total> <offset> <text>`: the settings as NVS holds them, 400 bytes at a time |
| `TWIN_INFO P` / `C` / `<i>` | Settings → Info's board-only rows: the platform, the STM32 firmware, then row i of n |
| `TWIN_FW M` / `S 0` / `S 1` / `L <i>` | the Firmware app: mode, the two slots, row i of the card's library. `L 0` scans the card first, which takes up to 5 s |
| `LED_STATE` | the pad LEDs as driven, `bri=` the strip brightness |
| `PAD_NOTES` | `PADNOTES: 0:<note> 1:<note> …` (a kit redefines them) |
| `UI_STATE` | the running app (for a firmware without lockstep) |

## The safety net: `TWIN_STATE`

Every second, and at once when a `09` status frame arrives, the twin asks
`TWIN_STATE` and compares it with its own line (`wasm_twin_state()`). Both
sides build the screen part of the line with the same code
(`twin_state.h state_line()`):

- the object tree under the LCD root: classes, the hidden flag, child counts,
  never text;
- the encoder group's focus;
- scroll offsets;
- the overlay layer.

The fields:

| Field | What |
|---|---|
| `hash` | structure |
| `geo` | coordinates, compared only on a still screen |
| `ovl` | the overlay layer |
| `cfg` | the settings the screen is drawn from |
| `set` | a hash of all settings |
| `ring` | whether the focused object shows its ring (the encoder was used last, not a finger) |
| the rest | state that no input decides: levels, telemetry, audio route, the song open |

A difference that holds over two still checks with no input in between is put
right, in this order:
1. the settings (`TWIN_SETTINGS`);
2. the app;
3. the focus and scroll;
4. reopening.

The twin gives up after the same fix twice (`gaveUp` in `wasm_twin_stats()`).

**The line's budget is 470 bytes:** the companion reply holds 480, and the
line ends in `\r\n`. On a deep screen it has been close.
- New fields go at the end.
- Count the worst case before adding one.
- The board logs `TWIN_STATE cut at N bytes` when snprintf cut the line; the
  tail fields are then missing on that check.

## Changing the protocol

- **Additive and backward-compatible:** a new frame kind, a new verb, or a new
  field at the end of a line. A reader skips what it does not know. Do not
  bump `kProtocol`.
- **Anything else** (a payload reordered, a field's meaning changed): bump
  `kProtocol`, and update this page and both readers in the same change.
- A change to `twin_state.h` changes the source id. The board needs a reflash
  and the twin a rebuild.
