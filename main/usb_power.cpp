#include "usb_power.h"

#include "stm32_i2c.h"
#include "stm32_reg_map.h"

static uint16_t be16(const uint8_t * p) { return static_cast<uint16_t>((p[0] << 8) | p[1]); }

esp_err_t usb_power_read(usb_power_t * out) {
    uint8_t b[REG_POWER_LEN];
    const esp_err_t err = stm32_i2c_read(REG_POWER_BASE, b, sizeof b);
    if (err != ESP_OK) return err;
    auto at = [&](uint16_t reg) { return b + (reg - REG_POWER_BASE); };
    out->vbat_mv     = be16(at(REG_PWR_VBAT_HI));
    out->vbus_stm_mv = be16(at(REG_PWR_VBUS_STM_HI));
    out->vbus_esp_mv = be16(at(REG_PWR_VBUS_ESP_HI));
    out->ibat_ma     = static_cast<int16_t>(be16(at(REG_PWR_IBAT_HI)));
    out->ilm_stm_ma  = be16(at(REG_PWR_ILM_STM_HI));
    out->ilm_esp_ma  = be16(at(REG_PWR_ILM_ESP_HI));
    out->keys_mv     = be16(at(REG_PWR_KEYS_MV_HI));
    out->vindpm_mv   = be16(at(REG_PWR_CHG_VINDPM_HI));
    out->iinlim_ma   = be16(at(REG_PWR_CHG_IINLIM_HI));
    out->usb_flt_n   = be16(at(REG_PWR_USB_FLT_N_HI));
    out->usb_flt     = *at(REG_PWR_USB_FLT);
    out->otg         = *at(REG_PWR_OTG);
    out->chg_src_act = *at(REG_PWR_CHG_SRC_ACT);
    return ESP_OK;
}

bool usb_power_pcb_rev(uint8_t * out) {
    return stm32_i2c_get_cached_ident(nullptr, nullptr, nullptr, out) == ESP_OK ||
           stm32_i2c_read_u8(REG_IDENT_PCB_REV, out) == ESP_OK;
}

esp_err_t usb_power_set_otg(uint8_t port) { return stm32_i2c_write_u8(REG_CTL_USB_OTG, port); }
esp_err_t usb_power_get_otg(uint8_t * port) { return stm32_i2c_read_u8(REG_CTL_USB_OTG, port); }
esp_err_t usb_power_set_source(uint8_t mode) { return stm32_i2c_write_u8(REG_CTL_CHG_SRC_MODE, mode); }
esp_err_t usb_power_get_source(uint8_t * mode) { return stm32_i2c_read_u8(REG_CTL_CHG_SRC_MODE, mode); }
