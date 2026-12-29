# MIDI Clock

CrossPad keeps one MIDI clock for everything plugged into it. Design:
[../design/2026-09-23-midi-clock-hub-design.md](../design/2026-09-23-midi-clock-hub-design.md).

## In short

`main/midi_clock.cpp` over core's `MidiClock`: follows a USB host's 24-PPQN clock
(tempo from a 4-beat fit, click transport from FA/FB/FC), hands back to the
metronome's tempo after 1 s without host traffic and then generates the clock
itself (`esp_timer`, drift-free). Every tick and transport byte goes to BLE MIDI
(with a peer) and the STM, never back to the host. While the host drives, the
transport bar's BPM field refuses edits with a toast and the Sequencer's Tempo
panel reads `HOST CLOCK`. `CLOCK_STATUS` over CDC;
`crosspad-hil run midi_clock`. The clock reaches TRS MIDI OUT (STM 1.14) and, on
PCB r21 (STM 1.28), a device on the STM's USB port; a second CrossPad there follows
it and sends its tempo edits and PLAY/STOP back (Two CrossPads, below).

## What it does

- **Follows the USB host.** 0xF8 at 24 PPQN from the DAW sets the tempo: the
  least-squares slope over the last four beats (a one-beat mean is up to 0.6 %
  off at 174 BPM under ±1 ms of USB jitter; the slope stays under 0.05 %). A gap
  over 250 ms between ticks starts the window over, so stop → new tempo → play
  locks at once.
- **Source setting** (Settings → MIDI → Clock source, core `midiClockSource` /
  `midiClockFallback`, kept across firmware switches). AUTO follows the USB host
  only, as before the setting; INTERNAL ignores every host; USB, MIDI IN and BLE
  follow that one port. MIDI IN is the STM's UART stream (TRS IN, and the device
  on the r21 STM port), so choosing it also turns on the STM route
  `MIDI -> CrossPad` (`Midi2ESP`), which is off by default; BLE is the realtime
  bytes of the BLE MIDI parser (`EspBleMidi::setRealTimeHandler`). A byte from
  BLE is not sent back to BLE, a byte from MIDI IN not back to the STM. The
  fallback (default 1 s, or NEVER) is how long a quiet host is waited for before
  the generator takes over; with NEVER the clock waits (`src=wait`, not
  running) until the host returns. A change of source while the transport runs
  stops it and sends 0xFC, so nothing downstream keeps playing on a clock that
  is gone. The setting is applied from the clock's own timer, within 20 ms.
- **Transport drives the click.** 0xFA starts the metronome in phase, 0xFB
  resumes it, 0xFC stops it.
- **Hands back after 1 s** without anything from the host (tick or transport),
  keeping the last host tempo; from then on the device generates the clock
  itself from the metronome's BPM. After a Start the host keeps the clock up to
  8 s before its first tick (count-in). A Start clears the tempo window, and the
  250 ms restart gap is measured between ticks only.
- **The device's own click** (Sampler/sequencer start and stop) reaches the clock
  through `MetronomeNode`'s transport hook: FA and tick 0 go out on the click's
  first beat and the generator counts from there.
- **Generator.** One `esp_timer`: tick *n* due at `t0 + n·period`, never
  relative to the previous tick, so timer latency never becomes drift; a stall
  longer than a period restarts the count instead of bursting. Continuous while
  internal; the device's own click start/stop sends 0xFA/0xFC.
- **Fan-out.** Every tick and transport byte, forwarded or generated, goes to
  BLE MIDI (only with a peer; every BLE message is stamped when queued, so
  timestamps never run backwards inside a packet) and to the STM over UART
  through `stm32_uart_send()`, which stays off the wire while the STM updater
  owns it. Never back to the USB host (both transports keep thru off).
- **UI.** The host tempo is written to the metronome directly, not through the
  sequencer, so it never dirties `sequences.json` or the kit. While the host drives
  (`transportSetTempoFromHost()`), the shared transport bar's BPM field does
  not open for editing and shows the toast `Tempo follows the host's MIDI
  clock` (crosspad-gui `transport_bar.cpp`); the Sequencer's Tempo panel is
  titled `HOST CLOCK` and its BPM value, −/+ and TAP leave the tempo alone
  (`tempo_from_host()`, `seq_editor.cpp`). The Sampler has no tempo field of its own. A tempo set
  some other way lasts one tick at most: the clock re-asserts the host tempo
  on the metronome every tick, and repeats the host state once a second so a
  panel opened mid-song is current.

## Two CrossPads

On PCB r21 the STM's USB port hosts a device (STM 1.28), and the STM hands
that device the ESP's clock, Start/Continue/Stop and the peer-transport frames
(`CROSSPAD_CMD_PEER_TRANSPORT`, `F0 7D 27 what hi7 lo7 F7`). With a second
CrossPad plugged in there:

- **The leader** is the board on its own clock (no host of its own driving
  it). It sends `CROSSPAD_PEER_LEADER` with its BPM once a second.
- **The follower** follows the leader's clock like any host's. While the
  announcements keep coming (2.5 s without one ends it) it registers core's
  transport request sink: its transport bar's BPM field takes edits again and
  sends them to the leader as `CROSSPAD_PEER_TEMPO` (BPM x 10) instead of moving
  its own clock, and PLAY/STOP act on the follower and go to the leader too
  (`CROSSPAD_PEER_PLAY` / `_STOP`). The requests leave from the USB MIDI loop,
  the only USB MIDI writer.
- **The leader** applies a request on the LVGL thread
  (`transportSetTempo` per request and one `transportCommitTempo` 600 ms after
  the last, as a local edit commits when it ends: a commit re-measures an open
  song and stops one that is playing, as editing the tempo on the leader does;
  `transportPlay` only when stopped, `transportStop` only when not) and ignores requests while it
  follows a clock of its own. Its FA/FC then reach the follower, which starts
  or stops its own transport on them; with a DAW as the host, FA/FC move only
  the click, as before.
- `CLOCK_STATUS` ends with `peer_leader=1` on a follower that hears a leader.

With the STM routing `MIDI2USB` on and a cable from TRS OUT to TRS IN (a loop
test), the hosted device gets every tick twice -- once from the ESP, once from
the jack -- and a CrossPad there reads double the tempo.

## Numbers (board r20, 23.09.2026)

| Measurement | Value |
|---|---|
| Host 90 / 120 / 174 BPM → board | 90.00 / 120.00–120.01 / 174.00–174.01 |
| Hand-back after the host's last byte | 1.00–1.40 s bracket (each status read is ~0.2 s) |
| Generator lateness, steady (launcher, Sampler open) | 17–27 µs |
| Generator lateness, launcher rebuild / app churn | 0.65 ms / 1.2 ms once |
| Audio | `rt_glitch` PASS, smoke PASS with the clock running |

## Interfaces

- Core: `crosspad/midi/MidiClock.hpp` (portable, Catch2 `[midiclock]`); the
  setting UI is crosspad-gui's `settings_ui_midi.cpp`.
- ESP: `main/midi_clock.cpp` (`midi_clock_init()` after `bsp_stm32_init()` — earlier
  the generator wrote to a UART with no driver), handlers in `main/midiCallbacks.cpp`.
- CDC: `CLOCK_STATUS [RESET]` → `CLOCK: src=host|wait|int bpm running ticks_in
  ticks_out last_gap_us max_jitter_us max_late_us restarts peer_leader mode
  fallback_ms port` (`mode=auto|int|usb|midiin|ble`, `fallback_ms=-1` for NEVER,
  `port` the last port that drove it).
- HIL: `crosspad-hil run midi_clock [--bpms 90,120,174 --beats 16]`.

## Limits

- The click follows the host tempo within 0.02 BPM; it is not phase-locked to
  the host's beats (~0.08 beat of drift per 4 minutes at 90 BPM).
- The clock reaches TRS MIDI OUT (STM 1.14, `ESP2Midi`,
  [trs-midi.md](trs-midi.md)) and the device the STM hosts (r21), not the STM's
  USB MIDI port in device mode.
