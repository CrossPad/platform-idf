/* What the computer that follows this CrossPad cannot learn from its inputs
 * (crosspad-gui twin/state_feed.h), and what that computer does to it
 * (twin/remote_input.h): here only what the firmware alone knows. */
#ifdef USE_LVGL

#include "live_feed.h"

#include "crosspad-gui/CrosspadGuiVersion.hpp"
#include "crosspad-gui/twin/remote_input.h"
#include "crosspad-gui/twin/state_feed.h"
#include "crosspad-sampler/logic/kit_load_task.hpp"
#include "crosspad/CrosspadCoreVersion.hpp"

#include "bsp_sdmmc.h"
#include "esp_app_desc.h"
#include "hil_control.h"
#include "power_button.h"
#include "usb_config_manager.h"
#include "ble_control_prompt.h"
#include "usb_serial_prompt.h"

void live_feed_start(void)
{
    static bool started = false;
    if (started) return;
    started = true;

    crosspad_gui::state_feed::Source source;
    source.cardRoot = "/sdcard";
    source.kitLoad = [](bool &loading, int &percent) {
        loading = crosspad_sampler::kit_load_task_is_loading();
        percent = crosspad_sampler::kit_load_task_progress();
    };
    source.device = [](crosspad::live::Device &d) {
#ifdef CROSSPAD_FW_KIT_ID
        d.kit = CROSSPAD_FW_KIT_ID;
#endif
        d.version = esp_app_get_description()->version;
        d.app = CROSSPAD_FW_STANDALONE_APP;
        d.core = CROSSPAD_CORE_VERSION;
        d.gui = CROSSPAD_GUI_VERSION;
        d.topBar = CROSSPAD_FW_TOP_BAR;
        const usb_mode_t mode = usb_config_manager_get_mode();
        using crosspad::live::UsbProfile;
        d.usb = (uint8_t)(mode == USB_MODE_AUDIO     ? UsbProfile::MidiAudio
                          : mode == USB_MODE_DEFAULT ? UsbProfile::MidiSerial
                                                     : UsbProfile::Unknown);
        const sdmmc_card_t *card = bsp_sdcard_get_handle();
        d.card = card != nullptr;
        d.cardId = card ? (uint32_t)card->cid.serial : 0;
    };
    crosspad_gui::state_feed::start(source);

    crosspad_gui::remote_input::Source hands;
    hands.onDeviceOnly = [] { return usb_serial_prompt_active() || ble_control_prompt_active(); };
    // Both mirror what they do themselves, as from the bench.
    hands.pad = [](crosspad::control::PadInput kind, uint8_t pad, uint8_t value) { hil_pad_inject(kind, pad, value); };
    hands.power = power_button_inject;
    crosspad_gui::remote_input::start(hands);
}

#endif // USE_LVGL
