// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

/**
 * @file card_feed.h
 * @brief The card's files for a computer that shows this CrossPad (SysEx 1F 0E,
 *        crosspad-core live/CardServer.hpp, docs/subsystems/twin-protocol.md).
 *
 * Which files are written is seen at FatFs itself (f_open, f_close, f_rename,
 * f_unlink are wrapped at link time), so no app has to say so. All of it but
 * the names of the files open for writing is there only while a computer
 * follows.
 */

#include <stddef.h>
#include <stdint.h>

/// MIDI task: a whole frame, F0 .. F7, from the computer.
void card_feed_receive(const uint8_t *frame, size_t len);

/// MIDI task, behind everything else it sends: files, for as long as the port has room.
void card_feed_pump(void);
