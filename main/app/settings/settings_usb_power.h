#pragma once

#ifdef USE_LVGL
/** Settings -> USB power: the PCB r21 USB power readings on a live chart, with
 *  the OTG request and the USB source policy. Adds the entry only where the STM
 *  reports PCB r21 or later (checked at run time); call before
 *  settings_ui_create(). Built only with FEAT_USB_POWER_MONITOR. */
void settings_usb_power_register(void);
#endif
