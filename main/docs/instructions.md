# CrossPad

Get started

## Charge

- Charge from the main USB port on the top edge.
- On a rev 2.1 board the second USB port charges it too. On a rev 2.0 board it does not. Settings > Info shows which one you have: PCB revision 21 or 20.
- The battery icon at the top right shows the level. It turns red when the battery runs low.
- A bolt beside it means the battery is taking charge. Plugging a charger in shows the level and the charge current for a few seconds; Settings > Info shows them too.
- A nearly empty battery switches the CrossPad off. It does not switch on again until it is charged: the status light blinks three times instead.

## Power button

- Switch on: hold 1.5 s, then let go. Nothing lights up while you hold.
- Switch off: hold 2.4 s, then let go. Change it in Settings > System > Power Long-Press.
- Ship mode: on battery, a 4.2 s hold cuts the battery for storage. To wake it, plug a charger into the main USB port or hold the button for about 1 s.
- Short press: back one step. It closes a list or a message, ends a value change, then closes the app. On the home screen it does nothing.
- Hold about 0.5 s, then let go: jump to the transport bar at the top of the screen. Do it again to jump back.

<!-- kit: home-pads -->
## MODE map

The home screen is the MODE map: one cell per pad, laid out like the pads. Pad 1 is bottom-left, pad 16 top-right. Hit a pad, tap a cell, or turn the encoder to it and press.

- 1 Sampler: play a kit on the pads <!-- kit: sampler -->
- 2 Seq: Sequencer, record loops <!-- kit: sequencer -->
- 3 Song: the parts of a song on the pads, and the song planner <!-- kit: sample-engine -->
- 4 Arrange: eight tracks <!-- kit: arrange -->
- 5 Record: Recorder, mics, line in, pads or USB <!-- kit: recorder -->
- 6 Slicer: cut a recording into a kit <!-- kit: slicer -->
- 7: empty
- 8 More: the other apps
- 9 Pitch: Pitch Play, where your firmware has it <!-- kit: pitchplay -->
- 10 Pad Mix: one fader per pad <!-- kit: pad-mixer -->
- 11 Mixer: inputs, outputs and routing <!-- kit: mixer -->
- 12 DAW: DAW Control for your music software <!-- kit: dawcontrol -->
- 13 Kits: the kit browser <!-- kit: sampler -->
- 14 Help: this page
- 15 Update: install firmware updates
- 16 Setup: Settings

In an app, tap MODE (four small squares, top left) to bring the map back. Tap MODE again to stay in the app. The Sequencer has its own green row instead: close it with a short press of the power button.

<!-- kit: home-list -->
## Home

The home screen is a list of what this firmware has. Turn the encoder to a line and press. On the screen, tap a line to pick it and tap it again to open it.

- Sampler: play a kit on the pads <!-- kit: sampler -->
- Firmware: install firmware updates, and other firmware from the Store <!-- kit: update -->
- Load App from SD: start a firmware kept on the microSD card <!-- kit: update -->
- Instructions: this page <!-- kit: instructions -->
- Settings: screen, audio, pads, USB, MIDI and power <!-- kit: settings -->
- Power: switch off

In an app, tap MODE (four small squares, top left) to come back to the list.

## Move around

- Encoder: turn to move, press to choose. On a value, press, turn, press again.
- Touch: tap to choose, drag to scroll, swipe right to go back.

<!-- kit: sampler sample-engine -->
## Kits

- Kits live on the microSD card. Keep the card in its slot.
- No kit is loaded at start-up: the Sampler (pad 1) first opens the kit browser.
- Kits (pad 13) or a tap on the kit name in the Sampler opens the browser.
- The tabs on the left sort what is on the card.
- PERF: performance kits, long and short samples. + NEW KIT makes an empty one.
- DRUMS: drum kits, short hits. + NEW DRUMS makes an empty one.
- SLICE: one recording cut into a pad each.
- PITCH: one sound across the pads, and instruments saved in Pitch Play.
- SONGS: your songs. Loading one opens Arrange, on the list of songs with that one marked.
- USER: your Recorder takes, which open in the Slicer, and kits you made before.
- Turn to a kit and press, or tap it and then LOAD, to load it.

## Volume

- Settings > Audio > Output Volume: the Speakers, Phones and Line out sliders, 0 to 100.
- Speakers (auto on play) off keeps the built-in speakers silent.
- The Mixer (pad 11), OUT tab: one fader per output. <!-- kit: mixer -->

## USB

The main USB port works in one of two modes. Choose it in Settings > USB > Mode.

- MIDI + Audio (default): USB MIDI and a sound card, Crosspad Audio.
- MIDI + Serial: USB MIDI and the link for browser updates.

## MIDI clock

- Settings > MIDI > Clock Source: whose clock the CrossPad follows. Auto (default) follows a computer on USB when it sends one, Internal always runs its own, USB, MIDI In and BLE follow that input only.
- Settings > MIDI > Clock Fallback: how long a silent clock is waited for before the CrossPad runs its own. Never waits for it.
- Changing the source while playing stops the playback.

## Second USB port

Plugged into a computer, it is a MIDI port of its own: CrossPad MIDI+Serial.

On a rev 2.1 board it also runs a device plugged into it. The device takes its power from the main USB port, so keep a charger or a computer on that one. On battery alone the device stays off.

- Mouse: a cursor on the screen. The left button is your finger, the wheel turns the encoder, the middle button presses it. The right button is the power button: click for back.
- Keyboard: types into text fields. Elsewhere the arrows turn the encoder, Enter presses it and Esc is back.
- Keyboard as pads: 1 2 3 4, Q W E R, A S D F and Z X C V play the 16 pads. Z is pad 1, 4 is pad 16.
- USB MIDI keyboard or controller: plays the CrossPad as a computer would, and gets its clock, Start and Stop.
- A hub takes a mouse and a keyboard at once. A USB sound card does not work here.

## A device on the main USB port

On a rev 2.1 board the main USB port runs a device too, while a computer or a 5 V charger is on the second port.

- USB sound card: what it records comes into the Mixer as USB, and the Mixer's USB column plays out of it. Its MIDI takes the place of the CrossPad's own. <!-- kit: mixer -->
- USB MIDI keyboard or controller, mouse or keyboard: as on the second port.
- A phone or a computer on the main port stays the host, as always.
- Unplug the device and the CrossPad goes back to its USB mode, with no restart.

## Power saving

- Without use, the screen dims after 10 minutes and the CrossPad switches off after 30 minutes.
- Change both in Settings > System: Dim After and Sleep After.

Full guide: crosspad.app/docs/guide/
