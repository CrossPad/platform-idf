# TinyUSB master, device side first — Implementation Plan

**Goal:** The firmware builds against TinyUSB master pinned at upstream
`b33303a`, held in the repo as `components/tinyusb`. Every USB profile that
works today still works: CDC (default), MIDI+UAC2 (audio) and transfer mode
(MSC). Proven on Linux, macOS and Windows hosts before any host-side code lands.

**Architecture:** One local component, `components/tinyusb`, replaces the
managed `espressif/tinyusb ~0.19.0`. The IDF component manager gives a project
component priority over a managed one of the same name, so `esp_tinyusb` 1.7.6
compiles against it unchanged. The only firmware code that changes is
`components/usb_device_uac`, which moves to master's UAC2 names
(`AUDIO20_*`, `TUD_AUDIO20_*`). It also decodes control requests from
`tusb_control_request_t` itself, because master no longer has
`audio_control_request_t`.

**Tech Stack:** ESP-IDF 5.5.4/5.5.5, TinyUSB master (b33303a), esp_tinyusb
1.7.6, crosspad-hil.

**Spec:** [2026-12-13-esp-port-usb-host-design.md](2026-12-13-esp-port-usb-host-design.md),
section "Cost of the upgrade" and step 2 of "Order of work".

## Global Constraints

- TinyUSB is pinned to upstream commit `b33303a`, and that hash is written in
  the component. Nothing resolves "the newest".
- The CrossPad patch is the only difference from upstream. Full-speed UAC2
  feedback goes out as 10.14 in 3 bytes when
  `CFG_TUD_AUDIO_ENABLE_FEEDBACK_FORMAT_CORRECTION=1`, because macOS answers a
  4-byte 16.16 value with babble on EP 0x82.
- No host-side code in this plan. `CFG_TUH_ENABLED` stays off in the firmware
  build, and the host sources are compiled but inert.
- The USB IDs, descriptors and PIDs stay byte-for-byte what they are today:
  `0x303A:0x3456` CDC and MSC, `0x3457` MIDI+UAC2.
- `#ifdef CONFIG_BSP_BOARD_REV_*` is never added outside `crosspad_s3.h`.
- The CI image (IDF v5.5.5) builds it. No new managed dependency is added.

## Review Focus

1. **macOS on the audio profile.** CoreAudio holds a playback stream without
   babble. This is the case the 0.19 pin existed for. Pinned in Task 3.
2. **A profile switch at runtime** (CDC → audio → CDC over SysEx) re-enumerates
   on master's `tinyusb_driver_uninstall`/install path with no reset. Pinned in
   Task 2 (`usb_mode_cycle`).
3. **A host's volume and mute requests** (feature unit GET/SET CUR and RANGE)
   still reach the mixer. Those are the hand-ported request decoders. Pinned in
   Task 2 (`amixer` read-back).
4. **A long UAC stream drifts no more than today's baseline.** Feedback is the
   patched path. Pinned in Task 2 against the 2026-12-09 UAC long-leg baseline.
5. **Transfer mode (MSC)** still mounts and ejects. MSC device code changed
   upstream too. Pinned in Task 2.

---

### Task 1: Vendored TinyUSB master, firmware builds

**Files:**
- Create: `components/tinyusb/` (upstream `src/` and `LICENSE` at `b33303a`),
  `components/tinyusb/CMakeLists.txt`, `components/tinyusb/README.md`
- Modify: `components/tinyusb/src/class/audio/audio_device.c` (`audiod_fb_send`),
  `components/tinyusb/src/class/audio/audio_device.h` (default for the switch)
- Modify: `main/idf_component.yml` (drop the `espressif/tinyusb` line and
  rewrite its comment), `main/CMakeLists.txt` (`espressif__tinyusb` → `tinyusb`
  in the three places, and the FATAL_ERROR check),
  `components/midi_esp_tinyusb_transport/CMakeLists.txt` (REQUIRES `tinyusb`)
- Modify: `components/usb_device_uac/usb_device_uac.c`,
  `components/usb_device_uac/include/uac_descriptors.h`,
  `components/usb_device_uac/include/uac_config.h`
- Modify: `docs/subsystems/audio-routing.md` (the TinyUSB line and why it is
  vendored)

**Interfaces:**
- Produces: the component name `tinyusb` (anything that named
  `espressif__tinyusb` names this), `components/tinyusb/README.md` stating the
  upstream commit and listing the patch.

- [ ] **Step 1: Start from the trial tree.** The `trial/tinyusb-master` work in
  the idf-mouse worktree already has the component, the patch and the CMake
  renames. Bring it onto a branch `feat/tinyusb-master` from `origin/main`. Do
  not take the unrelated `sdkconfig.v2` RMAKER line.
- [ ] **Step 2: Write `components/tinyusb/README.md`.** It says: the upstream
  repo, commit `b33303a`, date 2026-12-13; why it is vendored (0.19's host
  DWC2 cannot hold ISO IN; master's audio host is what the ESP-port host
  needs); and the patch (file, function, the one behaviour, why). It ends with
  how to move the pin: copy upstream `src/` over, re-apply the patch, run
  Task 2 and Task 3 again.
- [ ] **Step 3: Point the CMake guard at the patch.** The check in
  `main/CMakeLists.txt` still greps `audio_device.c` for
  `FEEDBACK_FORMAT_CORRECTION`. Keep that regex, so a later re-copy that loses
  the patch fails the configure. Reword its message to say "the CrossPad patch
  is missing from components/tinyusb (see its README)".
- [ ] **Step 4: Rewrite the `main/idf_component.yml` comment.** It now says
  TinyUSB is the local `components/tinyusb`, pinned in its README, and that
  no `espressif/tinyusb` entry may come back, because a managed one would be
  shadowed silently.
- [ ] **Step 5: Run the build to see the port's starting point.**
  Run: `idf.py -B build_v2 -DSDKCONFIG=sdkconfig.v2 fullclean build`
  Expected: FAIL, only in `usb_device_uac` (73 errors).
- [ ] **Step 6: Port `uac_descriptors.h` and `uac_config.h`.** Rename every
  descriptor macro and constant to master's UAC2 name, `TUD_AUDIO_DESC_*` →
  `TUD_AUDIO20_DESC_*` and `AUDIO_*` → `AUDIO20_*`, for example
  `TUD_AUDIO20_DESC_IAD`, `TUD_AUDIO20_DESC_CLK_SRC`, `AUDIO20_FUNC_HEADSET`,
  `AUDIO20_CS_AS_INTERFACE_CTRL_LATENCY_POS`. Where the compiler suggests a
  `TUD_AUDIO10_*` name (`STD_AC`, `CS_AC`, `STD_AS_INT`, `TYPE_I_FORMAT`),
  take the UAC2 macro of that descriptor from master's `usbd.h`, not the
  UAC1 one.
- [ ] **Step 7: Port the request handlers in `usb_device_uac.c`.** The four
  static helpers stay static. Rename them from the `tud_audio_*` prefix to
  `uac_clock_get_request`, `uac_clock_set_request`, `uac_feature_get_request`
  and `uac_feature_set_request`, so they cannot collide with TinyUSB's
  namespace. Each takes `tusb_control_request_t const *`. Decode the request
  with `TU_U16_HIGH(p_request->wIndex)` (entity), `TU_U16_LOW(p_request->wIndex)`
  (interface), `TU_U16_HIGH(p_request->wValue)` (control selector),
  `TU_U16_LOW(p_request->wValue)` (channel) and `p_request->bRequest`.
  Constants become `AUDIO20_CS_REQ_CUR`/`_RANGE`, `AUDIO20_TE_CTRL_CONNECTOR`
  and `audio20_control_cur_1_t`/`_2_t`/`_4_t`.
- [ ] **Step 8: Build.**
  Run: `idf.py -B build_v2 -DSDKCONFIG=sdkconfig.v2 build`
  Expected: PASS, with no new warnings beyond the known ArduinoJson ones.
- [ ] **Step 9: Check the patch is in the image and the size has not jumped.**
  Run `grep -c "fmt_10_14" components/tinyusb/src/class/audio/audio_device.c`
  (≥ 1). Then run
  `xtensa-esp32s3-elf-size -A build_v2/CrossPad.elf | grep -E "ext_ram.dummy|flash.text"`
  and write the delta against `origin/main`'s build into the PR body.
- [ ] **Step 10: Check the host-profile wrap still links.** `main/usb_host_profile.cpp`
  wraps `dcd_event_handler` (`-Wl,--wrap`). Run
  `xtensa-esp32s3-elf-nm build_v2/CrossPad.elf | grep dcd_event_handler`: it
  shows both `__wrap_dcd_event_handler` and `__real_dcd_event_handler`
  (`dcd_event_handler` keeps its 0.19 signature in master's `dcd.h`).
- [ ] **Step 11: Update `docs/subsystems/audio-routing.md`.** The line naming
  TinyUSB 0.19 now names the vendored master and links the component README.
- [ ] **Step 12: Commit** (component, CMake and yml, usb_device_uac, docs; one
  commit per logical part is fine), push the branch and open a draft PR.

### Task 2: Device profiles proven on a Linux host

**Interfaces:**
- Consumes: Task 1's build (`build_v2/CrossPad.elf`).

- [ ] **Step 1: Claim the bench and flash.** Claim the bench as
  `platform-idf-pcb21`, then run `python3 tools/bench.py flash` on a board on
  its ESP port with a PC host. CP0048 on its own, not behind CP0051.
  Expected: `APP_SHA` matches `sha256sum build_v2/CrossPad.elf`, slot confirmed.
- [ ] **Step 2: CDC profile.** `python3 tools/bench.py test smoke` → exit 0.
- [ ] **Step 3: Profile switching.** `python3 tools/bench.py test usb_mode_cycle`
  → exit 0.
- [ ] **Step 4: Audio both ways.** `python3 tools/bench.py test audio_loopback`
  and `latency` → exit 0. Their numbers stay within the values `origin/main`
  gives on the same board.
- [ ] **Step 5: Volume and mute from the host.** With the board in the audio
  profile, run `amixer -c <CrossPad card> sset <playback control> 50%`, then
  `sget`. The board's `MIX_*`/route state shows the new level. Do the same
  for mute.
- [ ] **Step 6: Long stream.** Run the UAC long leg as in the vault note
  `bench-hil/uac-long-leg-baseline-2026-12-09`. Drift and glitch counts stay
  within that baseline.
- [ ] **Step 7: Host auto-detection.** After enumeration on Linux, `USB_ENUM`
  over CDC names Linux (255-byte string request). That picks the 128-SOF
  feedback, so a wrong answer here skews Step 6.
- [ ] **Step 8: MIDI.** `python3 tools/bench.py test midi_stress` → exit 0.
- [ ] **Step 9: Transfer mode.** Boot transfer mode, mount the drive, read a
  file, eject with `Drive.Eject`. The board stays on USB.
- [ ] **Step 10: Release the bench** (`firmware_left` = this build) and write a
  `BENCH.md` line. Each scenario's result goes in the PR body.

### Task 3: macOS and Windows hosts (the owner's machines)

- [ ] **Step 1: Hand over the trial build.** Give the owner the trial build:
  `python3 tools/bench.py flash --pr <N>`, and to go back,
  `bench.py hil cdc FW_SWITCH`.
- [ ] **Step 2: macOS.** The board's `USB_HOST`/`USB_ENUM` reports macOS (a
  2-byte string request), and the audio profile shows in Audio MIDI Setup at
  44.1 kHz. Playback from Music or a DAW runs 10 min with no dropout. Recording
  from CrossPad's input works. `log stream --predicate 'subsystem ==
  "com.apple.audio"'` shows no babble or overrun on EP 0x82.
- [ ] **Step 3: Windows.** The audio profile enumerates with the in-box
  UAC2 driver. Playback and recording run 10 min. The CDC profile shows a COM
  port that answers `APP_VERSIONS`.
- [ ] **Step 4: Record the result.** It goes in the PR. The PR leaves draft
  only after both pass. Update the vault note
  `firmware/esp-port-usb-host-tinyusb` with the outcome.
