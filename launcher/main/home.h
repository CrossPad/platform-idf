#pragma once

#include <stdint.h>

#include "boot_handover/logic.hpp"

/** The home screen: crosspad-gui's launcher pages over the slots, the card,
 *  the catalog and Wi-Fi. What writes flash or starts a firmware it hands to
 *  app_main's task as an order. */

struct Order {
    enum class Kind : uint8_t {
        Start,      ///< the firmware in `slot`
        Install,    ///< package `text` into `slot`; home_install_answer()
        Forget,     ///< the Wi-Fi network `text`
        Save,       ///< home_save()
        PowerOff,
    };
    Kind kind;
    char slot;       ///< 'A' / 'B'
    bool byItself;   ///< Start: the countdown ran out
    char text[48];
};

/** Opens it. After screen_start(), on app_main's task. A countdown to a firmware that
 *  keeps the board becomes a menu that waits, in @p d too. */
void home_open(boot_handover::LauncherDecision &d);

/** The next order, waiting at most `waitMs`. */
bool home_order(Order &out, uint32_t waitMs);
/** For wifi_ui.cpp too. */
bool home_post(const Order &o);

/** A start that comes from the console: nothing else begins on the pages. */
void home_starting();
/* The answers, from app_main's task. */
void home_start_failed(const char *why);
void home_install_answer(bool started, const char *why);
void home_save();

/** A press on the row of @p kit, from the console; false: no such row. */
bool home_press(const char *kit);

/** A person typed on the console. */
void home_touched();
