# TinyUSB, vendored

Upstream: https://github.com/hathach/tinyusb, commit
`b33303aed9e4110bbbffa01d434cfc2d744e3c2b` (master, 2026-12-13). MIT, see
`LICENSE`.

This component replaces the managed `espressif/tinyusb`. A project component
wins over a managed one of the same name, so `espressif/esp_tinyusb` builds
against this one. No `espressif/tinyusb` entry may come back in an
`idf_component.yml`: it would be shadowed without a word.

## Why master and not a release

The ESP-port USB host
([docs/design/2026-12-13-esp-port-usb-host-design.md](../../docs/design/2026-12-13-esp-port-usb-host-design.md))
needs isochronous IN on the S3's DWC2 host. 0.19's `hcd_dwc2.c` stops issuing
ISO IN tokens after 11 to 113 packets in slave mode and asserts in DMA mode.
Master's driver was rewritten, holds both directions, and ships `audio_host`
(UAC1 and UAC2).

## What is not upstream

- **Pruned:** `src/portable/` keeps only `synopsys/dwc2/` and
  `analog/max3421/hcd_max3421.h` (included by `host/usbh.h`). `src/CMakeLists.txt`
  and `src/tinyusb.mk` are upstream's own build files and are not used here.
- **The feedback patch** (`src/class/audio/audio_device.c`, `audiod_fb_send`,
  and its default in `audio_device.h`): with
  `CFG_TUD_AUDIO_ENABLE_FEEDBACK_FORMAT_CORRECTION=1` a full-speed UAC2
  feedback goes out as 10.14 in 3 bytes, like UAC1. Upstream removed that
  switch (7867fa6c7) and always sends 4-byte 16.16; macOS answers that with a
  babble error on every feedback packet and CoreAudio loses the stream.
  `main/CMakeLists.txt` refuses to configure when the patch is missing.
- **A host-side guard** (`src/portable/synopsys/dwc2/hcd_dwc2.c`, `hcd_edpt_open`):
  a periodic endpoint's `bInterval` is clamped (1..16 as an exponent, at least
  1 as a full-speed frame count). Upstream took it as given, so a device
  reporting 0 made a full-speed interrupt interval of 0 and a division by zero
  in `periodic_xfer_countdown`, which a plugged-in device could use to panic
  the board.
- **`tusb_teardown()`** (`src/tusb.h`): defined as `tusb_deinit(0)`, as
  Espressif's 0.19 did. `esp_tinyusb`'s `tinyusb_driver_uninstall()` calls it and
  takes it as a no-op where it is missing, so a USB profile switch left the
  stack initialised, the reinstall did nothing and the board stayed off the
  bus. `main/CMakeLists.txt` refuses to configure without it.

- **The host's feedback range** (`src/class/audio/audio_host.c`,
  `tuh_audio_configure` and `audioh_feedback_received`): a playback feedback
  value is taken anywhere within the nominal rate +-1 frame, as USB 2.0
  5.12.4.2 allows. Upstream took whole frames only (44..45 at 44.1 kHz) and
  dropped the rest; a device whose per-interval feedback scatters around
  44.1 lost its low values, the host kept the last high one and sent 44160
  frames a second to a device measuring 44100, whose ring overflowed.

- **The MIDI device's TX FIFO** (`src/class/midi/midi_device.c`): 1024 bytes
  instead of the 64 that `esp_tinyusb`'s `tusb_config.h` hard-codes, and
  `tud_midi_n_write_available()` says how much of it is free. The card channel
  (`main/card_feed.cpp`) fills it with ready USB packets: 418 kB/s, 49 with 64
  bytes. 4096 was no faster and delayed the notes behind it.
  `tud_midi_n_sent_bytes()` counts what the host took (`usb_sent=` in
  `PAD_STATS`).

- **The progress of a READ10/WRITE10** (`src/class/msc/msc_device.c`,
  `tud_msc_rdwr10_progress()`): the callbacks get one piece at a time and not
  the length of the command it belongs to. `main/msc_card_io.cpp` needs it to
  answer the host only once the card has taken the last piece.

- **The buffer of a READ10/WRITE10** (same file, `tud_msc_set_rdwr10_buffer()`):
  `CFG_TUD_MSC_EP_BUFSIZE` is static and costs its size in every profile, and
  the next piece could not be received while the card wrote this one out of it.
  Transfer mode gives the data stage a buffer of its own for every piece.
  Commands, replies and status stay in the driver's buffer.

- **DMA transfers longer than the packet counter**
  (`src/portable/synopsys/dwc2/dcd_dwc2.c`, `dma_next_chunk()`): the S3's core
  counts a transfer's packets in 7 bits (GHWCFG3), 127 packets or 8128 bytes at
  full speed. Upstream arms a longer transfer whole: it ends early on the wire,
  is reported complete, and the host waits for the rest. The patch splits it and
  arms the next chunk from the interrupt that ends the one before. Disabling or
  closing the endpoint drops the chunks left (`dma_drop_chunks()`).

## Moving the pin

1. Copy upstream `src/` over `src/`, prune it as above, re-apply the patches.
2. Update the commit here and the source list in `CMakeLists.txt`.
3. Prove the device profiles again on Linux, macOS and Windows (smoke,
   `usb_mode_cycle`, `audio_loopback`, `latency`, a long UAC stream), and the
   host role against another CrossPad (SysEx `1B 04`, its loopback test).
