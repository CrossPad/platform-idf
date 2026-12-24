// SPDX-License-Identifier: GPL-3.0-or-later
#include "card_feed.h"

#include "crosspad-gui/twin/twin_mirror.h"
#include "crosspad/live/CardServer.hpp"
#include "wrap_stats.h"

#include "EspTinyUsbMidiTransport.h"
#include "bsp_sdmmc.h"
#include "class/midi/midi_device.h"
#include "diskio_sdmmc.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "ff.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "tusb.h"

#include <atomic>
#include <cstdio>
#include <cstring>

using crosspad::live::CardServer;
using crosspad::live::kCardFrame;

namespace {

constexpr char     kRoot[] = "/sdcard";
constexpr char     kHelp[] = "/assets/docs/instructions.md";
constexpr size_t   kPackets = (kCardFrame + 2) / 3 * 4;    // a frame as USB MIDI event packets
constexpr size_t   kForOthers = 128;                       // of the port's FIFO: a note behind a file does not wait
constexpr int64_t  kPassUs = 500;                          // of the MIDI task's millisecond
constexpr uint32_t kStack = 6144;

CardServer &server();

/* The worker waits here for the port to send what it read. A computer that left takes
 * nothing more: without the stop() that wait has no end, with the file open. */
void wait_for_port()
{
    if (!twin_mirror_active()) server().stop();
    vTaskDelay(1);
}

CardServer &server()
{
    static CardServer s(kRoot, wait_for_port, kHelp);
    return s;
}

std::atomic<bool> s_running{false};

/* Reads the card for the computer, below everything that plays and draws. */
void worker(void *)
{
    for (;;) {
        if (!twin_mirror_active()) server().stop();
        while (server().work()) {}
        if (!server().on()) {
            s_running = false;
            // One that came back in between found this task still there.
            if (!server().on() || s_running.exchange(true)) break;
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    vTaskDeleteWithCaps(nullptr);
}

} // namespace

void card_feed_receive(const uint8_t *frame, size_t len)
{
    if (!twin_mirror_active() || !server().start()) return;
    server().onFrame(frame, len);
    if (s_running.exchange(true)) return;
    if (xTaskCreatePinnedToCoreWithCaps(worker, "card_feed", kStack, nullptr, 1, nullptr, 0, MALLOC_CAP_SPIRAM) != pdPASS) {
        s_running = false;
        server().stop();
    }
}

void card_feed_pump(void)
{
    if (!server().on() || !tud_midi_mounted() || MIDI_NAMESPACE::EspTinyUsbMidiTransport::txBlocked()) return;
    EXT_RAM_BSS_ATTR static uint8_t frame[kCardFrame], packets[kPackets];
    const int64_t begin = esp_timer_get_time();
    do {
        if (tud_midi_n_write_available(0) < kPackets + kForOthers) return;
        const size_t n = server().next(frame);
        if (!n) return;
        size_t at = 0;
        for (size_t i = 0; i < n; i += 3, at += 4) {
            const size_t left = n - i;
            packets[at] = left > 3 ? 0x4 : (uint8_t)(0x4 + left);      // SysEx goes on, or ends with 1..3 bytes
            packets[at + 1] = frame[i];
            packets[at + 2] = left > 1 ? frame[i + 1] : 0;
            packets[at + 3] = left > 2 ? frame[i + 2] : 0;
        }
        tud_midi_n_packet_write_n(0, packets, at / 4);
    } while (esp_timer_get_time() - begin < kPassUs);
}

/* ── What is written to the card ─────────────────────────────────────────── */

extern "C" {
FRESULT __real_f_open(FIL *, const TCHAR *, BYTE);
FRESULT __real_f_close(FIL *);
FRESULT __real_f_rename(const TCHAR *, const TCHAR *);
FRESULT __real_f_unlink(const TCHAR *);
}

namespace {

/* Always kept: a file may be opened before a computer follows and closed after. */
struct Writing { std::atomic<FIL *> file; char path[crosspad::live::kCardPath + 1]; };
EXT_RAM_BSS_ATTR Writing s_writing[CONFIG_FATFS_FS_LOCK];
portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

/// "0:/x" of FatFs as "/sdcard/x"; false for another drive than the card's.
bool on_card(const TCHAR *path, char (&out)[sizeof kRoot + crosspad::live::kCardPath + 1])
{
    const sdmmc_card_t *card = bsp_sdcard_get_handle();
    if (!card || path[0] != '0' + ff_diskio_get_pdrv_card(card) || path[1] != ':') return false;
    return snprintf(out, sizeof out, "%s%s", kRoot, path + 2) < (int)sizeof out;
}

/* Not inlined: their room on the stack is not taken while no computer follows. */
[[gnu::noinline]] void tell(void (CardServer::*what)(const char *), const TCHAR *path)
{
    char p[sizeof kRoot + crosspad::live::kCardPath + 1];
    if (server().on() && on_card(path, p)) (server().*what)(p);
}

[[gnu::noinline]] void tell_written(const TCHAR *path, uint32_t size)
{
    char p[sizeof kRoot + crosspad::live::kCardPath + 1];
    if (server().on() && on_card(path, p)) server().written(p, size);
}

[[gnu::noinline]] void tell_came(const TCHAR *path)
{
    FILINFO info;
    if (f_stat(path, &info) != FR_OK) return;
    if (info.fattrib & AM_DIR) tell(&CardServer::folderCame, path);
    else tell_written(path, (uint32_t)info.fsize);
}

} // namespace

extern "C" FRESULT __wrap_f_open(FIL *file, const TCHAR *path, BYTE mode)
{
    WRAP_STATS_HIT(f_open);
    const FRESULT r = __real_f_open(file, path, mode);
    if (r != FR_OK) return r;
    for (Writing &w : s_writing)
        if (w.file == file) w.file = nullptr;    // never closed: the card it was on is gone
    if (!(mode & FA_WRITE) || strlen(path) >= sizeof(Writing::path)) return r;
    Writing *mine = nullptr;
    portENTER_CRITICAL(&s_mux);
    for (Writing &w : s_writing)
        if (!w.file) { w.file = file; mine = &w; break; }
    portEXIT_CRITICAL(&s_mux);
    if (mine) strcpy(mine->path, path);          // nobody else has this file yet
    return r;
}

extern "C" FRESULT __wrap_f_close(FIL *file)
{
    WRAP_STATS_HIT(f_close);
    Writing *mine = nullptr;
    for (Writing &w : s_writing)
        if (w.file == file) { mine = &w; break; }
    const uint32_t size = mine ? (uint32_t)f_size(file) : 0;
    const FRESULT r = __real_f_close(file);
    if (mine) {
        if (r == FR_OK) tell_written(mine->path, size);
        mine->file = nullptr;
    }
    return r;
}

extern "C" FRESULT __wrap_f_rename(const TCHAR *from, const TCHAR *to)
{
    WRAP_STATS_HIT(f_rename);
    const FRESULT r = __real_f_rename(from, to);
    if (r == FR_OK && server().on()) {
        tell(&CardServer::removed, from);
        tell_came(to);
    }
    return r;
}

extern "C" FRESULT __wrap_f_unlink(const TCHAR *path)
{
    WRAP_STATS_HIT(f_unlink);
    const FRESULT r = __real_f_unlink(path);
    if (r == FR_OK) tell(&CardServer::removed, path);
    return r;
}
