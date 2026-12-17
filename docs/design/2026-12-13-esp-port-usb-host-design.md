# USB host on the ESP port (PCB r21)

## Intent

The board is powered from its STM USB-C port (a PC or a charger). The ESP port
then powers a device and the ESP32-S3 acts as its USB host. Two kinds of device
must work there:

- **another CrossPad** (plugged in by its ESP port): audio both ways, MIDI both
  ways, and CDC to its command line;
- **USB-C digital headphones with a microphone** (a class-compliant headset):
  the board's mix to the headphones, the microphone into the board.

The PC on the STM port keeps what it has today: the STM's CDC (the ESP's UART
console) and the STM's MIDI, both of which reach the ESP over the UART. The board's own
verbs reach it from the PC as SysEx `0x1F` over that MIDI (`hil_control_handle_cdc`
already serves them there).

## Goals, non-goals

- Goals: power passthrough STM port → ESP port; the ESP switches its one USB
  controller from device to host when a device is attached there and back when
  it leaves; host classes MIDI, CDC-ACM, audio (UAC1 and UAC2); the other
  CrossPad follows this board's clock (the peer transport, as on the STM port).
- Non-goals: the ESP being a USB device to the PC while it hosts (one
  controller); battery-powered OTG (rev 2.1 cannot, see
  vault `r21-otg-boost-on-pmid-not-vbus`); rev 2.0 boards (no eFuses).
- Later (owner, 2026-12-13): a hub on the ESP port (several devices at once,
  e.g. a headset and a controller). TinyUSB host has a hub driver
  (`CFG_TUH_HUB`); nothing in this design may assume one device per port where
  that would block it (class drivers keyed by device address, not a singleton).
- Anti-goal: a device on the ESP port must never take power from the board when
  no source sits on the STM port, and a source on the ESP port (a PC there) must
  never be fought: the ESP stays a device then, exactly as today.

## Decisions taken with the owner (2026-12-13)

- Audio both directions.
- CDC: both the PC ↔ board link through the STM and a real CDC host link to the
  other CrossPad.
- The other CrossPad cannot show UAC2 + MIDI + CDC at once (the S3 has 5 IN
  endpoints with EP0; the audio profile fills them). **Profile switching**: it
  stays in its audio profile (MIDI + UAC2); when CDC is needed the host switches
  it to the CDC profile over SysEx, audio pauses for that time, and it goes back
  to audio afterwards.
- The host stack is TinyUSB (owner's pick).

## Approaches considered for the host stack

1. **TinyUSB from upstream master, pinned and vendored (chosen after the
   spike).** Master has the DWC2 host fixes 0.19 lacks and an audio host class
   (`audio_host.c`, UAC1 + UAC2: capture and playback FIFOs, async feedback,
   volume and mute), beside `midi_host` and `cdc_host`. Device and host from one
   library, role chosen at run time. Vendored as `components/tinyusb` (a local
   `tinyusb` component replaces the managed one; esp_tinyusb follows it).
2. TinyUSB 0.19 (today's pin) with our own audio class driver. Ruled out by
   the spike: the 0.19 DWC2 host stops an ISO IN stream after 11 to 113
   packets in slave mode, and asserts on the request queue in DMA mode; the
   fixes are a rewrite (hcd_dwc2.c 1155 -> 3921 lines), not a patch.
3. ESP-IDF `usb_host` + espressif `usb_host_uac` / `usb_host_cdc_acm`.
   `usb_host_uac` supports UAC 1.0 only (the other CrossPad is UAC2) and
   there is no MIDI host: two stacks on one controller for less coverage.
4. The STM hosts audio: full-speed, 2 kB of PMA, a UART to the ESP; audio does
   not fit through it.

### Spike results (2026-12-13, CP0051 r2.1 hosting CP0048 r2.0)

- Role switch device -> host on TinyUSB 0.19 inside the firmware: works;
  enumeration, CDC both ways (`APP_VERSIONS` answered), MIDI host mounted, the
  other CrossPad switched to its audio profile over CDC (`USB_AUDIO`).
- Passthrough STM port -> ESP port (eFuse gate forced over SWD): 4.78 V on the
  ESP port.
- ISO on 0.19: stalls (above). ISO on master (standalone host app, DMA, the
  upstream audio_host example): capture 1000 transfers/s, playback 1000/s,
  both at once 1000/1000, no failure, over three 5 s phases repeated.

### Cost of the upgrade

The device side moves to master as well. 0.21 removed
`CFG_TUD_AUDIO_ENABLE_FEEDBACK_FORMAT_CORRECTION`, which macOS needs for the
full-speed UAC2 feedback (main/CMakeLists.txt stops the build without it). The
first task of the work is therefore the device side on master, proven against
Linux, macOS and Windows hosts before anything else changes.

## Design

### STM (CrossPad_STM32_r2, 1.29)

- Mirror of `stm_port.c` for the ESP socket (UCPD2 = PD port 1): while the STM
  port has a 5 V-class source and the ESP port has no VBUS, probe for a sink's Rd
  with Rp; debounce; passthrough STM port → ESP port through both eFuses (today
  `otg_start` refuses `CHG_OTG_ESP`); watch CC for detach; tear down.
- Tell the ESP: a register (state: idle / powered / detached, CC line) in the
  0x0B00 host block, plus a SysEx notice on attach/detach so the ESP does not
  poll. Reg map version bump in crosspad-core.
- Same limits as the STM-port passthrough: 5 V class only, ILM current limit,
  stop on USB_FLT, on the source leaving, on sleep.

### ESP role switch (platform-idf)

- `usb_config_manager` gets a host role besides its device profiles: on the
  STM's "powered" notice it stops the device stack the way a profile switch
  does today, then starts TinyUSB host on the same rhport; on "detached" it
  stops the host and reinstalls the saved device profile.
- TinyUSB config: `CFG_TUH_ENABLED` alongside `CFG_TUD_ENABLED`; the host task
  runs `tuh_task()` where the device task ran `tud_task()`.
- `USB_HOST` verb: role, attached device (VID:PID, product), classes opened,
  per-stream counters.

### Host classes

- **MIDI** (`midi_host`): the device's MIDI IN is routed like a PC host's; the
  ESP's MIDI out stream (clock, Start/Stop, peer frames 0x27) goes to it. The
  other CrossPad then follows the clock with no change on its side.
- **CDC-ACM** (`cdc_host`): `PEER <verb>` on this board sends one line to the
  other CrossPad's command line and returns its reply. If the other CrossPad is in
  its audio profile, the host first asks it over SysEx for the CDC profile, waits
  for it to come back, runs the verb, and switches it back to audio after 10 s
  without a `PEER` verb (builder's call on the exact time).
- **Audio** (TinyUSB `audio_host`, UAC1 + UAC2): pick 16-bit PCM, stereo out
  and mono or stereo in, at the engine rate if offered, else 48 kHz
  (`tuh_audio_config_get` / `tuh_audio_configure`); `tuh_audio_start/stop`;
  the driver handles an async OUT's feedback (the other CrossPad has one; most
  headsets are adaptive or synchronous). Volume/mute through
  `tuh_audio_volume_set` / `tuh_audio_mute_set` when present.

### Audio into the mixer

- Out: the board's master mix → a ring → ISO OUT packets sized by the feedback
  (or the nominal rate).
- In: ISO IN → a ring → a mixer input, like the USB-from-PC input today.
- Two clocks (the device's and the board's): the existing level-steered
  resampler (`asrc_ppm`, audio-routing.md) takes up the drift; a headset at 48
  kHz against the 44.1 kHz engine needs the same resampler at a fixed 48/44.1
  ratio plus the steering.

## Order of work, each step proven on the bench

1. Done: spike (results above). Next: TinyUSB master vendored, device side
   proven on Linux/macOS/Windows (UAC2 feedback on macOS first).
2. STM 1.29: ESP-port probe and passthrough, the register and the notice.
3. ESP role switch device ↔ host, `USB_HOST`.
4. MIDI host + the peer clock.
5. CDC host + `PEER` + profile switching.
6. Audio host: the other CrossPad first (proven in the spike), then a headset.

## Left to the builder

- Exact register layout and SysEx id of the ESP-port notice.
- Ring sizes, the idle time before the other CrossPad goes back to audio.
- Which mixer input the device's microphone lands on and its default level.
- Docs: a new section in `docs/subsystems/usb-host-port.md` (the ESP port), rows
  in audio-routing.md; vault note for any trap found on the bench.
