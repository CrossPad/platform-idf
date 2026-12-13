/**
 * @file bsp_enc_touch.h
 * @brief Encoder knob touch sensing (PCB rev 2.1).
 *
 * On PCB 2.1 the encoder's metal body (S1 mounting lugs, net ENC_TS) reaches
 * ESP GPIO 8 through R126, and the back-cover header that used the same pin on
 * PCB 2.0 is cut off (R117 not fitted). Both boards run the v2 image, so the
 * pin's function is chosen at run time from the PCB revision the STM reports:
 * bsp_enc_touch_start() takes the pin only on PCB 2.1 or later, and on a 2.0
 * board GPIO 8 stays untouched.
 *
 * The ESP32-S3 touch controller scans the channel on its own every 10 ms and a
 * bsp_worker job reads it as often. A touch starts and ends at two levels
 * (hysteresis), both set from the untouched reading taken at start, so the knob
 * must not be held while it starts.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Snapshot of the touch channel. */
typedef struct {
    bool     started;    /**< bsp_enc_touch_start() succeeded */
    bool     active;     /**< a finger is on the knob now */
    uint32_t touches;    /**< touches since start */
    uint32_t benchmark;  /**< untouched level the controller tracks */
    uint32_t smooth;     /**< filtered reading now */
    uint32_t press;      /**< a touch starts when smooth - benchmark reaches this */
    uint32_t release;    /**< and ends when it falls under this */
} bsp_enc_touch_status_t;

/**
 * @brief Take the encoder touch pin into the touch controller and start scanning.
 *
 * Calibrates from a few one-shot scans first (the knob untouched).
 *
 * @param pcb_rev PCB revision the STM reports (REG_IDENT_PCB_REV).
 * @return ESP_OK, ESP_ERR_NOT_SUPPORTED when this PCB has no encoder touch
 *         (rev 1, PCB 2.0, or the revision unknown: 0), ESP_ERR_INVALID_STATE
 *         when already started, or the driver's error.
 */
esp_err_t bsp_enc_touch_start(uint8_t pcb_rev);

/** @brief true while a finger is on the knob; false when not started. */
bool bsp_enc_touch_active(void);

/** @brief Fill @p out; only `started` is meaningful when not started. */
void bsp_enc_touch_get_status(bsp_enc_touch_status_t *out);

#ifdef __cplusplus
}
#endif
