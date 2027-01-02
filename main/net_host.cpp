/* What crosspad-net asks of this firmware (net_host.h). */
#include "net_host.h"

#include "EspBleMidi.hpp"
#include "crosspad/status/CrosspadStatus.hpp"
#include "processMIDI.hpp"
#include "usb_transfer.h"

extern crosspad::CrosspadStatus status;

static bool ble_running() { return crosspad::getEspBleMidi().isRunning(); }

const NetHost net_host = {
    .status = &status,
    .radio = CROSSPAD_FW_RADIO != 0,
    .transferMode = usb_transfer_active,
    .bleHold = bleMidi_wifi_hold,
    .bleRelease = bleMidi_wifi_release,
    .bleRunning = ble_running,
};
