# Audio Routing (USB Audio capture path)

> Source of truth for this subsystem. `CLAUDE.md` holds one pointer row for it; when behaviour changes, update this file.

## In short

**MIDI+UAC2 is the default USB profile** (`usbAudioEnabled`, fallback `true` in
`CrosspadSettings::load()` — the constructor's value never reaches a boot). It
carries no CDC endpoint, so a board that has never been switched has no console,
no OTA and no `fs_transfer`: control goes over SysEx on USB MIDI
(`crosspad-hil usb-mode set default`, or `bench.py ready`). Every way of
switching now persists the choice — the Settings dropdown, the CDC command and
the SysEx one all write `usbAudioEnabled` — so a development board stays on CDC across
reboots and `factory_provision.py` flips to CDC for its checks and back to audio
before it logs a serial.

`main/audio_route_control.{h,cpp}` is the one implementation behind the GUI
(Settings → USB), SysEx `F0 7D 1D …` and CDC `AUDIO_*`. Presets name real signal
paths: `MICS` = codec0 LINE2, `LINE_IN` = codec1 LINE2, `SPEAKER_BUS` /
`HEADPHONE_BUS` = LINE1 on codec 0/1 (DAC→ADC loop), `MIX` = both codecs'
LINE2 summed in the USB bridge (`mic_src 2`; a 4-channel UAC2 stream does not
fit the S3's USB FIFO beside MIDI — TinyUSB refuses it). **Every boot records
the Mixer's USB bus** (`SAMPLER`): ROUTE decides what a host gets; the ADC
presets are for testing and last until the next boot.
**The RT task is the only I2S writer and reader, also in the USB-audio
profile**: host playback enters the mixer as the "USB" channel and capture is a
tap in the render (`UsbAudioPort`), the UAC tasks only move bytes between
TinyUSB's FIFOs and two rings. The feedback endpoint is CPU cycles between host
SOFs, and the render takes the host's frames through a resampler steered by
the ring's level (`UAC_STATS asrc_ppm`).
**Both are shaped per host computer, found by itself**
(`main/usb_host_profile.cpp`: Auto reads the first string request after a bus
reset through a `--wrap` of TinyUSB's `dcd_event_handler`; Linux asks for 255
bytes, macOS for 2. Settings -> USB host, `USB_HOST AUTO|MAC|LINUX`,
`USB_ENUM`, NVS `cfg_usb/mode`; Linux until placed):
Linux a feedback over 128 SOFs and ±1000 ppm, macOS a feedback per interval
(a steady one made macOS fill its own stream with silence after minutes,
`UAC_FLOW zh`) and ±5000 ppm. **TinyUSB is the vendored `components/tinyusb`**
(upstream master, pinned in its README.md, which also lists the CrossPad
patches): on full speed it sends the UAC2 feedback as 10.14 in 3 bytes, because
macOS answers upstream's 4-byte 16.16 with a babble error on every packet and
loses the stream; `main/CMakeLists.txt` refuses to configure without the patch.
**The USB
interrupt runs on core 1** (`CONFIG_TINYUSB_INIT_IN_DEFAULT_TASK=y`): on core
0 a PSRAM heap walk (`heap_caps_get_largest_free_block`, the status bar's
`BLK`, 1.3-1.6 ms with interrupts off) made the DWC2 arm the wrong frame
parity and drop ~2 speaker packets a second (`UAC_PKT skip`, `UAC_LATE`). A DAW
monitoring its input while the preset is a DAC→ADC bus closes an analog loop
that rails on codec 1 — that is a host-side loop, not a firmware fault.
Adding a preset = enum entry + `k_presets` row + `kRoutePresetOptions` entry, in
step. **An input the mixer sends anywhere (the Mixer's MONITOR: `Out 1/2` =
phones and speakers, `Out 3/4` = line out) holds its codec's ADC on its input over the preset**
(`audio_route_claim_adc`, the Recorder claims the same way), and an IN channel
on the DAC loop is silent, so no send can feed back. **Three inputs, two ADCs:**
Mic = codec 0 LINE2, Line 1/2 = codec 1 LINE2, Line 3/4 = LINE1 of both codecs,
the jack codec 1's LOUT1/ROUT1 also drive (the DAC loop); the Mixer's IN pair
(`IInputPairs`, `InputPairPort.cpp`, `IN_PAIR`) picks two, and a pair with Line
3/4 powers that loop pair down **and puts it in hi-Z** (VROI) -- a driver left
on is a ~3 kHz low-pass for the source and a feedback path -- and refuses the
bus presets. **Each physical output has its own
hardware level** (`IOutputLevels`, `OutputLevelsPort.cpp`): codec 0 LOUT1/ROUT1
= the speakers, LOUT2/ROUT2 = the Out 1/2 jack, codec 1 LOUT2/ROUT2 = Out 3/4; a bus with
such outputs plays at unity in the mixer and OUT shows a row per output. The
DAC's digital floor at 0 % waits until both pairs of a codec are at 0 -- the
loop pair (codec 1 LOUT1/ROUT1) does not count, so Out 3/4 at 0 % or muted is
off.

Code:

- Audio routing / USB capture: `main/audio_route_control.{h,cpp}`

## In detail

`main/audio_route_control.{h,cpp}` owns which codec input the USB host records
and where each codec sends its output. Three callers, one implementation — a
GUI change and a HIL script land in exactly the same state:

```c
bool audio_route_set_capture_codec(uint8_t codec);          /* 0|1 */
bool audio_route_set_adc_input(uint8_t codec, uint8_t in);  /* 0=DIFF 1=LINE1 2=LINE2 */
bool audio_route_set_dac_output(uint8_t codec, uint8_t out);/* 1=LINE1 2=LINE2 3=ALL */
bool audio_route_set_volume(uint8_t codec, uint8_t vol);    /* 0..100 */
bool audio_route_set_mute(uint8_t codec, uint8_t mute);
void audio_route_get_state(audio_route_state_t *out);
bool audio_route_apply_preset(audio_route_preset_t preset);
audio_route_preset_t audio_route_get_preset(void);
```

Presets name signal paths this PCB actually has (measured — the same map is
`PRESETS` in `crosspad_hil/capture.py`, which is what the HIL side records
through): `MICS` = codec0 LINE2 (built-in mics),
`LINE_IN` = codec1 LINE2 (jack), `SPEAKER_BUS` / `HEADPHONE_BUS` = LINE1 on
codec 0/1 (the DAC→ADC loop; codec1 is unity with the better SNR).
`MIX` = both codecs on LINE2, summed sample by sample in the USB bridge
(`mic_src 2`, `AUDIO_ROUTE_CAPTURE_MIX`) — the stream stays stereo because the
ESP32-S3 USB FIFO cannot carry a four-channel isochronous IN endpoint beside
MIDI and the feedback endpoint (TinyUSB refuses the configuration). `CUSTOM` (0x7F) is reported, never applied.

- **UI:** Settings → USB, its own top-level category (`cat_build_usb` in
  `settings_ui.cpp`), gated on `usbAudioSupported()`. Its first row is the
  profile itself — "MIDI + Serial" / "MIDI + Audio" — so switching to
  UAC2 needs no SysEx. Routing follows underneath;
  `IGuiPlatform::audioRoute*` keeps crosspad-gui portable, and boards that
  cannot switch leave `audioRouteSupported()` false so those rows disappear.
- **What a host records is the Mixer's USB bus** (`SAMPLER`, `mic_src 3`):
  every boot applies it in `AudioControl_Setup()` — the only point where the
  codecs exist, since `AudioTasks_Start()` initializes them from inside the RT
  task — so the Mixer's ROUTE decides what goes to USB, the inputs included
  (an input sent to USB holds its ADC like any send, `InputMonitorPort`).
  The ADC preset is not persisted, so a board never records the mics while
  ROUTE sends the Sampler to USB. The ADC presets stay for the bench — SysEx, CDC and Settings → USB's
  advanced rows ("Recording Source") — and last until the next boot.
- **Off-device:** SysEx `F0 7D 1D …` works in both USB profiles; CDC `AUDIO_*`
  only in the CDC one (USB-audio mode, which is the default profile, has no
  CDC). Switching profiles persists, whichever way it is done — Settings
  dropdown, CDC `USB_DEFAULT`/`USB_AUDIO`, or the SysEx mode byte.

**Adding a preset** means: enum entry before `_COUNT`, a row in `k_presets`,
and one more option in `kRoutePresetOptions` (crosspad-gui
`settings_ui_audio.cpp`), before the trailing "Custom" — the UI's "Custom"
index is derived from the option count (crosspad-gui 2.13.1; a hard-coded 6
before it), so the three must stay in step.

## The USB audio port: one I2S writer, one I2S reader

The RT task is the only writer of both I2S TX channels and the only reader of
I2S RX, in every profile. Two writers on one DMA ring interleave their blocks
(full-scale garbage on the DAC→ADC bus), and a UAC task deleted
mid-`i2s_channel_write` on a profile switch leaves the channel mutex taken, so
`usb_audio_bridge_deinit()` hangs in `i2s_channel_disable()`.

The port (`components/crosspad-platform-idf/UsbAudioPort.{hpp,cpp}`,
`usb_audio_port.h`): the UAC tasks only copy between TinyUSB's FIFOs and two
lock-free rings. **Host → board** is `UsbPlaybackInput`, an `IAudioInput`
behind the mixer channel **"USB"** (routed to both codecs like the sampler),
so host audio and the pads meet on the bus and the RT task is the only TX
writer. **Board → host** is a capture tap at the end of
`IdfAudioModule::processMixer()`: the RT task reads the codec(s) the preset
needs, one block per render, and feeds the capture ring; the UAC mic task
takes one interval from it and zero-fills a cold start. The mixer is not
parked in the audio profile, nor during a profile switch: the I2S channels and
both codecs run 16-bit stereo at MCLK x256 in every profile, so the bridge
starts and stops only the port's rings, and pads, sequencer and line-in keep
playing while USB re-enumerates.
`IdfI2sInput` is suppressed exactly while the port is active, so the tap is
the sole RX reader.

**A codec's RX queue is centred when its reading starts.** The driver's
queue holds `desc_num − 1` = 5 buffers. Nobody reads an idle codec, so its
queue is full, and reading one block per pass keeps it full: RX and the
render share one BCLK, so the level never moves by itself. Measured on
2026-12-16, a stream ran at 4–5 of 5. That is about 6 ms of extra capture
latency and no slack: a render one buffer late made the driver drop its
oldest buffer (`on_recv_q_ovf`), a 64-frame cut in what the host records,
−1.31 rad on a 1234.5 Hz tone. `read_codec_block()` now treats a codec not
read in the previous pass as a read starting over. It empties the queue, then
returns nothing for a few passes until the queue stands at a block plus half
of the rest (2 of 5 at 64 frames). After the fix a stream ran at 2–4 with no
overflow; this costs the capture 2–3 blocks of silence at its start.

**Leaving a profile stops TinyUSB first.** `usb_config_manager_set_mode()`
tears down in this order: MIDI writes blocked; `tinyusb_stop_delivery()`
(`tud_disconnect()`, then a function queued to the TinyUSB task parks it
outside every callback and says so; the wait is bounded at 1 s and logs a
warning past it); then what the callbacks use -- `uac_device_deinit()` and
`usb_audio_bridge_deinit()` in the audio profile, `tusb_cdc_acm_deinit()` in
the CDC one; `tinyusb_driver_uninstall()` last. esp_tinyusb deletes its task
wherever it is, and a deleted task keeps every lock it held: deleted inside a
log line (UART0 has no driver, a line is a 4-18 ms busy wait with the console
lock held) it leaves the console lock taken, and the next log line of the task
doing the switch never returns -- the board stays on USB, answers nothing, and
the console ends mid-switch with no panic. Parked, the task holds nothing.
The UAC callbacks that run in the TinyUSB task (`tud_audio_set_itf_cb`,
`tud_audio_set_itf_close_EP_cb`, the entity requests,
`tud_audio_feedback_params_cb`) and the ones in its interrupt use the device
inside `s_mux` only, and `uac_device_init()` shows them the device once both
UAC tasks exist: a request that arrives while the device is being built or
taken down is stalled, never answered from a half-built or freed one.

**The speaker task takes only what the ring can hold.**
`uac_device_config_t::output_space_cb` (in the local `usb_device_uac`
component) tells the speaker task how much it may take;
`usb_audio_output_space_cb()` answers with what would bring the ring to half
full, and the rest stays in the FIFO (`refused=` counts what was not taken).
Draining the FIFO unconditionally overflows the ring (a 440 Hz tone came back
at 449 Hz); with the limit, `refused=0` and the returned tone at 440.0 Hz to
0.1 Hz, no clipping, no holes. The task reads again while chunks are waiting,
so a late wake-up does not leave the second chunk in the FIFO. Rings are
64 ms; playback starts after 16 ms of prefill and re-primes after an underrun
instead of chasing the host block by block, and what the host sent during
that silence is dropped as it arrives, so an underrun does not leave its
length behind as latency. The render writes the capture ring only while the
host has the mic stream open (`uac_device_config_t::input_open_cb`); the mic
task is the ring's only reader and starts it over on open, after a short read
(`cap_under`) and after an overflow (`cap_drop`, only real losses with the mic
open): one interval plus three blocks are kept, so a take is 4.4-9.4 ms behind
the render in every session instead of whatever the ring held when the host
opened the stream (1.5-58 ms).

**The feedback is CPU cycles between host SOFs and nothing else**
(`tud_audio_feedback_interval_isr`, `usb_device_uac.c`). The host runs OUT and
IN on one clock, so the feedback must never leave the board's clock -- not
even to refill the ring after a stall (a level trim towards the prefill, a PI
loop, leaves the two streams apart for good). macOS logs `Streams wrapping on
different frames (off by more than 2)` about once a second with this device
whether or not anything is wrong -- it is not the measure of this.

How the cycles become a feedback value depends on the host (table below):

- **Linux takes the last value it polled as it is.** A single interval
  carries the SOF interrupt's own entry latency, a few us against a 1 ms
  frame: one read +5800 ppm (44357 Hz) while the I2S ran at 44100.00 Hz
  against the crystal (`SD_BENCH I2S`), Linux played at 44079 Hz
  (`Momentary freq` in `/proc/asound/card*/stream0`) and the ring drained into
  an underrun -- 16 ms of silence on the USB channel -- every 4-7 s. Counted
  over the last 128 SOF interrupts (`kFbWindow`) the feedback reads
  44104.5 Hz, the host at 44101.
- **macOS averages the per-interval values itself.** Their intervals
  telescope, so their sum is exact. Fed the windowed value, macOS began after
  75-270 s of playback to fill its own stream with silence: 2-3 ms gaps every
  ~12 ms that grew to the whole signal, seen on the board only as `zh` (the
  zeros came in the host's packets) -- 5 of 6 runs of 3-5 min with the
  window, 0 of 2 runs of 5 min per interval. The feedback also starts from
  the nominal rate at every stream open (`tud_audio_set_itf_cb`) rather than
  from a stamp taken before the pause.

**A resampler in the render takes up the host's rounding.** What is left --
the host's own rounding, 100-700 ppm on Linux and not constant; on macOS
-100 to -1800 ppm, wandering over tens of seconds, while the capture stream
it could clock by ran at 44098-44103 Hz -- no feedback can remove without
leaving the IN stream's clock, so the render takes the host's frames at
1 +- 1000 ppm (Linux) or 1 +- 5000 ppm (macOS) of their rate, steered by the
ring's level (`UsbPlaybackInput::read`: Catmull-Rom, 32.32 phase, a P loop on
the level smoothed over 1 s; ~11 s time constant at 2 ppm a frame, ~3.8 s at
6 ppm a frame). The ring then holds 450-800 frames for minutes (394-868 on
macOS), 0 underruns; at +-1000 ppm on macOS the ratio sat on its limit and the
ring ran dry (9 underruns in two minutes of a 1 kHz tone, each a gap of
silence in a USB take in the Recorder). `UAC_STATS` `asrc_ppm` is the ratio
applied, `asrc_cyc_max`/`asrc_read`/`asrc_loop` its cost (~10 000 cycles,
~45 us a block). `UAC_FLOW` gives the rates themselves: the feedback sent
(`fb`, samples a frame x 1e6), the frames the host delivered (`host`) and the
render took (`taken`), the capture frames handed to USB (`mic`) and capture
intervals overwritten before they were sent (`lost`), the pacer's resyncs and
codec 0's TX underruns (`rs`, `txu`), runs of 32+ silent frames in the host's
stream as received and as played (`zh`, `zp`), and `t` (us); two reads give
each rate.

**The USB interrupt runs on core 1.** The DWC2 re-arms an iso OUT endpoint
for the frame after the one it reads in DSTS, so an interrupt for packet N
served after the next SOF arms the wrong parity and packet N+1 is dropped. On
core 0 (TinyUSB installed from `app_main`) the status bar's `BLK` --
`heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM)`, every 500 ms on the
LVGL task -- walks the whole PSRAM heap under its lock, interrupts off, for
1.3-1.6 ms; SOFs came up to 2.08 ms apart (`UAC_PKT sof_gap_us`, `UAC_LATE`
names the task), and ~2 speaker packets a second were never received
(`UAC_PKT skip`) in bursts every ~90 s as the board's and the host's 1 kHz
ticks slid past each other. `CONFIG_TINYUSB_INIT_IN_DEFAULT_TASK=y`
(`sdkconfig.v1`/`.v2`) runs `tusb_init()`, and so `esp_intr_alloc()`, in the
TinyUSB task, pinned to core 1: 0 packets skipped in 4 min, SOFs at most
1.03 ms apart, the resampler at -4 ppm instead of on its limit, and a 3 kHz
tone from a Mac clean on Out 2 for 300 s and in a 202 s USB take in the
Recorder (no gap of 32+ silent samples, no phase jump); the pacer's
`rs`/`txu` stay 0. The same holds for every host.

**No periodic PSRAM heap walk, on either core.** Core 1 does not escape
a walk on core 0: while core 0 walks, an allocation on core 1 spins on
the same heap spinlock with its interrupts off. The kit loader allocates
and frees PSRAM on core 1 in bursts, so a walk that overlapped a burst
delayed a SOF past 1.3 ms (`UAC_LATE kit_load=`). On v1.2.0, 30 kit swaps
under a UAC stream gave 5 late SOFs, 1 skipped packet and SOFs up to 2.55 ms
apart. Without the walks, the same 30 swaps gave 0 late SOFs, 0 skips and
SOFs at most 1.12 ms apart (two runs). So the status bar's `BLK` is
measured only while its Memory column is shown, at most every 2 s and
never during a kit load (`IdfGuiPlatform::psramLargestBlockKb`). PerfMon
reports PSRAM from the heap's counters (`heap_caps_get_free_size`), with
no largest block. A new caller of `heap_caps_get_largest_free_block` or
`heap_caps_get_info` on PSRAM belongs behind a user's request (`MEM`),
never on a timer.

**The board finds out which computer it is plugged into**
(`main/usb_host_profile.cpp`). The two hosts enumerate differently, so in
Auto, the default, the board tells them apart before any audio stream opens:
TinyUSB's `dcd_event_handler` is wrapped (`-Wl,--wrap`, `main/CMakeLists.txt`)
and sees every setup packet from the USB interrupt. The first GET_DESCRIPTOR
for a string other than the language table after a bus reset decides, and
nothing changes it until the next reset. Linux asks for every string at 255
bytes in one request (`usb_string()`, `drivers/usb/core/message.c`). macOS
asks for the 2-byte header and then the exact length; on a Mac
(`USB_ENUM`): SET_ADDRESS first, device descriptor 8 then 18 bytes, string 2
for 2 then 18. Windows asks for 255 too and gets the Linux shape; so
does a host not yet placed. Settings -> USB host -> Computer picks Auto,
macOS or Linux and shows what was detected; `USB_HOST [AUTO|MAC|LINUX]` does
the same over CDC and the companion SysEx. The mode persists in NVS
(`cfg_usb/mode`) and applies at the next SOF, with no restart or
re-enumeration:

| | Linux (default) | macOS |
|---|---|---|
| Feedback (`tud_audio_feedback_interval_isr`) | over the last 128 SOFs | per interval |
| At a speaker stream open | the window carries on | nominal, then counts from there |
| Resampler (`usb_audio_port_set_asrc`) | +-1000 ppm, 2 ppm a frame | +-5000 ppm, 6 ppm a frame |

`UAC_FLOW fb` shows which is in force: steady to a few Hz on Linux, tens to
hundreds of Hz from one reading to the next on macOS.

**A DAW that monitors its input closes an analog loop through the bus
presets.** `SPEAKER_BUS` / `HEADPHONE_BUS` are the DAC→ADC path; with FL
Studio's "CrossPad" track armed (input monitoring on) the chain
ADC1 → USB mic → FL → USB playback → mixer → DAC1 → LINE1 → ADC1 has a gain
above one on codec 1 and rails within a second. That is what a full-scale,
71 %-clipped recording of "silence" is. Record the pads through `MICS`,
`LINE_IN` or `MIX` while monitoring, or mute the track; the bus presets are
for hearing what the board plays, not for feeding it back.

To check all of the above on a bench: `crosspad-hil audio route` probes every
10 s while `pw-play` loops a tone into "CrossPad Output" and a MIDI storm
plays the pads.

## The ESP port as a USB audio host

SysEx `F0 7D 1B 03 F7` (the mode byte the profiles use) turns the ESP port into
a USB host for one audio interface (`main/usb_host_audio.cpp`, TinyUSB's
`audio_host`, UAC1 and UAC2); `1B 04` does the same with the loopback test
below. A mouse or keyboard there works too:
[usb-host-port.md](usb-host-port.md#a-mouse-or-keyboard-on-the-esp-port). The board does not know what it hosts: it takes, per direction, the
first 16-bit configuration at the engine rate, stereo before mono, as a
computer would. What the device captures enters the mixer as the "USB"
channel through the same playback ring and resampler as a computer's
playback; the mixer's USB bus goes to the device at the rate its feedback
asks. The device stack is released first (`usb_config_manager_release_port()`),
so the board has no USB MIDI or CDC of its own meanwhile; `usb_host_audio_stop()`
deinitialises the host and reinstalls the device stack in the profile it had
(`usb_config_manager_reclaim_port()`), and a profile request in the host role
does the same before it switches. The device's
USB MIDI port, if it has one, takes the place of the board's own
(`main/usb_host_midi.cpp`, TinyUSB's `midi_host`): `USB_MIDI` reads and writes
it through the transport's backend (`EspTinyUsbMidiTransport::setBackend()`),
so the pads' notes go to the device and its notes play the pads, as with a
computer. The host task moves the packets; two 128-entry queues sit between it
and the MIDI task, and the `usb:` log line counts `midi in`, `out` and
`dropped`.

**On PCB r2.1 the role follows what is plugged in** (STM 1.29, `usb_port.c`
there). The ESP port has no power of its own; with a 5 V source on the STM
port (a computer, a 5 V charger) and nothing powering the ESP port, the STM
presents Rp on the ESP port's CC lines for 8 ms every ~450 ms. A partner
that shows Rd for 120 ms is then given 200 ms of Rd (Try.SNK): a phone or a
computer, which can be a source, shows Rp or brings its own VBUS in that time
and stays the host, with the board as its device, as before. A partner that
stays a sink gets the STM port's 5 V passed through both eFuses (at most
1.5 A, only while that source is 5 V class), and the STM sends
`F0 7D 24 02 F7` (`CROSSPAD_USB_HOST_NOTICE_ESP_ON`): the MIDI task starts
the host role. Unplugged, or the source gone: `24 03` (`_ESP_OFF`), and the
board is a device again, in its old profile, with no restart. An ESP that
boots while the STM already powers a sink there reads `REG_PWR_ESP_PORT`
(state 4 = host) and takes the host role on its own. `REG_CTL_USB_HOST`
bit 1 cleared turns the ESP port's source off. A board on battery alone
cannot power the port (the BQ25895 boosts onto PMID, which reaches no port),
and on r2.0 `1B 03` with an external 5 V is still the only way.

Timing, each measured against another CrossPad as the device (2026-12-14):

- **The stack is initialised in the host task, on core 1,** so the
  controller's interrupt is allocated there. From core 0 a packet went out a
  frame late twice a second, in step with the STM heartbeat's esp_timer.
- **The host task runs at 20, above `audio_rt`.** Each isochronous transfer is
  re-armed from the task after the last completed; a re-arm in a later frame
  loses that frame's packet. At 15, 4 more frames in 2000 carried none.
- **Statistics are logged from a task of their own** (`usbh_log`, every 2 s):
  in the host task each log line took 28-48 frames without a packet.
- **The feedback is taken within the nominal rate +-1 frame** (the vendored
  TinyUSB's fourth patch, see its README). The board as a device answers this
  host with its per-interval feedback, which scatters 43.1-45.1 frames around
  a correct mean; upstream dropped what fell below 44 and sent 44160 frames a
  second to a device playing 44100.

With all four, ten minutes of pads played both ways: 2000 packets in 2000
frames each way, no underrun or overflow in either ring.

### The loopback test (`1B 04`, `mic_src 4`)

`mic_src 4` (`USB_AUDIO_CAPTURE_LOOPBACK`, SysEx `F0 7D 1D 02 04 F7`) makes a
board in the device role send back what its host plays, frame for frame
(`usb_audio_port_loopback_write()`), so the link can be checked bit for bit.
A host started with `1B 04` plays a pattern -- the left sample counts frames,
the right one is a hash of it, so silence never passes -- and checks what comes
back: `loopback: in/out fr/s | ok corrupt zero | jumps lost repeated | rtt`,
then `usb: frames | packets in/out | empty | silent out | fail`. Every frame
that came back was intact (`corrupt 0`); a gap in the count is a packet that
was not carried, not bad data. The device's own capture clock still sends its
nominal rate, so a test over minutes also measures the two boards' clocks
against each other.

## What is actually on each ADC input (measured 2026-10-04)

The preset names above are older than this measurement and two of them are
wrong about what they reach. Measured on a v2 board with nothing plugged in,
`crosspad-hil capture` on each tap:

| Codec / input | What it is | Evidence |
|---|---|---|
| codec 0 LINE2 | the built-in **mics** | -65 dBFS rms idle, **-47 dBFS** while the speakers play: it hears the room |
| codec 0 LINE1 | the **DAC->ADC loop** | rails at **-0.0 dBFS peak** with the codec output unmuted and the pads playing |
| codec 1 LINE2 | **LINE IN 1** | never moves -- idle, pads playing, or DAC loop hot |
| codec 1 LINE1 | **LINE IN 2** | likewise; both codec-1 taps sit at -77.5 dBFS to within 0.05 dB, which is two unplugged jacks |

So `HEADPHONE_BUS` (codec1 LINE1) is **not** a DAC->ADC loop -- it is the
second line-in jack.

The board's own jack-detect ladder settles the shape: four sockets,
`enum Jacks { JACK_HP_OUT, JACK_LINE_IN_1, JACK_LINE_OUT, JACK_LINE_IN_2 }`
(the Arduino repo's `PinSetup.cpp`, a resistor ladder decoding 16
combinations of 4). Two line inputs, one headphone out, one line out, plus
the built-in mics with no socket of their own.

**Verified with a cable, 2026-10-04.** Moving one source between the two
sockets and switching `INSRC 1 0|1` after each move, reading the Mixer's
Line channel:

| Socket | `INSRC 1 _` | Codec / ADC input | Line channel peak |
|---|---|---|---|
| **LINE IN 1/2** | 0 | codec 1, LINE2 | 0.0744 with the cable in it, 0.0003 without |
| **LINE IN 3/4** | 1 | codec 1, LINE1 | 0.1245 with the cable in it, 0.0007 without |

Mirror images, both ways round, so the map is settled: codec 1 carries both
line-in jacks and `HEADPHONE_BUS` above names the second one, not a DAC loop.

The preset table and the Recorder's MIC/LINE still use the old names; this
table is the reference.

## Input gain

The inputs' preamp is `crosspad::IInputGain` (`PlatformServices::inputGain`),
implemented in `components/crosspad-platform-idf/InputGainPort.cpp`: 0..+48 dB
in 3 dB steps per codec (0 = the mics, 1 = the line-in jack). The first
+24 dB is the ES8388's MicAmp PGA, set while running with
`bsp_es8388_set_mic_gain()` (a set before codec 1 is up is what its init
applies); anything above it is digital, `input_gain_apply()` on each ADC block
where it is read -- `IdfI2sInput::read` (the IN1/IN2 mixer channels), the USB
bridge's capture read, and the recorder's own read in the USB profile -- so
the mixer, a take and the USB microphone all hear the same gain. Kept in NVS
(`audio_in`/`g0`,`g1`, dB×10); defaults +24 dB for the mics (the MicAmp's top,
what the codec init always used) and 0 dB for the jack. At +24 dB a take of
an ordinary room peaked around -60 dBFS, which is why the range goes on past
the analog stage. The line inputs have a range of their own
(`IInputGain::minDbOf()`/`maxDbOf()`, core 2.34): -24..+24 dB. At 0 dB a
-40 dBFS sine out of an external audio interface came back at about -29 dBFS on Line 1/2
(2026-10-29), so a line needs a cut more than a boost; below 0 dB the cut is
digital in the same `input_gain_apply()`, and a line stops at the MicAmp's
top -- a digital boost on it only raised its noise. In the Mixer an input
row's fader is its channel's level, as a source's is; the gain shows under
the input's name, and the name opens the window where it is set, its slider
spanning the input's own range (Mixer 0.20). `INGAIN [i dB]` over CDC.

## Input pairs (Mic, Line 1/2, Line 3/4 on two ADCs)

The board has three stereo inputs and two ADCs: the mics are codec 0 LINE2,
Line 1/2 is codec 1 LINE2, and Line 3/4 is LINE1 of **both** codecs. Any two
of the three can be heard at once; each pair puts each codec on one input:

| Pair | codec 0 | codec 1 | DAC loop pair |
|---|---|---|---|
| `Mic + 1/2` (default) | Mic, LINE2 | Line 1/2, LINE2 | on |
| `Mic + 3/4` | Mic, LINE2 | Line 3/4, LINE1 | off |
| `1/2 + 3/4` | Line 3/4, LINE1 | Line 1/2, LINE2 | off |

The Line 3/4 jack (J7, "UNIVERSAL" on the schematic) is also driven by
**codec 1's LOUT1/ROUT1** through 1 uF, L and R crossed -- the DAC→ADC loop
the `SPEAKER_BUS` / `HEADPHONE_BUS` presets record (both read that net, so
both record codec 1's DAC). Codec 0 has no driver on it; Out 3/4 is codec 1's
LOUT2/ROUT2. A pair with Line 3/4 powers the loop pair down
(`BSP_CODEC_LOOP_CODEC` / `BSP_CODEC_LOOP_DAC_OUTPUT` in the pinout, DACPOWER
bits) and puts it in hi-Z (`bsp_es8388_set_off_outputs_hiz()`, DACCONTROL23
VROI: 40 kOhm instead of 1.5 kOhm to VREF) before an ADC listens there, and
drives it again only once none does. While it is off the bus presets are
refused (`audio_route_apply_preset()` returns false) and never reported:
their signature would be Line 3/4.

A powered loop driver holds the jack through its 1 uF: a source plugged in
then sees a low-pass of its own output impedance against that capacitor
(~3 kHz from a 50 Ohm interface) and the outputs leak into the input --
monitored, that rings. Off and in hi-Z the input is flat against Line 1/2
within 1 dB to 16 kHz (hardware, 2026-11-03).

- **Core:** `crosspad::IInputPairs` (`PlatformServices::inputPairs`), null on
  a board without the choice (`BSP_HAS_SHARED_LINE_IN` 0, v1, the simulator).
- **Port:** `components/crosspad-platform-idf/InputPairPort.cpp` -- the pair
  table, NVS `audio_in`/`pair`, which codec each input is read from.
  `main/audio_route_control.cpp` `input_pair_route()` moves the ADCs and the
  loop pair; a claim (`audio_route_claim_adc`) holds a codec on the input its
  IN channel carries in the current pair, and an IN channel is live only
  while its codec's ADC is exactly there.
- **Mixer:** a channel per input, not per codec -- IN1 Mic, IN2 Line 1/2, IN3
  Line 3/4 (registered last, so a saved desk keeps its slots). The input a
  pair leaves out reads nothing (each codec keeps one reader), its row is
  dimmed "not in pair" on IN and ROUTE, its gain and sends stay. Gain is per
  input (`INGAIN 2 …`), applied to the codec the input is on.
- **Line 3/4 is not darker on the board.** A ~3 kHz pole on it (white noise
  from a ~50 Ohm interface, -16 dB at 18 kHz) is the source's output against
  the 1 uF of a powered loop driver (above). With the driver off and in hi-Z
  the jack reads flat, so there is no correction.
- **The ES8388's DLL registers stay at their reset values.** esp_codec_dev
  writes the undocumented 0x35=A0, 0x37=D0, 0x39=D0 (0x35 and 0x37 together
  are enough to do the harm): with them, about half the starts left a codec's
  ADC as white noise around -38 dBFS RMS (on codec 1 sometimes full scale on
  the left channel) on every input it read, at any gain, until the next start;
  the ADC's digital mute gave clean zeros, so the noise is in the codec, not
  the I2S read. Re-initialised with them, codec 0 started noisy 12 times in
  16; at their reset values none in 16, and 20 board restarts had both codecs
  clean, through 12 restarts of I2S0's clocks as well (2026-11-03).
  `bsp_es8388_init()` writes them at their reset values, and the warm-boot
  shortcut requires 0x35 at its reset value, so a codec an older firmware set
  up goes through the cold path. The soft reset (CONTROL1 SCPReset) after the
  graceful shutdown stays because the init assumes a power-on chip.
- **Off-device:** `IN_PAIR [n]` over CDC; `CODEC_REG c reg [val]` for raw
  ES8388 registers.
- **`bsp_es8388_config_dac_output()` selects the powered output drivers**,
  kept across `start()`. It leaves the output mixer registers (0x27/0x2A)
  alone: LINE1/LINE2 codes written there cut the DAC off the outputs.

## Monitoring an input (the Mixer's MONITOR)

The mixer's IN1 (codec 0: the built-in mics) and IN2 (codec 1: the line-in
jack) are channels like any other: MONITOR on the Mixer's IN page sends one to
the outputs you hear -- `Out 1/2` (phones and speakers, codec 0), `Out 3/4`
(line out, codec 1), both or neither (`AudioMixerEngine::isOutputHeard`; `USB rec` keeps
its own send). How it works:

- **ADC claims** (`audio_route_claim_adc(codec, who, on)`). The routing's
  choice for a codec's ADC -- a preset, Settings, SysEx, CDC -- is kept as it
  was, but while anything listens to the input itself the ADC is held on
  LINE2: the Recorder (`AUDIO_ADC_CLAIM_TOOLS`) and an IN channel with a send
  anywhere (`AUDIO_ADC_CLAIM_MONITOR`, `InputMonitorPort.cpp`, a 100 ms
  `bsp_worker` job that watches the routes, so the Mixer, HIL and a desk loaded
  at boot all count). The last claim gone gives the routing's choice back.
  `AUDIO_STATUS adc=` reports the input the codec is on, claims included.
- **An IN channel on the loop is silent** (`IdfI2sInput::setLive`, set with
  every ADC change). An ADC on LINE1, the DAC loop, would make "Mic" carry
  the speaker bus and "Line" sent to the phones rail at full scale -- a
  feedback loop.
- **Codec init leaves both ADCs on LINE1**: `AudioControl_Setup()` calls
  `audio_route_codecs_started()`, which says so in the shadow state and puts
  back every claim made before the codecs were up (the monitor job runs
  first, and its claim's I2C write fails then).
- **USB audio profile**: the IN channels are suppressed there (one reader per
  RX channel); the render hands each the block it read after the mixer for the
  USB capture (`IdfI2sInput::offer`), so an input is heard one block (~1.5 ms)
  later than in the CDC profile, where the channel reads the I2S itself.

A send of the mics to `Out 1/2` is a mic next to its own speakers: that howls,
as it would on any desk. `MIX_ROUTE ch out 0|1` over CDC sets a send.

A solo is kept with the desk (NVS) and silences every other channel, USB
playback included; `MIX_LVL` does not show it. `MIX_SOLO` over CDC lists the
soloed channels (`MIXSOLO: ch=0` or `ch=-`), `MIX_SOLO ch 0|1` sets one, and
`tools/bench.py check` reports a solo left behind (`ready` clears it).
`SPEAKERS` reads Settings -> Audio's Speakers switch and the speakers' saved
level (`SPEAKERS: on=0 level=10`); `SPEAKERS 0|1 [pct]` sets them as the switch
and the slider do, so a test that walked the UI can put them back.

**Sidechain ducking** (crosspad-mixer 0.23.0). A channel is the *key*
(the kick), a *duck* channel (bass, pads), or neither; the key channels'
audio, taken before their mute and fader, pulls the duck channels down in the
same render pass. One detector for the desk: above the threshold
(default -30 dB) the duck gain follows the key dB for dB, no deeper than the
depth (default 12 dB), with a 2 ms attack and a 180 ms release; the gain
ramps per 8 frames, so there are no steps. A channel that is both key and duck
is not ducked by itself. The roles and the detector are kept with the desk
(`scKey`/`scDuck` per channel and a `sidechain` object, only written when a
channel uses it). Set in the Mixer from a channel's window (Sidechain:
off / key / duck, Duck above, Depth, Release); the strip's line shows
`sc key` / `sc duck`. `MIX_SC` over CDC reports
(`MIXSC: key=3 duck=1,2 thr=-30.0 depth=12.0 atk=2.0 rel=180 gain=0.251`,
gain the deepest duck since the last `MIX_SC`), `MIX_SC ch off|key|duck` sets
a channel, `MIX_SC PARAM thrDb depthDb atkMs relMs` the detector. A freeze
(`renderOnly`) does not duck. A duck left on the desk changes what an audio
test measures, as a solo does; `bench.py` does not check it yet.

**From an audio track.** Arrange's audio track has MONITOR in its
input sheet (a long press on its header, crosspad-arrange 0.22.0): the input it
records heard live or not. It goes through core's `IInputMonitor`
(`PlatformServices::inputMonitor`, core 2.20.0), which `InputMonitorPort.cpp`
implements as the Mixer's MONITOR at "all" or "off": MIC is IN1, LINE IN2,
MIC+LINE both, USB the `USB` channel; the pads have none, being heard anyway.
A send switched on that was dragged to nothing comes back at unity, the desk
is saved as the Mixer's close saves it, and the ADC claim above follows from
the route as it does for the Mixer. `INPUT_MON MIC|LINE|MICLINE|USB [0|1]`
over CDC does the same.

## The jacks' volume (the Mixer's OUT)

Three levels sit before anything digital, one per physical output, each the
analog volume of the codec output pairs it is wired to (`IOutputLevels`,
`OutputLevelsPort.cpp`, 0..100): **Speakers** (codec 0 LOUT1/ROUT1,
`masterFX.outVolumeCodec[0][0]`), **Phones** -- the jack marked Out 1/2 --
(codec 0 LOUT2/ROUT2, `[0][1]`) and **Line out** -- the jack marked Out 3/4 --
(codec 1, `[1][0]`). The speakers and the phones hear one mixer output (`Out
1/2`) at levels of their own; the speakers also have the amp's switch
(`masterFX.speakersEnabled`, the STM's `REG_CTL_AUDIO_EN` gate). Every control
shows them by those names: Settings -> Audio, the first rows of the Mixer's OUT
(above the mix's masters, which are digital, after them) and the status bar's
drawer (crosspad-gui 2.11.5). `IGuiPlatform::setSpeakerVolume` /
`setHeadphoneVolume` are the Speakers and Line out levels (IdfGuiPlatform).

**On battery the speakers stop at 94.** Their amp and the pad LEDs run straight
from the battery rail, so without a charger (`REG_CHG_FLAG_PG`, read once a
second) `output_levels_on_battery()` gives the codec at most
`kBatterySpeakerMax` (`BatteryLimits.hpp`): two codec steps, about 3 dB, under
the top. The kept level and every control keep their number, the jacks are not
limited, and the charger brings the full level back. `OUTVOL 2` writes past
the limit until the next change. The pads' share is in
[display-brightness.md](display-brightness.md#the-pads-on-battery).

The Founders firmware (tag `first-release-2026-10-31`) gave the codec Line
out's level x 56 / 100; from 52177eb it gets it 1:1. On the first boot after
an update from that firmware (the other OTA slot holds its image),
`output_levels_migrate()` stores the level it played (70 -> 39, the default
64 -> 36), so the jack stays as loud and the number changes instead. It runs
once per board (NVS `audio_out/lo_1to1`, which a settings reset keeps); a
board coming from v1.1.1, already 1:1, keeps its number.

`OUTVOL` over CDC is older and works by codec: bare `OUTVOL` reads
`out1=` Line out's and `out2=` the Speakers' saved level, and `OUTVOL <1|2>
<pct>` writes *every* pair of codec 1 or codec 0 at once, so `OUTVOL 2 n`
moves the Phones as well as the speakers, in the hardware only. 0 % is off: the analog stage bottoms out near -45 dB, which the
speaker amp still made audible, so `bsp_es8388_set_volume(0)` also takes the
DAC's digital volume to its -96 dB floor (and back to 0 dB above 0 %). A
codec's DAC feeds both of its output pairs, so the floor waits until every pair
someone hears is at 0; codec 1's LOUT1/ROUT1, the Line 3/4 loop driver
(`BSP_CODEC_LOOP_*`), is not one of them: Out 3/4 at 0 % or muted floors codec
1 whatever the loop pair's level.

**Codec 1's jack is a little darker, and the render evens it out.** Measured
2026-10-29 with both jacks into an external audio interface at once (white noise and sines from
the card): Out 1/2 and Out 3/4 match within 0.1 dB up to 5 kHz, then codec 1
falls behind -- -0.45 dB at 10 kHz, -0.95 at 15, -1.3 at 18 --, which is a
first-order pole at ~30.3 kHz to 0.05 dB, and it followed the jack when the
interface's inputs were swapped. The codecs' registers match bar the volumes and
codec 0's L/R swap, so it is on the board. `BSP_CODEC1_OUT_POLE_HZ`
(`pinout_v2.h`, 0 on v1: not measured) turns on a fixed high shelf on mixer
bus 1 in `IdfAudioModule::processMixer()` (`EqChain`, 13.9 kHz, +1.65 dB,
q 0.46: within 0.01 dB of the inverse from 500 Hz to 20 kHz), after the
mixer's own EQ and limiter, so the user's OUT EQ stays flat for both jacks.
Because it comes after the limiter, output 1's ceiling is taken 1.65 dB lower
(`IdfAudioModule::boardFixHeadroom()`): a peak at the ceiling is still under
full scale once the shelf has lifted the top, instead of clipping in the
int16 conversion.
Distortion is the same on both (THD+N about -61 dB at 997 and 3181 Hz).
The same jack also inverts: a noise burst correlated against its file came
back with the opposite sign from Out 3/4 and the file's own from Out 1/2.
`BSP_CODEC1_OUT_INVERTED` sets codec 1's DACINVL/DACINVR (DACCONTROL6 bits
5:4, `bsp_es8388.c`), which brought both jacks to the file's sign. The two
jacks are not sample-aligned: the offset between the I2S ports changes with
the boot (Out 3/4 0.3 ms ahead on one, 1.1 ms behind on the next) and is not
corrected.

## Nothing leaves the mixer clipped (the limiter)

Loudness belongs to the jacks above; the digital mix keeps no headroom of its
own. The sample engines sum their voices at unity and a fader reaches +6 dB:
sixteen pads at once reach 1.66 on a sampler channel, and a hard clamp at
±1.0 at the end of each output would cut the tops off -- distortion as soon
as the OUT master comes near 0 dB, always on the USB rec bus, and in every
bounce and PADS take, which record the pads tap with no fader at all.

`AudioMixerEngine::limit()` ends every output (after its EQ and master)
and the pads tap: a per-block peak limiter with a 0.98 ceiling, lower on an
output whose codec cannot carry that (below). The gain comes
down by the first frame the present gain would let over the ceiling, so no
sample does, and goes back to unity with a 200 ms time constant -- but only
after 50 ms without a block that needed the gain where it is; a block below
the ceiling with the gain at 1 is only scanned. `MIX_LVL` gives each output's
deepest gain since the last read as `lim=`, and the tap's on a `tap` row --
1.000 means it never acted. Cost: 80 B of internal RAM, a scan per bus a block.

The hold is what keeps the limiter from being a drive. Without it the gain
rose between the crests of a loud note and was cut again at the next one, so
it moved with the waveform. Modelled block for block (10.10.2026), a sine 6 dB
over the ceiling: THD -47 dB at 100 Hz and -36 dB at 40 Hz, 60 Hz + 7 kHz IMD
-40 dB; with the hold -73 / -77 / -57 dB, and -82 / -87 / -59 dB with the
lookahead below.

**The USB recording bus looks a block ahead.** Coming down within the frames
before a peak is a step when the peak sits near the start of a block, and a
step on a sustained sound is a click. The USB rec bus has nothing in front of
it to keep it under full scale -- Settings -> USB only adds gain -- so it is
where that shows: chords in the Sampler's 16 levels of pitch (one sample,
every voice starting on the same frame) took it to `lim=0.367` on every hit,
clicks in the DAW's take and none on the jacks, which sat at 0.900 behind
their faders (10.10.2026). `setOutputLookahead()` holds that bus back one
block (64 frames, 1.45 ms): the incoming block's peak is known before the held
one leaves, so the gain reaches what both need in one ramp across the whole
block. Only there -- the jacks are what a player hears and keep no extra
latency, and the pads tap is what bounces and takes line up against. 512 B.

**The top of a jack's volume is gain, and the codec clips there.** The analog
volume's codes run to 0x21, three steps (+4.5 dB) past the 0 dB at 0x1E. Out 2
into a Fireface UFX II line input (09.10.2026), sines at 1 kHz and 100 Hz: THD
-62…-88 dB at every volume up to 90 % and every level up to -1 dBFS -- and at
100 % clean to -3 dBFS (-85 dB) but clipped at -1 dBFS (-36 dB, odd harmonics).
So `bsp_es8388_out_ceiling(volume)` gives the peak the stage after the codec
can carry (-3.5 dBFS at 0x21, 1.5 dB more a code below it, full scale from
0x1E down), BSP calls a hook on every `bsp_es8388_set_volume()`, and the
platform turns that into the ceiling of the mixer output feeding that codec
(`setOutputCeiling()`, outputs 0/1 = codecs 0/1). Turning a jack to 100 %
still makes everything below the peaks 4.5 dB louder; the peaks are limited
instead of clipped. `MIX_LVL` shows each output's `ceil=`. Measured without a
headphone load; headphones may clip earlier.

## Mixer presets

The Mixer's list tab keeps six desks (`crosspad-mixer` `MixerPresets`): every
channel's level, mute, solo, pan and sends, the outputs' levels and the
inputs' gain, as `/sdcard/crosspad/mixer/preset_N.json` -- `{"name", "desk":
<AudioMixerEngine::stateJson()>, "gains": [...]}`. On the card, not in NVS:
a desk is ~2 kB of JSON and NVS is 24 kB shared with every setting. SAVE asks
for the name (the slot's own filled in); LOAD applies it and keeps the desk it
replaced for UNDO. The `USB rec` level is never loaded -- it is Settings'.
Slots 1-3 start as STREAM, BEATS and SAMPLING, built from a table of sends by
channel name until saved over: STREAM sends the pads, the song and the inputs
to the stream and the click and the computer to the phones only; BEATS puts
everything the board plays on both outputs, inputs off; SAMPLING puts the
computer in the phones and the click off. `MIX_PRESET [LOAD n|SAVE n name|UNDO]`
over CDC. The reply is `MIXPRE: ok= undo= dir=` and the six slots; a line that is none of
those forms (`SAVE 2` without a name, `LOAD x`) answers `MIXPRE: ERR ...` and
does nothing. `MIX_EQ out ...` answers `ERR` for an output past the two that
have an EQ (`kMixerEqOutputs`).

## An app's own sound

An app that makes its sound in a node of its own (`getAudioModule().addNode()`:
ACID, Beat Flow, DOOM, GRAIN, Pong, REPS) is no mixer channel. The render calls
each node once a block into a buffer of its own and adds that to both codecs'
buses, the USB capture bus (at that bus's fader) and the Recorder's PADS take
(`AppSoundBus.hpp`; host test `main/tests/test_app_sound_bus.cpp`). Codec 1
gets it at `boardFixHeadroom(1)`, because its shelf comes after the mixer's
limiter. A song's bounce stays the pads alone.

## The sound panel (the drawer's SOUND, USB and REC)

The quick-settings drawer has three tabs where the platform sets
`PlatformServices::soundPanel` (core `ISoundPanel`, here `SoundPanelPort.cpp`);
without one it is the single page it was. It comes down in every app, from the
screen's own edge in a kit without a top bar.

- **SOUND**: the outputs' levels, the speakers' switch, pads and screen.
- **USB**: *USB mode* switches the profile live, Audio (MIDI + sound card) or
  Serial (MIDI + CDC); where that fails (no internal RAM under WiFi) the choice
  is kept and the next start makes it. Drive asks twice and restarts into the
  card as a USB drive. Then what the host gets (App, Mic, Line, any of them
  together), the level of it and the level of what the host plays. The sends
  are the mixer's routes to the USB bus.
- **REC**: a take of App, Mic, Line and PC onto the card. `RecInput::Mix` is a
  sum of its own beside the mixer, so the desk is not touched and what the host
  hears does not change. *Start on sound* waits for -40 dB in the render, so the
  attack is in the take. Files are named after the kit (`beatflow_001.wav`).

A take goes on with the drawer shut: a red time at the top right says so, and
the drawer then opens on REC. Takes are listed there: play, rename, delete (on
the second tap). A restart closes an open take first, within 1.5 s. Nothing in
the panel waits for the card or for the render.

Host tests: crosspad-gui `tests/test_sound_panel.cpp` (`CROSSPAD_SHOTS=<dir>`
writes the pages as PNG), core `tests/test_SampleToolsEngine.cpp`.
