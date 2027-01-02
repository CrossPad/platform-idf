/**
 * @file fw_host.h
 * @brief What crosspad-fw asks of the firmware it is built into.
 *
 * Each firmware defines one `const FwHost fw_host = {...}`: a constant in
 * flash, so there is nothing to register and no order of init to get wrong.
 * It also defines fw_image_desc_running() (its CPFI, fw_image_desc.h).
 *
 * Every hook but `project` may be null; what null means is said at each.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

struct FwHost {
    /** The project name of the images this board's slots take: a package with
     *  another one is refused (WrongProject). */
    const char *project;

    /** Between two pieces of a bulk read off the card, `weight` pieces long:
     *  who plays from the card goes first. Null: nobody does. Any task. */
    void (*cardYield)(uint32_t weight);

    /** The Authorization header for a request to `url`, false for none; *gen
     *  names the link it belongs to and comes back when the server refused it.
     *  Null: no account. Any task. */
    bool (*authHeader)(const char *url, char *out, size_t n, uint32_t *gen);
    void (*authRejected)(uint32_t gen);

    /** Why nothing may be installed just now, null when it may. Null: always.
     *  On the installing task. */
    const char *(*installRefusal)();
    /** Playback that cannot run beside a flash write stops: true when it was
     *  running, and engineResume() is owed. Both null: nothing to stop. On the
     *  install task. */
    bool (*enginePause)();
    void (*engineResume)();

    /** This firmware is about to hand the board to the other slot; may write
     *  NVS. Null: nothing to note. On the switching task. */
    void (*beforeSwitch)();

    /** The kit and version updates are looked for. Null: the running image's.
     *  A copy in RAM: asked from a PSRAM stack, which must not read flash. */
    const char *(*updateKit)();
    const char *(*updateVersion)();
    /** Nobody is using the board, a check nobody asked for may run. Null: never.
     *  Short and non-blocking: a worker job polls it. */
    bool (*idle)();
    /** The boot is still loading; the boot's check waits. Null: it is not. */
    bool (*settling)();
    /** This boot makes no checks of its own (network mode). Null: it does. */
    bool (*noBackgroundChecks)();
    /** A check finished: the newest update, "" for none. May write NVS. */
    void (*latestChanged)(const char *version);
    /** How often the catalog is asked for again when no answer came, before
     *  the check or download has failed: the first request after the radio
     *  has started stalls now and then. */
    uint8_t catalogRetries;
    /** Nothing plays beside a download or an install: the card is read and
     *  written in long blocks from internal RAM (32 kB for as long as it takes),
     *  many times faster than in 4 kB pieces of PSRAM. False: internal RAM and
     *  the card are left to who plays. */
    bool bulkCard;
    /** The connection of the last check or download stays open this long for the
     *  next one, which then starts about 2 s sooner. 0: it ends with its job. */
    uint32_t keepConnectionMs;
    /** A kit's 96x96 icon when its package has none, heap_caps memory the caller
     *  frees; null for a kit it does not know. Null: there are none. */
    uint8_t *(*largeIcon)(const char *kit);
};

/** One piece of card work of a host with `bulkCard`. */
inline constexpr size_t FW_CARD_BLOCK = 32 * 1024;

extern const FwHost fw_host;

/** FwHost::cardYield. */
void fw_card_yield(uint32_t weight);
