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

1. **TinyUSB host for everything, own audio class driver (chosen).** TinyUSB
   0.19 has the DWC2 host (`hcd_dwc2.c`, ISO included), `midi_host`, `cdc_host`.
   Audio host is missing: written here as an application class driver
   (`usbh_app_driver_get_cb`) covering UAC1 and UAC2. One stack, device and host
   in the same library, role chosen at run time.
2. ESP-IDF `usb_host` + espressif `usb_host_uac` / `usb_host_cdc_acm`.
   `usb_host_uac` supports UAC 1.0 only, so the other CrossPad (UAC2) would still
   need our own driver, and there is no MIDI host: two stacks on one
   controller for less coverage.
3. A different board role (the STM hosts audio): the STM is full-speed with 2 kB
   of PMA and talks to the ESP over a UART; audio does not fit through it.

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
- **Audio** (own class driver, UAC1 + UAC2): parse the AudioStreaming
  alternates, pick 16-bit PCM, stereo out and mono or stereo in, at the engine
  rate if offered, else 48 kHz; set the rate (UAC1: endpoint SET_CUR; UAC2:
  clock source SET_CUR); open the ISO endpoints; honour an async OUT's feedback
  endpoint (the other CrossPad has one; most headsets are adaptive or
  synchronous and have none). Volume/mute through the feature unit when present.

### Audio into the mixer

- Out: the board's master mix → a ring → ISO OUT packets sized by the feedback
  (or the nominal rate).
- In: ISO IN → a ring → a mixer input, like the USB-from-PC input today.
- Two clocks (the device's and the board's): the existing level-steered
  resampler (`asrc_ppm`, audio-routing.md) takes up the drift; a headset at 48
  kHz against the 44.1 kHz engine needs the same resampler at a fixed 48/44.1
  ratio plus the steering.

## Order of work, each step proven on the bench

1. **Spike (throwaway):** TinyUSB host on the S3 enumerates the other CrossPad
   and a headset on the ESP port, with the board powered by hand (STM verb), and
   one ISO IN stream arrives. This is the risk gate for the TinyUSB choice.
2. STM 1.29: ESP-port probe and passthrough, the register and the notice.
3. ESP role switch device ↔ host, `USB_HOST`.
4. MIDI host + the peer clock.
5. CDC host + `PEER` + profile switching.
6. Audio host: headset first (simpler: no feedback), then the other CrossPad.

## Left to the builder

- Exact register layout and SysEx id of the ESP-port notice.
- Ring sizes, the idle time before the other CrossPad goes back to audio.
- Which mixer input the device's microphone lands on and its default level.
- Docs: a new section in `docs/subsystems/usb-host-port.md` (the ESP port), rows
  in audio-routing.md; vault note for any trap found on the bench.
