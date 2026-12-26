#pragma once

/**
 * @file fw_view_host.h
 * @brief The Firmware views' own part of this firmware (crosspad-fw,
 *        fw_view_service.h): the install and restart overlay, network mode.
 */

#ifdef USE_LVGL
#include "fw_view_service.h"

extern const FwViewHost kFwViewHost;

#endif // USE_LVGL
