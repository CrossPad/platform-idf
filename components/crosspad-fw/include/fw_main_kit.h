// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string.h>

/** The kits with a home screen of their own: what a recovery goes back to, so
 *  the only one of them on the board is not written over by another kit.
 *  "lite" is the kit minimal replaced; a slot may still hold it. */
inline bool fw_kit_is_main(const char *kit)
{
    static constexpr const char *kMain[] = {"full", "minimal", "lite"};
    for (const char *k : kMain)
        if (!strcmp(kit, k)) return true;
    return false;
}
