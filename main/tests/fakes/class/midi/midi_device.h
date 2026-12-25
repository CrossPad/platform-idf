// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
bool tud_midi_mounted();
uint32_t tud_midi_available();
bool tud_midi_packet_read(uint8_t packet[4]);
uint32_t tud_midi_n_write_available(uint8_t itf);
uint32_t tud_midi_n_packet_write_n(uint8_t itf, const uint8_t packets[], uint32_t n_packets);
