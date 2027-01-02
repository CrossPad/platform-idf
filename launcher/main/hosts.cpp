/* What crosspad-fw, crosspad-net and crosspad-platform-base ask of this
 * firmware (fw_host.h, net_host.h, EspStm32MidiTransport.hpp). */
#include "EspStm32MidiTransport.hpp"
#include "crosspad/app/AppVersions.hpp"
#include "crosspad/status/CrosspadStatus.hpp"
#include "fw_host.h"
#include "icons.h"
#include "net_host.h"
#include "services.h"
#include "stm32_uart.h"

crosspad::CrosspadStatus status;

/* Nothing plays, records or loads here: the board is idle while the menu is up. */
static bool menu_up() { return status.isGuiInitialised; }

const FwHost fw_host = {
    .project = "CrossPad",   // what goes into the slots, not this image's own
    .cardYield = nullptr,
    .authHeader = nullptr,
    .authRejected = nullptr,
    .installRefusal = nullptr,
    .enginePause = nullptr,
    .engineResume = nullptr,
    .beforeSwitch = nullptr,
    .updateKit = services_kit,
    .updateVersion = services_version,
    .idle = menu_up,
    .settling = nullptr,
    .noBackgroundChecks = nullptr,
    .latestChanged = nullptr,
    .catalogRetries = 2,   // a check here is often the first request since power-up
    .bulkCard = true,
    .keepConnectionMs = 2 * 60 * 1000,
    .largeIcon = icons_large,
};

const NetHost net_host = {
    .status = &status,
    .radio = true,
    .transferMode = nullptr,
    .bleHold = nullptr,
    .bleRelease = nullptr,
    .bleRunning = nullptr,
    .lingerMs = 10 * 60 * 1000,   // joining again is 3 s, and somebody is choosing
};

namespace crosspad {
/* No apps in a launcher; crosspad-gui's kit card asks. */
std::size_t appVersionCount() { return 0; }
const AppVersion *appVersionGet(std::size_t) { return nullptr; }

IStm32Transport &getStm32Transport()
{
    struct Uart : IStm32Transport {
        bool send(const uint8_t *data, size_t len) override { return stm32_uart_send(data, len) == (int)len; }
    };
    static Uart uart;
    return uart;
}
}  // namespace crosspad
