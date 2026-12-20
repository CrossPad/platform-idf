#pragma once

/* Whose home screen "cfg_display/home_view" is.
 *
 * NVS is one for every firmware on the board, and Settings -> Display -> Home
 * screen is one key in it. Three kinds of firmware meet there:
 *
 *  - a single-app kit ("standalone" in its profile) has no home screen and
 *    leaves all of this alone;
 *  - a kit that names a home screen ("home", the minimal kit) opens on it the
 *    first boot after another kit ran, and from then on keeps what its owner
 *    picks while it stays on the board;
 *  - every other firmware with a home screen (the main one) shares the
 *    owner's pick, whatever ran in between.
 *
 * "home_kit" is a tag of the kit "home_view" belongs to now (absent = the
 * shared pick), "home_own" a copy of the shared pick, taken where it is
 * known to be the owner's: at a boot that found it in place, on the way out
 * to the other slot, and by a kit about to put its own home over it. The
 * copy is what brings the pick back after a kit with a home, and after a
 * v1.2.0 kit, which wrote the pad map over it on every first boot.
 *
 * Header-only and free of ESP includes for main/tests/test_kit_home.cpp. */

#include <cstdint>

namespace kit_home {

inline constexpr const char* kNs      = "cfg_display";
inline constexpr const char* kKeyView = "home_view";
inline constexpr const char* kKeyKit  = "home_kit";
inline constexpr const char* kKeyOwn  = "home_own";

/* crosspad::LauncherStyle: Grid, List, Pads. */
inline constexpr uint8_t kViewCount   = 3;
inline constexpr uint8_t kViewDefault = 2;
inline constexpr uint8_t kNoView      = 0xFF;

inline uint8_t tag(const char* id)
{
    uint8_t h = 0x9D;
    for (; *id; ++id) h = (uint8_t)((h ^ (uint8_t)*id) * 0x3B);
    return h ? h : (uint8_t)1;
}

/* The tag v1.2.0 wrote for the main firmware, and its default for a board
 * with no "home_kit": both mean the shared pick. */
inline uint8_t sharedTag() { return tag("full"); }

struct Kit {
    uint8_t tag;
    bool singleApp;
    int home; /* the profile's "home" as a LauncherStyle, -1 = names none */
};

/* At boot, after the settings were read. Returns the home screen to open on
 * (`view` unchanged when this kit has no say). */
template <class Store>
uint8_t atBoot(Store& store, const Kit& kit, uint8_t view)
{
    if (kit.singleApp) return view;

    const uint8_t shared = sharedTag();
    const uint8_t owner = store.readU8(kNs, kKeyKit, shared);
    uint8_t own = store.readU8(kNs, kKeyOwn, kNoView);
    auto keepOwn = [&](uint8_t v) {
        if (v != own) store.saveU8(kNs, kKeyOwn, v);
        own = v;
    };
    auto take = [&](uint8_t v, uint8_t ownerTag) {
        store.saveU8(kNs, kKeyView, v);
        store.saveU8(kNs, kKeyKit, ownerTag);
        return v;
    };

    if (kit.home >= 0) {
        if (owner == kit.tag) return view;
        if (owner == shared) keepOwn(view);
        return take((uint8_t)kit.home, kit.tag);
    }

    if (owner != shared) view = take(own < kViewCount ? own : kViewDefault, shared);
    keepOwn(view);
    return view;
}

/* On the way out to the other slot: a pick made since the boot is not in
 * "home_own" yet. */
template <class Store>
void beforeSwitch(Store& store, const Kit& kit, uint8_t view)
{
    if (kit.singleApp || kit.home >= 0) return;
    if (store.readU8(kNs, kKeyOwn, kNoView) != view) store.saveU8(kNs, kKeyOwn, view);
}

#ifdef CROSSPAD_FW_HOME_DEFAULT
inline Kit running()
{
#ifdef CROSSPAD_FW_KIT_ID
    const uint8_t t = tag(CROSSPAD_FW_KIT_ID);
#else
    const uint8_t t = sharedTag();
#endif
    return Kit{t, CROSSPAD_FW_STANDALONE_APP[0] != '\0', CROSSPAD_FW_HOME_DEFAULT};
}
#endif

}  // namespace kit_home
