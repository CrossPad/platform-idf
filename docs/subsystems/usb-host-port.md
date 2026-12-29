# USB host port (PCB r21)

On PCB r21 the STM's USB-C port powers and hosts a device (STM firmware 1.26+;
`CrossPad_STM32_r2` `app_usb/src/usbh_mini.c`). The STM drives the device and
sends the ESP what it means, as CrossPad SysEx on the UART (crosspad-core
`SysExProtocol.h`, `Stm32MessageHandler`). The ESP never talks USB to that
device.

## In short

| Device | STM | ESP |
|---|---|---|
| Mouse | `CROSSPAD_CMD_MOUSE` 0x23: cursor, left and middle button, attached; wheel as encoder steps, right button as the power button's bit | `main/usb_mouse.cpp`: cursor shown while attached, left = a finger at the cursor (tap, long press, drag), middle = the encoder's switch |
| Keyboard | `CROSSPAD_CMD_KEY` 0x25: a typed key, translated (US layout, AltGr Polish letters), auto-repeats included; Escape = the power button's bit | `main/usb_keyboard.cpp`: in a text field types (crosspad-gui's `text_keys.h` says where), elsewhere Up/Down/Tab/Enter drive the encoder |
| Keyboard, pad block | `CROSSPAD_CMD_KEY_PAD` 0x26 (STM 1.28): 1-4 / Q-R / A-F / Z-V down and up, positional (Z = pad 0, 4 = pad 15) | `main/midiCallbacks.cpp`: plays the pad at velocity 127 like a digital pad, only outside a text field |
| USB MIDI device | its MIDI IN is routed like a PC host's (`USB2ESP`); the ESP's clock, Start/Stop and peer frames go to it (STM 1.28) | as any USB MIDI host traffic |
| Another CrossPad | as a USB MIDI device | leader and follower of one clock: [midi-clock.md](midi-clock.md#two-crosspads) |
| Audio device | `CROSSPAD_CMD_USB_HOST_NOTICE` 0x24 | a toast: its sound does not travel through this port |

A hub works: a mouse and a keyboard at once, MIDI and CDC from the first
device that has them. HID pipes take the host channels MIDI and CDC leave.

The STM probes its port for a device (Rp on CC) while a source is on the
ESP port, and since STM 1.29 it first gives the partner 200 ms to be the
source itself (Try.SNK): a phone or a computer plugged in there stays the
host. A PD charger holding a contract above 5 V (12 V, say) is asked down
to its 5 V PDO for as long as a device is plugged in (STM 1.30), and back up
when it leaves; the battery keeps charging across that step since STM 1.31
(the charger's input-voltage limit follows VBUS down). A source above 5.5 V
with no PD contract is left alone. The ESP port works the same way round, and there the
ESP is the host: [audio-routing.md](audio-routing.md#the-esp-port-as-a-usb-audio-host).

## A mouse or keyboard on the ESP port

In the ESP's host role, a mouse or a keyboard on the ESP port works as one on
the STM port does (`main/usb_host_hid.cpp`, TinyUSB's `hid_host`). The STM's
translation was ported to crosspad-core (`crosspad/input/HidHostInput.hpp`,
from the STM's `hid_mouse.c`, `hid_keyboard.c`, `mouse.c` and `keyboard.c`).
It turns the reports into the STM's own `MOUSE`, `KEY` and `KEY_PAD` frames,
and the MIDI task hands those to `Stm32MessageHandler`: the cursor, the wheel,
typing and the pad block go through `usb_mouse.cpp` and `usb_keyboard.cpp`
unchanged. The right button and Escape are ORed into the power button's
sample in `main.cpp` (`usb_host_hid_back_held()`).

As on the STM:

- mice are read in the report protocol, with their report descriptor parsed;
- a boot mouse whose descriptor gives no layout is put in the boot protocol;
- keyboards are put in the boot protocol.

One hub works (`CFG_TUH_HUB=1`, at most 4 devices with it), so a keyboard and
a mouse can share the port. A low-speed keyboard behind the hub goes through
the vendored DWC2 driver's preamble spacing (`DWC2_LS_ONE_XACT_PER_FRAME`).
`CFG_TUH_HID=8` HID interfaces in all: a gaming keyboard alone can bring four
(1532:025d does), and the mouse gets none if the keyboard took them all.

While the host role holds the controller, a USB profile asked for meanwhile
(the boot's saved profile, a SysEx request) is only noted; it is installed
when the port is given back (`usb_config_manager_reclaim_port()`).

## The keyboard's pad block

The STM sends `KEY_PAD` besides `KEY` for each of the sixteen keys, so a key
both types (in a text field) and plays (elsewhere); the ESP decides. Whether
the focus is in a text field is sampled by an LVGL timer every 30 ms
(`usb_keyboard_in_text()`), so the STM link task never takes the LVGL lock. A
key that went down outside a text field is released wherever the focus is when
it comes up; the STM sends an up for every held key when the keyboard goes.

A text field is the whole open prompt, not only its focused control: the
encoder group that holds the on-screen keyboard (`text_key_target()`). With
the WiFi prompt's password eye focused a letter still lands in the field and
takes the focus back to the keys; Enter there presses the eye. A touch on the
eye does not move the focus at all (crosspad-gui 2.21.0).

## Interfaces

- CDC: `MOUSE` (state), `MOUSE_FRAME flags x y steps` (a frame through the same
  handler, no mouse needed), `KEY` (count, last code), `KEY code` (a typed key
  through the same handler).
- `PAD_STATS` counts the pad block's hits under `stm`.

## What the owner is told

The on-device Help (`main/docs/instructions.md`, "Second USB port") lists the
devices above in the owner's words, and its "Charge" section says which board
charges from this port (r21 yes, r20 no: STM `charger_stm_port_usable()`). A
device added or dropped here changes that page too; it reaches a board with
the assets partition, not with an app OTA.
