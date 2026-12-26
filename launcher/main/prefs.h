#pragma once

#include <stddef.h>
#include <stdint.h>

#include "home_model.hpp"

/** What the home remembers, in NVS "launcher" beside boot_handover's record:
 *  "view" (u8), "recent" and "pads" (str). Survives an update of the launcher. */
struct Prefs {
    uint8_t view = 0xFF;                      ///< 0xFF: never chosen
    char recent[launcher::kRecentMax] = "";
    char pads[launcher::kPadsMax] = "";
};

/** Both on a task with an internal stack. */
void prefs_load(Prefs &p);
/** Writes what differs from the last load or save. */
void prefs_save(const Prefs &p);
