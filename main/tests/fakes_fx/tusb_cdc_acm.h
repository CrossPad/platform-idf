// SPDX-License-Identifier: GPL-3.0-or-later
// Everything the board would send on the CDC port lands in a string the test reads.
#pragma once
#include "esp_err.h"
#include <cstddef>
#include <functional>
#include <string>
#define TINYUSB_CDC_ACM_0 0
size_t tinyusb_cdcacm_write_queue(int itf, const uint8_t *data, size_t len);
inline esp_err_t tinyusb_cdcacm_write_flush(int, uint32_t) { return ESP_OK; }
/** What the board has sent since the last call. */
std::string fake_fx_take_tx(void);
extern std::function<void(const std::string &)> fake_fx_on_tx;   ///< after each piece sent, on the sender's thread
