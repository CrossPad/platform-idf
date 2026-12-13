#pragma once

#include <cstdint>

#include "esp_err.h"

/** The PCB r21 USB power readings, from the STM's power block over I2C. A
 *  field of USB_POWER_NA was not measured: r20 boards answer that for the
 *  readings r21 added (ILM, KEYS, USB_FLT*). */
constexpr uint16_t USB_POWER_NA = 0xFFFF;
constexpr uint8_t USB_POWER_MIN_PCB = 21;   // first board with the r21 readings and REG_CTL_USB_OTG

struct usb_power_t {
    uint16_t vbat_mv;
    uint16_t vbus_stm_mv;
    uint16_t vbus_esp_mv;
    int16_t  ibat_ma;       // + = discharge
    uint16_t ilm_stm_ma;    // OTG current out of the STM port
    uint16_t ilm_esp_ma;    // OTG current out of the ESP port
    uint16_t keys_mv;       // pad buffer supply
    uint16_t vindpm_mv;
    uint16_t iinlim_ma;
    uint16_t usb_flt_n;     // eFuse fault events since the STM booted
    uint8_t  usb_flt;       // b0 ~FLT low now, b2:1 last fault port
    uint8_t  otg;           // b1:0 port, b3:2 state, b7:4 last stop/refusal reason
    uint8_t  chg_src_act;   // CHG_ACT_*
};

/** One consistent snapshot of the whole power block (a single I2C transfer). */
esp_err_t usb_power_read(usb_power_t * out);

/** The PCB revision the STM reports (cached from the boot probe); false when it never answered. */
bool usb_power_pcb_rev(uint8_t * out);

/** REG_CTL_USB_OTG: 0 off, 1 STM port, 2 ESP port. */
esp_err_t usb_power_set_otg(uint8_t port);
/** The port REG_CTL_USB_OTG reports as sourcing. */
esp_err_t usb_power_get_otg(uint8_t * port);

/** REG_CTL_CHG_SRC_MODE, a CHG_SRC_* value. */
esp_err_t usb_power_set_source(uint8_t mode);
esp_err_t usb_power_get_source(uint8_t * mode);
