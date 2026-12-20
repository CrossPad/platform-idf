/**
 * @file kit_verbs.cpp
 * @brief The kit and pad-model verbs: KIT_LIST, KIT_STATUS, KIT_SWAP_LOG,
 *        WAVE_STATUS, KIT_LOAD, KIT_PC, KIT_DELETE, PAD_INFO, PAD_MIX,
 *        KIT_SAVE_STATUS, KIT_SAVE (docs/subsystems/hil-testing.md), and
 *        hil_kit_load(), the SysEx door to KIT_LOAD.
 *
 * Run on the CDC drain loop and, for KIT_LOAD and KIT_STATUS, on the
 * companion's main task. The kit model is the LVGL thread's: a verb that
 * changes it answers first and posts the change there.
 */
#include "kit_verbs.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <strings.h>

#include "esp_attr.h"
#include "esp_log.h"

#include "crosspad-sampler/logic/kit_load_task.hpp"
#include "crosspad-sampler/waveform/waveform_cache.hpp"
#include "crosspad-sampler/waveform/waveform_loader.hpp"
#include "crosspad/kit/IKitManager.hpp"
#include "crosspad/kit/KitInfo.hpp"
#include "crosspad/pad/IPadMix.hpp"
#include "crosspad/platform/PlatformServices.hpp"
#include "hil_control.h"
#include "hil_text.h"
#include "lv_async_safe.h"
#include "midi_kit_pc.h"
#include "sample_player_port.h"

/* The log lines keep the tag they had in hil_control.cpp. */
static const char *TAG = "hil_control";

// The kit-selector "Load" path. Loading before APP_START Sampler keeps the
// pre-launch overlay from triggering, so scripts stay non-interactive.
static int s_pending_kit = -1;

static void async_kit_load(void *)
{
    // On the LVGL thread: hand the whole load to the background task.
    const bool busy = crosspad_sampler::kit_load_task_is_loading();
    crosspad_sampler::kit_load_task_start(false, s_pending_kit);
    // Say which of the two happened — a queued request must not read as a
    // started one.
    ESP_LOGI(TAG, "KIT_LOAD %d %s", s_pending_kit, busy ? "queued" : "started");
}

/* KIT_DELETE: the kit browser's delete, on the thread the browser runs it on. */
static int s_delete_kit = -1;

static void async_kit_delete(void *)
{
    auto *mgr = crosspad::getKitManager();
    const bool ok = mgr && mgr->removeKit(s_delete_kit);
    ESP_LOGI(TAG, "KIT_DELETE %d %s", s_delete_kit, ok ? "done" : "refused");
}

/* PAD_MIX / KIT_SAVE: a host mixer (crosspad-hil padmix) riding the current
 * kit's pad volumes the way the Pad Mixer app does, then writing kit.json.
 * The kit model is the LVGL thread's, so a set is parked here per pad --
 * newest wins, a held arrow key on the host coalesces -- and applied there,
 * only to the kit it was asked for. */
static std::atomic<int> s_mix_pending[KIT_PADS];   /* volume + 1; 0 = nothing pending */
static std::atomic<int> s_mix_kit{-1};
static std::atomic<bool> s_mix_posted{false};

static void mix_apply_pending(void)
{
    auto *mgr = crosspad::getKitManager();
    crosspad::KitInfo *kit = (mgr && mgr->getCurrentKitId() == s_mix_kit.load()) ? mgr->getCurrentKit() : nullptr;
    auto *mix = crosspad::getPlatformServices().padMix;
    for (int i = 0; i < KIT_PADS; ++i) {
        const int v = s_mix_pending[i].exchange(0);
        if (!v || !kit) continue;
        crosspad::Pad &pad = kit->pads[i];
        pad.volume = v - 1;
        pad.dirtyModified = true;   /* as the Pad Mixer marks it: the Sampler's save prompt offers it */
        if (mix) mix->setPadMix((uint8_t)i, pad.volume, pad.pan);
    }
}

static void async_pad_mix(void *)
{
    s_mix_posted.store(false);   /* first: a set arriving meanwhile posts again */
    mix_apply_pending();
}

static std::atomic<bool> s_kit_save_busy{false};
static std::atomic<int> s_kit_save_ok{-1};
static std::atomic<int> s_kit_save_kit{-1};

/* On the LVGL thread, where the Sampler's own save runs. */
static void async_kit_save(void *)
{
    mix_apply_pending();
    auto *mgr = crosspad::getKitManager();
    crosspad::KitInfo *kit = mgr ? mgr->getCurrentKit() : nullptr;
    bool ok = false;
    /* An unparsed kit carries sixteen empty pads: writing it would take every
     * sample out of the kit. */
    if (kit && kit->parsed && mgr->getCurrentKitId() == s_kit_save_kit.load() &&
        !crosspad_sampler::kit_load_task_is_loading()) {
        ok = mgr->saveKit(*kit);
        if (ok) {
            for (int i = 0; i < KIT_PADS; ++i) kit->pads[i].dirtyModified = false;
        }
    }
    s_kit_save_ok.store(ok ? 1 : 0);
    s_kit_save_busy.store(false);
    ESP_LOGI(TAG, "KIT_SAVE %d %s", s_kit_save_kit.load(), ok ? "done" : "failed");
}

/* SysEx 0x1D 0x0B: the same request the CDC verb makes, for the USB-audio
 * profile where there is no CDC to make it on. Same refusals, no reply. */
void hil_kit_load(int kitId)
{
    if (!g_kit_scan_done.load() || !crosspad::control::kitIdLoadable(kitId)) {
        ESP_LOGW(TAG, "KIT_LOAD %d refused (scan=%d)", kitId, g_kit_scan_done.load() ? 1 : 0);
        return;
    }
    s_pending_kit = kitId;
    lv_async_call_locked(async_kit_load, nullptr);
}

/* The last kit loads, one row each, oldest first: when they were asked for,
 * how long the parse and the pad loop took, which pads waited for their voice
 * to end, and what the engine skipped meanwhile. A swap that sounded wrong
 * becomes numbers here. */
static void handle_kit_swap_log(void (*cdc_reply)(const char *text))
{
    /* Static, both of them: this runs on the main task's stack, which the
     * CDC drain loop keeps small. One record at a time — a ring's worth of
     * them was 1.2 kB of internal RAM for a verb that prints. */
    static crosspad_sampler::KitSwapRecord r;
    EXT_RAM_BSS_ATTR static char out[512];
    static const char* const kWhy[] = {"-", "parse", "none_readable"};   /* KitLoadWhy */
    const int n = crosspad_sampler::kit_load_task_swap_log_count();
    for (int i = 0; i < n; ++i) {
        if (!crosspad_sampler::kit_load_task_swap_log(i, &r)) break;
        size_t len = snprintf(out, sizeof(out),
                              "KITSWAP: seq=%u kit=%d ok=%d req_ms=%u parse_ms=%u done_ms=%u "
                              "gated_blocks=%u gate_max_us=%u gate_total_us=%u gate_count=%u "
                              "underruns=%u noblock=%u deferred=0x%04x forced=0x%04x "
                              "dropped_hits=%u late_hits=%u rt_gap_max_us=%u "
                              "stream_fopens=%u bg_pass_max_us=%u fopen_max_us=%u "
                              "stream_kb=%u loader_kb=%u empty=0x%04x failed=0x%04x why=%s pads=",
                              (unsigned)r.seq, r.kitId, r.ok ? 1 : 0, (unsigned)r.reqMs,
                              (unsigned)r.parseMs, (unsigned)r.doneMs,
                              (unsigned)r.engine.gatedBlocks, (unsigned)r.engine.gateMaxUs,
                              (unsigned)r.engine.gateTotalUs, (unsigned)r.engine.gateCount,
                              (unsigned)r.engine.underruns, (unsigned)r.engine.noFreeBlock,
                              (unsigned)r.deferred, (unsigned)r.forced,
                              (unsigned)r.engine.droppedHits, (unsigned)r.engine.lateHits,
                              (unsigned)r.engine.rtGapMaxUs, (unsigned)r.engine.streamFopens,
                              (unsigned)r.engine.bgPassMaxUs, (unsigned)r.engine.fopenMaxUs,
                              (unsigned)r.engine.streamKb, (unsigned)r.engine.loaderKb,
                              (unsigned)r.empty, (unsigned)r.failed, kWhy[(unsigned)r.why < sizeof kWhy / sizeof kWhy[0] ? (unsigned)r.why : 0]);
        for (int p = 0; p < 16 && len < sizeof(out) - 12; ++p) {
            len += snprintf(out + len, sizeof(out) - len, "%s%d", p ? "," : "",
                            (int)r.padDoneMs[p]);
        }
        snprintf(out + len, sizeof(out) - len, "\r\n");
        cdc_reply(out);
    }
    /* Since boot: preloads read around stdio as one CMD18 per 4 kB, and the
     * ones that fell back to it (no DMA-capable RAM, or no fd position). */
    snprintf(out, sizeof(out), "KITSWAP: io staged=%u fallback=%u\r\n",
             (unsigned)g_port_staged, (unsigned)g_port_stage_fallback);
    cdc_reply(out);
    snprintf(out, sizeof(out), "KITSWAP: end count=%d\r\n", n);
    cdc_reply(out);
}

/* Whether a load is in flight and what waits behind it. KIT_LIST's current=
 * cannot tell "loading" from "the request went nowhere". */
static void handle_kit_status(void (*cdc_reply)(const char *text))
{
    char reply[160];
    hil_text_kit_status(reply, sizeof(reply),
                        crosspad::control::readKitStatus(crosspad_sampler::kit_load_task_is_loading(),
                                                         crosspad_sampler::kit_load_task_pending_kit()));
    cdc_reply(reply);
}

/* Waveform cache coverage per sample layer: which pad:layer the panel would
 * draw empty, plus the loader's counters. */
static void handle_wave_status(void (*cdc_reply)(const char *text))
{
    crosspad_sampler::WaveformLoaderStats loader;
    crosspad_sampler::waveform_loader_get_stats(&loader);

    /* In PSRAM: this board boots with a couple of hundred bytes of
     * internal RAM to spare, and a reply buffer is read and written
     * only from the CDC loop, never with the cache off. */
    EXT_RAM_BSS_ATTR static crosspad::control::WaveStatus st;
    EXT_RAM_BSS_ATTR static char out[1024];
    /* A cache lookup per layer: resolving a path stats the card, and this is
     * the prio-1 main loop. */
    crosspad::control::readWaveCoverage(st, crosspad_sampler::waveform_cache_contains);
    crosspad::control::setWaveLoader(st, loader, crosspad_sampler::waveform_loader_is_running());
    hil_text_wave_status(out, sizeof(out), st);
    cdc_reply(out);
}

static void handle_kit_list(void (*cdc_reply)(const char *text))
{
    auto *mgr = crosspad::getKitManager();
    if (!mgr) {
        cdc_reply("ERR no kit manager\r\n");
        return;
    }
    if (!g_kit_scan_done.load()) {
        /* A bare "ERR …", not a "KITS: ERR …" row: the host's multi-line reader
         * accepts an ERR line *in place of* the first row and finishes there,
         * so a scenario gets an error at once instead of idling out the read
         * waiting for a "KITS: end" that is not coming. */
        cdc_reply("ERR scanning\r\n");
        return;
    }
    /* Multi-line, like APP_VERSIONS: one line per batch of kits, then
     * "KITS: end count=N current=M". A single line has been outgrown twice —
     * 256 bytes silently listed the first 17 of 43, then 1024 listed 77 of 83 —
     * and each time the truncation was invisible, so a kit that was on the card
     * and in memory looked like a kit that had failed to copy. */
    /* In PSRAM: this board boots with a couple of hundred bytes of
     * internal RAM to spare, and a reply buffer is read and written
     * only from the CDC loop, never with the cache off. */
    EXT_RAM_BSS_ATTR static char out[512];
    HilKitListText text{out, sizeof(out), 0, 0, cdc_reply};
    hil_text_kit_list_begin(text);
    int listed = 0;
    crosspad::control::readKitList(*mgr, [&text, &listed](const crosspad::control::KitListRow &row) {
        if (!row.removed) ++listed;
        hil_text_kit_list_add(text, row);
    });
    /* count= is what was listed, so a host can tell a dropped line from a
     * deleted kit (its id stays, blank). */
    hil_text_kit_list_end(text, listed, mgr->getCurrentKitId());
}

/* One function per verb, never inlined: they run on the 5 kB main task under
 * hil_control_handle_cdc()'s frame, and one merged frame would hold every
 * verb's buffers at once. */

__attribute__((noinline)) static bool verb_kit_list(const char *cmd, void (*cdc_reply)(const char *text))
{
    if (strncmp(cmd, "KIT_LIST", 8) == 0) {
        handle_kit_list(cdc_reply);
        return true;
    }
    return false;
}

__attribute__((noinline)) static bool verb_kit_status(const char *cmd, void (*cdc_reply)(const char *text))
{
    if (strncmp(cmd, "KIT_STATUS", 10) == 0) {
        handle_kit_status(cdc_reply);
        return true;
    }
    return false;
}

__attribute__((noinline)) static bool verb_kit_swap_log(const char *cmd, void (*cdc_reply)(const char *text))
{
    if (strncmp(cmd, "KIT_SWAP_LOG", 12) == 0) {
        handle_kit_swap_log(cdc_reply);
        return true;
    }
    return false;
}

__attribute__((noinline)) static bool verb_wave_status(const char *cmd, void (*cdc_reply)(const char *text))
{
    if (strncmp(cmd, "WAVE_STATUS", 11) == 0) {
        handle_wave_status(cdc_reply);
        return true;
    }
    return false;
}

__attribute__((noinline)) static bool verb_kit_load(const char *cmd, void (*cdc_reply)(const char *text))
{
    int a = -1;
    if (sscanf(cmd, "KIT_LOAD %d", &a) == 1 && a >= 0) {
        if (!g_kit_scan_done.load()) {
            /* getKitCount() below reads the vector the scan is growing, and the
             * id a caller quotes came from a listing that is not final yet. */
            cdc_reply("ERR scanning\r\n");
            return true;
        }
        if (!crosspad::control::kitIdLoadable(a)) {
            cdc_reply("ERR bad kit id\r\n");
            return true;
        }
        s_pending_kit = a;
        cdc_reply("OK\r\n");   /* reply first: the post wakes LVGL work that preempts this task */
        lv_async_call_locked(async_kit_load, nullptr);
        return true;
    }
    return false;
}

/* KIT_PC [ON|OFF|MODE off|flat|group|CH 0..16|MAP [first] [count]|ECHO on|off]:
 * what a
 * host's Program Change does to the kit, and the map a host can read off its
 * own listing (main/midi_kit_pc.cpp). Bare KIT_PC answers the state and the
 * counters -- without them "I sent a program change and nothing happened"
 * has no answer. MAP answers a window, because 121 kits do not fit one
 * reply: the CDC FIFO is 256 bytes and cdc_reply chunks at 128. */
__attribute__((noinline)) static bool verb_kit_pc(const char *cmd, void (*cdc_reply)(const char *text))
{
    if (strncmp(cmd, "KIT_PC", 6) == 0 && (cmd[6] == 0 || cmd[6] == ' ')) {
        const char *arg = cmd + 6;
        while (*arg == ' ') ++arg;
        EXT_RAM_BSS_ATTR static char line[456];
        if (!*arg) {
            kit_change_status_line(line, sizeof(line) - 3);
            strcat(line, "\r\n");
            cdc_reply(line);
            return true;
        }
        /* One word at a time, case-insensitively: the usage line writes these
         * lower case (`MODE off|flat|group`) and a person copying it, or a host
         * script with its own habit, should not be answered with an error for
         * the difference. sscanf takes the word and nothing but the word, so a
         * stray space at the end of the line cannot turn FLAT into an error. */
        char word[8];
        if (sscanf(arg, "%7s", word) == 1 && strcasecmp(word, "ON") == 0) {
            kit_change_set_mode(KIT_PC_FLAT);
            cdc_reply("OK\r\n");
            return true;
        }
        if (sscanf(arg, "%7s", word) == 1 && strcasecmp(word, "OFF") == 0) {
            kit_change_set_mode(KIT_PC_OFF);
            cdc_reply("OK\r\n");
            return true;
        }
        if (strncmp(arg, "MODE", 4) == 0) {
            const char *m = arg + 4;
            while (*m == ' ') ++m;
            if (!*m) kit_change_set_mode(KIT_PC_FLAT);
            else if (sscanf(m, "%7s", word) != 1) {
                cdc_reply("ERR KIT_PC MODE off|flat|group\r\n");
                return true;
            } else if (strcasecmp(word, "OFF") == 0) kit_change_set_mode(KIT_PC_OFF);
            else if (strcasecmp(word, "FLAT") == 0) kit_change_set_mode(KIT_PC_FLAT);
            else if (strcasecmp(word, "GROUP") == 0) kit_change_set_mode(KIT_PC_GROUP);
            else { cdc_reply("ERR KIT_PC MODE off|flat|group\r\n"); return true; }
            cdc_reply("OK\r\n");
            return true;
        }
        {
            int ch = -1;
            if (sscanf(arg, "CH %d", &ch) == 1 && ch >= 0 && ch <= 16) {
                kit_change_set_channel(ch);
                cdc_reply("OK\r\n");
                return true;
            }
        }
        if (strncasecmp(arg, "ECHO", 4) == 0 && (arg[4] == 0 || arg[4] == ' ')) {
            /* On by default, not persisted: the same shape as the Control Change
             * map, a property of the session a host is in rather than something a
             * board remembers across a reboot. Turning it back on starts from where
             * the board is now, so the switch itself is not an announcement. */
            const char *onoff = arg + 4;
            while (*onoff == ' ') ++onoff;
            if (strcasecmp(onoff, "ON") == 0) kit_pc_set_echo(1);
            else if (strcasecmp(onoff, "OFF") == 0) kit_pc_set_echo(0);
            else { cdc_reply("ERR KIT_PC ECHO on|off\r\n"); return true; }
            cdc_reply("OK\r\n");
            return true;
        }
        if (strncmp(arg, "MAP", 3) == 0) {
            if (!g_kit_scan_done.load()) {
                /* Same refusal as KIT_LIST: the scan is growing the vector this
                 * would walk. */
                cdc_reply("ERR scanning\r\n");
                return true;
            }
            const char *a = arg + 3;
            while (*a == ' ') ++a;
            int first = 0, count = 12;
            if (*a) {
                if (sscanf(a, "%d %d", &first, &count) < 1) {
                    cdc_reply("ERR KIT_PC MAP [first] [count]\r\n");
                    return true;
                }
            }
            if (first < 0) first = 0;
            if (count < 1) count = 1;
            if (count > 40) count = 40;    /* one line the host can read whole */
            /* One line per entry, as KIT_LIST answers: a reply the FIFO splits
             * must not lose the middle of a row, and the end line says what is
             * left to ask for. */
            const int total = kit_change_map_total();
            int shown = 0;
            for (int p = first; p < first + count && p < total; ++p) {
                char row[124];
                if (!kit_change_map_row(p, row, sizeof(row) - 3)) break;
                strcat(row, "\r\n");
                cdc_reply(row);
                ++shown;
            }
            snprintf(line, sizeof(line) - 3, "KITPCMAP: end first=%d total=%d shown=%d",
                     first, total, shown);
            strcat(line, "\r\n");
            cdc_reply(line);
            return true;
        }
        cdc_reply("ERR KIT_PC [ON|OFF|MODE off|flat|group|CH 0..16|MAP [first] [count]|ECHO on|off]\r\n");
        return true;
    }
    return false;
}

/* KIT_DELETE id name -- a kit of the user's own (USER: the Slicer's)
 * off the card and out of the list, as the kit browser's "delete this
 * kit". The name must be the id's, so an id from an old listing never
 * takes another kit; a LEGACY kit and the one playing are refused. The
 * removal runs on the LVGL thread, as the browser's; KIT_LIST says when
 * it is gone. */
__attribute__((noinline)) static bool verb_kit_delete(const char *cmd, void (*cdc_reply)(const char *text))
{
    int a = -1;
    {
        EXT_RAM_BSS_ATTR static char name[64];
        if (sscanf(cmd, "KIT_DELETE %d %63[^\r\n]", &a, name) == 2) {
            auto *mgr = crosspad::getKitManager();
            const crosspad::KitInfo *kit = (mgr && g_kit_scan_done.load() && a >= 0 && a < mgr->getKitCount())
                                               ? mgr->getKit(a) : nullptr;
            const char *err = nullptr;
            if (!kit || kit->path.empty())           err = "ERR bad kit id\r\n";
            else if (kit->name != name)              err = "ERR name\r\n";
            else if (!kit->isUser())                 err = "ERR not_user\r\n";
            else if (a == mgr->getCurrentKitId())    err = "ERR playing\r\n";
            if (err) { cdc_reply(err); return true; }
            s_delete_kit = a;
            cdc_reply("OK\r\n");
            lv_async_call_locked(async_kit_delete, nullptr);
            return true;
        }
    }
    return false;
}

__attribute__((noinline)) static bool verb_pad_info(const char *cmd, void (*cdc_reply)(const char *text))
{
    int a = -1;
    if (sscanf(cmd, "PAD_INFO %d", &a) == 1 && a >= 0 && a < 16) {
        /* What the kit model holds for a pad: a wrong stored path vs an
         * engine that refused it. */
        auto *mgr = crosspad::getKitManager();
        auto *kit = mgr ? mgr->getCurrentKit() : nullptr;
        if (!kit) {
            cdc_reply("ERR no kit\r\n");
            return true;
        }
        auto &pad = kit->pads[a];
        EXT_RAM_BSS_ATTR static char reply[512];
        int n = snprintf(reply, sizeof(reply),
                         "PADINFO: idx=%d num=%u kit=%s vol=%d pan=%d mode=%u dirty=%d count=%u",
                         a, (unsigned)pad.number, kit->path.c_str(), pad.volume, pad.pan,
                         (unsigned)pad.playbackMode, pad.dirty ? 1 : 0,
                         (unsigned)pad.sampleCount);
        for (uint8_t i = 0; i < pad.sampleCount && n < (int)sizeof(reply) - 80; ++i) {
            n += snprintf(reply + n, sizeof(reply) - n, " | [%u] '%s' %u..%u",
                          (unsigned)i, pad.samples[i].sample.c_str(),
                          (unsigned)pad.samples[i].start, (unsigned)pad.samples[i].end);
        }
        snprintf(reply + n, sizeof(reply) - n, "\r\n");
        cdc_reply(reply);
        return true;
    }
    return false;
}

/* PAD_MIX: the current kit's sixteen volumes, "PADMIX: kit=… max=…
 * loading=… name=…", a row per pad, "PADMIX: end count=16". PAD_MIX pad
 * vol: that pad's volume, in the kit's units (0..127, a pitched kit
 * 0..100), into the kit and straight to the engine -- the Pad Mixer
 * app's fader, not saved until KIT_SAVE. */
__attribute__((noinline)) static bool verb_pad_mix(const char *cmd, void (*cdc_reply)(const char *text))
{
    int a = -1, b = -1;
    if (strncmp(cmd, "PAD_MIX", 7) == 0 && (cmd[7] == 0 || cmd[7] == ' ')) {
        auto *mgr = crosspad::getKitManager();
        if (!g_kit_scan_done.load()) { cdc_reply("ERR scanning\r\n"); return true; }
        crosspad::KitInfo *kit = mgr ? mgr->getCurrentKit() : nullptr;
        if (!kit) { cdc_reply("ERR no kit\r\n"); return true; }
        const int kitId = mgr->getCurrentKitId();
        const int max = kit->engine == crosspad::KitEngine::Pitched ? 100 : 127;
        if (cmd[7] == ' ') {
            if (sscanf(cmd + 8, "%d %d", &a, &b) != 2 || a < 0 || a >= KIT_PADS || b < 0 || b > max) {
                cdc_reply("ERR args\r\n");
                return true;
            }
            if (crosspad_sampler::kit_load_task_is_loading()) { cdc_reply("ERR loading\r\n"); return true; }
            if (s_mix_kit.exchange(kitId) != kitId) {
                for (auto &p : s_mix_pending) p.store(0);   /* parked for a kit that is gone */
            }
            s_mix_pending[a].store(b + 1);
            cdc_reply("OK\r\n");   /* reply first: the post wakes LVGL work that preempts this task */
            if (!s_mix_posted.exchange(true)) lv_async_call_locked(async_pad_mix, nullptr);
            return true;
        }
        EXT_RAM_BSS_ATTR static char line[192];
        snprintf(line, sizeof(line), "PADMIX: kit=%d max=%d loading=%d name=%s\r\n", kitId, max,
                 crosspad_sampler::kit_load_task_is_loading() ? 1 : 0, kit->name.c_str());
        cdc_reply(line);
        for (int i = 0; i < KIT_PADS; ++i) {
            const crosspad::Pad &pad = kit->pads[i];
            const int pending = s_mix_kit.load() == kitId ? s_mix_pending[i].load() : 0;
            const char *sample = pad.sampleCount && !pad.samples.empty() ? pad.samples[0].sample.c_str() : "-";
            const char *slash = strrchr(sample, '/');
            snprintf(line, sizeof(line), "PADMIX: pad=%d vol=%d pan=%d sample=%s\r\n", i,
                     pending ? pending - 1 : pad.volume, pad.pan, slash ? slash + 1 : sample);
            cdc_reply(line);
        }
        cdc_reply("PADMIX: end count=16\r\n");
        return true;
    }
    return false;
}

/* KIT_SAVE: the current kit, pads and all, into its kit.json -- the
 * Sampler's save, on the LVGL thread. OK = queued; KIT_SAVE_STATUS says
 * "KITSAVE: busy=0|1 ok=-1|0|1 kit=N" once it is written. */
__attribute__((noinline)) static bool verb_kit_save(const char *cmd, void (*cdc_reply)(const char *text))
{
    if (strcmp(cmd, "KIT_SAVE_STATUS") == 0) {
        char reply[64];
        snprintf(reply, sizeof(reply), "KITSAVE: busy=%d ok=%d kit=%d\r\n", s_kit_save_busy.load() ? 1 : 0,
                 s_kit_save_ok.load(), s_kit_save_kit.load());
        cdc_reply(reply);
        return true;
    }
    if (strcmp(cmd, "KIT_SAVE") == 0) {
        auto *mgr = crosspad::getKitManager();
        if (!g_kit_scan_done.load()) { cdc_reply("ERR scanning\r\n"); return true; }
        if (!mgr || !mgr->getCurrentKit()) { cdc_reply("ERR no kit\r\n"); return true; }
        if (crosspad_sampler::kit_load_task_is_loading()) { cdc_reply("ERR loading\r\n"); return true; }
        if (s_kit_save_busy.exchange(true)) { cdc_reply("ERR busy\r\n"); return true; }
        s_kit_save_kit.store(mgr->getCurrentKitId());
        s_kit_save_ok.store(-1);
        cdc_reply("OK\r\n");
        lv_async_call_locked(async_kit_save, nullptr);
        return true;
    }
    return false;
}

/* In the order hil_control_handle_cdc() tried them. */
bool kit_verbs_handle(const char *cmd, void (*reply)(const char *text))
{
    return verb_kit_list(cmd, reply)
        || verb_kit_status(cmd, reply)
        || verb_kit_swap_log(cmd, reply)
        || verb_wave_status(cmd, reply)
        || verb_kit_load(cmd, reply)
        || verb_kit_pc(cmd, reply)
        || verb_kit_delete(cmd, reply)
        || verb_pad_info(cmd, reply)
        || verb_pad_mix(cmd, reply)
        || verb_kit_save(cmd, reply);
}
