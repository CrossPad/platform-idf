#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* MIDI Clock: follows the USB host's 24-PPQN clock, generates one from the
 * metronome's tempo when the host is silent, and sends every tick and
 * Start/Continue/Stop to BLE MIDI and to the STM. Never back to the host.
 * With another CrossPad on the STM port, the board on its own clock leads and
 * the other one asks it for tempo and PLAY/STOP (CROSSPAD_CMD_PEER_TRANSPORT).
 * docs/subsystems/midi-clock.md */
void midi_clock_init(void);

/* USB MIDI realtime handlers (uartLoop). */
void midi_clock_host_tick(void);
void midi_clock_host_start(void);
void midi_clock_host_continue(void);
void midi_clock_host_stop(void);
/* A clock byte (F8/FA/FB/FC) in the STM's stream: TRS MIDI IN, when the STM
 * routes it to the ESP. Taken only with Clock Source MIDI In. */
void midi_clock_stm_byte(uint8_t status);

/* uartLoop: sends the tempo and PLAY/STOP requests queued for a leading
 * CrossPad (CROSSPAD_CMD_PEER_TRANSPORT) through send, the USB MIDI writer. */
void midi_clock_peer_pump(void (*send)(const uint8_t *frame, size_t len));

/* "CLOCK: src=host|int bpm=… running=… ticks_in=… ticks_out=… last_gap_us=…
 *  max_jitter_us=… max_late_us=… restarts=… peer_leader=0|1" (1: the host clock is
 *  a CrossPad's that takes requests); reset_stats clears gap, jitter and late after
 *  reading them. Returns snprintf's count. */
int midi_clock_status(char *buf, size_t len, bool reset_stats);

#ifdef __cplusplus
}
#endif
