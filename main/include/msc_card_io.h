/**
 * @file msc_card_io.h
 * @brief The card behind the USB drive: whole runs of sectors, moved by a task
 *        of their own while USB carries the next one.
 *
 * A card takes about as long to program four sectors as thirty-two, so data
 * goes to it in runs, and the runs are the buffers USB itself fills and sends:
 * nothing is copied. While USB receives a run the card task writes the one
 * before; a read is fetched ahead the same way, past the end of a long command
 * too.
 *
 * The last piece of a write returns only when the card has taken every run of
 * the command, so the status the host gets is the card's, and a write drops
 * whatever was read ahead.
 *
 * A card that keeps a run for more than 12 s fails the command, and every
 * command after it until the run is back; what was queued behind it is dropped.
 *
 * One caller: the TinyUSB task.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "sd_protocol_types.h"

/** Gives the USB driver the buffer of its next READ10/WRITE10 transfer;
 *  NULL: back to its own (tud_msc_set_rdwr10_buffer()). */
typedef void (*msc_set_buffer_fn)(void *buffer, uint16_t size);

/** Take the buffers and start the card task. A failure leaves the plain
 *  one-transfer-a-piece path, which needs neither. */
esp_err_t msc_card_io_start(sdmmc_card_t *card, msc_set_buffer_fn setBuffer);

/** One piece of a WRITE10, in the driver's buffer @p src. @p done and @p total
 *  are the command's bytes before this piece and in all. The driver receives
 *  the next piece in another buffer. */
esp_err_t msc_card_io_write(uint32_t lba, const void *src, uint32_t sectors, uint32_t done, uint32_t total);

/** One piece of a READ10. The driver sends it from the buffer it was given
 *  during the call; @p dst is filled only on the plain path. */
esp_err_t msc_card_io_read(uint32_t lba, void *dst, uint32_t sectors, uint32_t done, uint32_t total);
