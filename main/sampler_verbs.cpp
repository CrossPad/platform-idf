/**
 * @file sampler_verbs.cpp
 * @brief The sample-engine verbs: SMPL_PACE, SMPL_STALL, SMPL_LAST, SMPL_POOL,
 *        ARENA, INST_LOAD, INST_RELEASE, INST_STATUS, PITCHED_STATUS,
 *        PITCHED_CAP, PITCHED_BENCH, SMPL_POLY, SMPL_PEAK, SMPL_PITCH,
 *        SMPL_LOOPS, SMPL_ENGINE, SMPL_BKG, SMPL_PREVIEW, SMPL_PREVIEW_STOP
 *        (docs/subsystems/hil-testing.md).
 *
 * Run on the CDC drain loop and, for the read forms on the companion's
 * allow-list (SMPL_PEAK, SMPL_ENGINE, SMPL_POLY), on the companion's main
 * task. PITCHED_BENCH answers from a task of its own.
 */
#include "sampler_verbs.h"

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <string>

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#if CONFIG_CROSSPAD_SAMPLER_MARCEL
#include "MarcelSampleNode.hpp"
#include "ml_smpl_stream_ply.h"
#endif
#include "IdfAudioModule.hpp"
#include "PitchedKitPort.hpp"
#include "PitchedSampleNode.hpp"
#include "SamplerEnginePort.hpp"
#include "SamplerPlatformPort.hpp"
#include "audio/audio_task.h"
#include "crosspad-sampler/logic/kit_load_task.hpp"
#include "crosspad/dsp/FftFactory.hpp"
#include "crosspad/dsp/PortableFft.hpp"
#include "crosspad/instrument/IInstrumentHost.hpp"
#include "crosspad/instrument/SampleBank.hpp"
#include "crosspad/kit/IKitManager.hpp"
#include "crosspad/kit/KitInfo.hpp"
#include "crosspad/platform/PlatformServices.hpp"
#include "engine_arena.hpp"
#include "engine_handoff.h"
#include "hil_control.h"
#include "hil_text.h"
#include "instrument_host.h"
#include "lv_async_safe.h"
#include "sample_player_port.h"

/* The log lines keep the tag they had in hil_control.cpp. */
static const char *TAG = "hil_control";


#if CONFIG_CROSSPAD_SAMPLER_MARCEL
/* Free sample slots of whichever engine holds the kit (-1: none does). */
int hil_free_slots(void)
{
    const int n = native_sampler_free_slots();
    return n >= 0 ? n : marcel_engine_free_slots();
}
#else
int hil_free_slots(void) { return native_sampler_free_slots(); }
#endif

/* Last eight note-ons the engine executed, with the STM's last decoded press
 * beside them — pad 8 sounding like pad 4 is one or the other. */
static void handle_smpl_last(void (*cdc_reply)(const char *text))
{
    EXT_RAM_BSS_ATTR static char out[640];
    EXT_RAM_BSS_ATTR static uint32_t s_lastBytes, s_lastMs;
    const uint32_t total = g_engine_last_count.load();
    const uint32_t n = total < 8 ? total : 8;
    const uint32_t bytes = g_port_stream_bytes.load(std::memory_order_relaxed);
    const uint32_t nowMs = (uint32_t)(esp_timer_get_time() / 1000);
    const uint32_t dMs = s_lastMs ? nowMs - s_lastMs : 0;
    size_t len = snprintf(out, sizeof(out), "SMPLLAST: stm_presses=%u stm_note=%u stm_pad=%d engine_total=%u events=",
                          (unsigned)g_hil_stm_press_count.load(), (unsigned)g_hil_stm_last_note.load(),
                          (int)(int8_t)g_hil_stm_last_pad.load() == -1 ? -1 : (int)g_hil_stm_last_pad.load(),
                          (unsigned)total);
    for (uint32_t i = 0; i < n; ++i) {
        const EngineNoteEvent &e = g_engine_last[(total - n + i) % 8];
        len += snprintf(out + len, sizeof(out) - len, "%s%u:%u@%u", i ? "," : "", e.note, e.wavIdx, (unsigned)e.ms);
    }
    snprintf(out + len, sizeof(out) - len,
             " opens=%u/%u(%s) seeks=%u/%u(%s) reads=%u/%u(%s) closes=%u/%u(%s) defer=%u/%u evict=%u"
             " lat_us last=%u avg=%u max=%u n=%u"
             " stream_staged=%u stream_fb=%u stream_kbps=%u stream_read_max_us=%u late_max_ms=%u late_lost=%u pf=%u/%u win_max_us=%u"
             " pool_fixed=0\r\n",
             (unsigned)g_port_opens.audio_bg, (unsigned)g_port_opens.other, g_port_opens.lastOther,
             (unsigned)g_port_seeks.audio_bg, (unsigned)g_port_seeks.other, g_port_seeks.lastOther,
             (unsigned)g_port_reads.audio_bg, (unsigned)g_port_reads.other, g_port_reads.lastOther,
             (unsigned)g_port_closes.audio_bg, (unsigned)g_port_closes.other, g_port_closes.lastOther,
             (unsigned)g_port_defer, (unsigned)g_port_defer_lost, (unsigned)g_port_evict,
             (unsigned)g_note_lat_last_us.load(),
             (unsigned)(g_note_lat_count.load() ? g_note_lat_sum_us.load() / g_note_lat_count.load() : 0),
             (unsigned)g_note_lat_max_us.load(), (unsigned)g_note_lat_count.load(),
             (unsigned)g_port_stream_staged, (unsigned)g_port_stream_fb,
             (unsigned)(dMs ? (bytes - s_lastBytes) / dMs : 0),   /* B/ms = kB/s */
             (unsigned)g_port_stream_read_max_us, (unsigned)g_late_max_ms, (unsigned)g_late_lost,
             (unsigned)g_port_pf_hits, (unsigned)g_port_pf_misses, (unsigned)g_reload_win_max_us);
    /* Rate, worst read and held hits since the previous SMPLLAST. */
    s_lastBytes = bytes;
    s_lastMs = nowMs;
    g_port_stream_read_max_us = 0;
    g_late_max_ms = 0;
    g_late_lost = 0;
    g_reload_win_max_us = 0;
    cdc_reply(out);
}

/* PITCHED_BENCH answers from its own task, after the verb returned: where
 * its rows go. */
EXT_RAM_BSS_ATTR static void (*s_bench_reply)(const char *text);

/* ── PITCHED_BENCH ─────────────────────────────────────────────────── */
/* The measurement behind the design's rejection of a per-voice phase vocoder:
 * what an FFT and an IFFT actually cost on this silicon against the 1.45 ms
 * block, beside what a Hermite voice costs. It also checks the FFT core
 * settled on (esp-dsp when its twiddle table could be built) against
 * crosspad-core's PortableFft on the same data.
 *
 * It runs on its own task, not the CDC drain loop: that stack has about a kB
 * of headroom and the one-shot table init's first ESP_LOGI trips the stack
 * canary on it. The reply is therefore asynchronous — the verb returns at once
 * and the rows arrive as they are measured. All temporaries come from PSRAM:
 * the FFT buffers because the aes3 kernel wants 16-byte alignment and nobody's
 * stack is 96 kB, the voice zone because it is a second of audio. */

/* One render block, in frames — the RT budget everything here is compared to. */
static constexpr uint32_t kBenchFrames = 64;
/* Voices are re-armed every this many blocks: at ~1.5x a 1 s zone lasts about
 * 460 blocks, so the voices must be restarted before they run out. */
static constexpr int kBenchRearmBlocks = 128;
/* Iteration bounds. The upper one is what keeps a run inside a sane host
 * timeout, given the tick this task yields per iteration. */
static constexpr int kBenchMinIters = 1;
static constexpr int kBenchMaxIters = 500;
static constexpr int kBenchDefaultIters = 20;
/* Synthetic zone: one second of C4 at root 60, played from root+7 so the read
 * increment is not 1.0. */
static constexpr double kBenchZoneHz = 261.63;
static constexpr float  kBenchZoneRoot = 60.0f;
static constexpr double kBenchZoneAmp = 12000.0;
static constexpr uint8_t kBenchFirstNote = 67;

static void *bench_alloc(size_t bytes)
{
    return heap_caps_aligned_alloc(16, (bytes + 15u) & ~(size_t)15, MALLOC_CAP_SPIRAM);
}

static void bench_free(void *p) { heap_caps_free(p); }

/* FftMemory's allocator takes the alignment esp-dsp's aes3 kernel wants; the
 * bench already allocates at 16, which is that alignment. */
static void *bench_fft_alloc(size_t bytes, size_t align)
{
    if (align < 16) align = 16;
    return heap_caps_aligned_alloc(align, (bytes + align - 1u) & ~(align - 1u), MALLOC_CAP_SPIRAM);
}

static void bench_row(const char *name, double us)
{
    char line[64];
    snprintf(line, sizeof(line), "BENCH: %s=%.2f\r\n", name, us);
    s_bench_reply(line);
}

static void handle_pitched_bench(int iters)
{
    constexpr uint32_t kMaxN = 4096;                 /* largest size benched */
    const size_t floats = (size_t)kMaxN * 2;         /* interleaved [re, im] */

    float *ref  = (float *)bench_alloc(floats * sizeof(float));
    float *work = (float *)bench_alloc(floats * sizeof(float));
    float *cmp  = (float *)bench_alloc(floats * sizeof(float));
    if (!ref || !work || !cmp) {
        bench_free(ref); bench_free(work); bench_free(cmp);
        s_bench_reply("BENCH: ERR no PSRAM\r\n");
        return;
    }

    /* Random input scaled by 1/sqrt(N): the spectrum then sits at unit scale,
     * so fft_maxdiff is an absolute number that means what it looks like. */
    const float amp = 1.0f / 64.0f;
    unsigned seed = 12345u;
    for (size_t i = 0; i < floats; ++i) {
        seed = seed * 1103515245u + 12345u;
        ref[i] = amp * ((float)((seed >> 16) & 0x7FFF) / 16383.5f - 1.0f);
    }

    /* The one FFT this process uses -- created by the kit port on the first
     * pitched load, so on a board that has not loaded one yet this call is what
     * builds it. Its table memory is the verb's own aligned PSRAM; core keeps
     * whichever backend it settles on for the life of the process. */
    crosspad::IFft *cur = crosspad::currentFft();
    if (!cur) {
        crosspad::FftMemory mem;
        mem.alloc = bench_fft_alloc;
        mem.free  = bench_free;
        mem.log   = nullptr;
        cur = &crosspad::createFft(mem);
    }
    crosspad::IFft      &esp = *cur;
    crosspad::PortableFft port;

    auto bench = [&](crosspad::IFft &f, uint32_t n, bool inverse) -> double {
        int64_t total = 0;
        for (int i = 0; i < iters; ++i) {
            memcpy(work, ref, (size_t)n * 2 * sizeof(float));
            const int64_t t0 = esp_timer_get_time();
            if (inverse) f.inverse(work, n); else f.forward(work, n);
            total += esp_timer_get_time() - t0;
            /* Outside the timed window, so it costs the measurement nothing.
             * This task sits one priority above idle on core 0: an unbroken run
             * starves the idle task the WDT feeds, and PITCHED_BENCH 500 is far
             * past 5 s of back-to-back transforms. The tick per iteration is
             * why a large iters needs a matching host timeout. */
            vTaskDelay(1);
        }
        return (double)total / iters;
    };

    bench_row("fft1024_fwd_us", bench(esp, 1024, false));
    bench_row("fft1024_inv_us", bench(esp, 1024, true));
    bench_row("fft2048_fwd_us", bench(esp, 2048, false));
    bench_row("fft4096_fwd_us", bench(esp, 4096, false));
    bench_row("fft4096_inv_us", bench(esp, 4096, true));
    bench_row("portable_fft4096_fwd_us", bench(port, 4096, false));

    memcpy(work, ref, floats * sizeof(float));
    memcpy(cmp,  ref, floats * sizeof(float));
    double maxdiff = 0.0;
    if (esp.forward(work, kMaxN) && port.forward(cmp, kMaxN)) {
        for (size_t i = 0; i < floats; ++i) {
            const double d = fabs((double)work[i] - (double)cmp[i]);
            if (d > maxdiff) maxdiff = d;
        }
    } else {
        maxdiff = -1.0;
    }
    char line[64];
    snprintf(line, sizeof(line), "BENCH: fft_maxdiff=%.3e\r\n", maxdiff);
    s_bench_reply(line);

    bench_free(ref); bench_free(work); bench_free(cmp);

    /* One Hermite voice, one block — the real per-voice cost to compare the
     * FFT numbers against. */
    const uint32_t rate = bsp_i2s_get_sample_rate() ? bsp_i2s_get_sample_rate() : 44100;
    auto *bank = new (std::nothrow) crosspad::SampleBank(bench_alloc, bench_free);
    auto *inst = new (std::nothrow) crosspad::PitchedInstrument();
    float *out = (float *)bench_alloc(kBenchFrames * 2 * sizeof(float));
    if (!bank || !inst || !out) {
        delete bank; delete inst; bench_free(out);
        s_bench_reply("BENCH: ERR no PSRAM for voice\r\n");
        return;
    }
    int16_t *pcm = bank->allocPcm(rate);
    if (!pcm) {
        delete bank; delete inst; bench_free(out);
        s_bench_reply("BENCH: ERR no PSRAM for zone\r\n");
        return;
    }
    const double w = 2.0 * M_PI * kBenchZoneHz / (double)rate;
    for (uint32_t i = 0; i < rate; ++i) {
        pcm[i] = (int16_t)(kBenchZoneAmp * sin(w * (double)i));
    }
    crosspad::Zone z;
    z.pcm = pcm; z.length = rate; z.rootMidi = kBenchZoneRoot;
    bank->addZone(z);

    crosspad::InstrumentParams params;
    params.maxVoices = crosspad::PitchedInstrument::kMaxVoices;
    params.attackMs  = 2.0f;
    params.releaseMs = 1.0f;
    inst->setParams(params);
    inst->onPrepare(kBenchFrames, rate);
    inst->setBank(bank);
    for (uint8_t p = 0; p < crosspad::PitchedInstrument::kPads; ++p) {
        inst->setPadMix(p, 100, 0);
    }

    auto benchVoices = [&](int voices) -> double {
        int64_t total = 0;
        for (int i = 0; i < iters; ++i) {
            if ((i % kBenchRearmBlocks) == 0) {
                inst->allNotesOff();
                for (int v = 0; v < voices; ++v) {
                    inst->noteOn((uint8_t)(kBenchFirstNote + v), 100,
                                 (uint8_t)(v % crosspad::PitchedInstrument::kPads));
                }
            }
            memset(out, 0, kBenchFrames * 2 * sizeof(float));
            const int64_t t0 = esp_timer_get_time();
            inst->mix(out, kBenchFrames);
            total += esp_timer_get_time() - t0;
            vTaskDelay(1);   /* idle-task watchdog, as above */
        }
        inst->allNotesOff();
        return (double)total / iters;
    };

    bench_row("voice64_us", benchVoices(1));
    bench_row("voice64x16_us", benchVoices(crosspad::PitchedInstrument::kPads));

    inst->setBank(nullptr);
    delete inst;
    delete bank;
    bench_free(out);
    s_bench_reply("OK\r\n");
}

static volatile bool s_bench_busy = false;
static int s_bench_iters = kBenchDefaultIters;

static void pitched_bench_task(void *)
{
    handle_pitched_bench(s_bench_iters);
    s_bench_busy = false;
    /* Created WithCaps, so it must be deleted WithCaps or the stack leaks. */
    vTaskDeleteWithCaps(nullptr);
}

/* One function per verb, never inlined: they run on the 5 kB main task under
 * hil_control_handle_cdc()'s frame, and one merged frame would hold every
 * verb's buffers at once. */

__attribute__((noinline)) static bool verb_smpl_pace(const char *cmd, void (*cdc_reply)(const char *text))
{
    int a = -1;
    if (strncmp(cmd, "SMPL_PACE", 9) == 0) {
        /* SMPL_PACE [ms]: how long the kit loader and the other bulk readers
         * wait for a native streaming pass to end; 0 = they do not give way.
         * Until reboot; the A/B for it. */
        if (sscanf(cmd + 9, " %d", &a) == 1 && a >= 0 && a <= 1000) g_port_pace_ms.store((uint32_t)a);
        char out[32];
        snprintf(out, sizeof(out), "SMPLPACE: ms=%u\r\n", (unsigned)g_port_pace_ms.load());
        cdc_reply(out);
        return true;
    }
    return false;
}

__attribute__((noinline)) static bool verb_smpl_stall(const char *cmd, void (*cdc_reply)(const char *text))
{
    if (strncmp(cmd, "SMPL_STALL", 10) == 0) {
        /* SMPL_STALL [ON|OFF]: the slowest native note-on and STM pad path,
         * and who had the CPU meanwhile. */
        EXT_RAM_BSS_ATTR static char out[320];
        const char *arg = cmd + 10;
        while (*arg == ' ') arg++;
        native_sampler_stall_report(out, sizeof(out),
                                    strncmp(arg, "ON", 2) == 0 ? 1 : strncmp(arg, "OFF", 3) == 0 ? 0 : -1);
        cdc_reply(out);
        return true;
    }
    return false;
}

__attribute__((noinline)) static bool verb_smpl_last(const char *cmd, void (*cdc_reply)(const char *text))
{
    if (strncmp(cmd, "SMPL_LAST", 9) == 0) {
        handle_smpl_last(cdc_reply);
        return true;
    }
    return false;
}

#if !CONFIG_CROSSPAD_SAMPLER_MARCEL
__attribute__((noinline)) static bool verb_smpl_pool(const char *cmd, void (*cdc_reply)(const char *text))
{
    if (strncmp(cmd, "SMPL_POOL", 9) == 0) {
        /* No prebuilt streamer in this image; the native engine's pool is in
         * SMPL_ENGINE (pool_blocks=, norings=). */
        cdc_reply("ERR only_native\r\n");
        return true;
    }
    return false;
}
#endif

__attribute__((noinline)) static bool verb_arena(const char *cmd, void (*cdc_reply)(const char *text))
{
    if (strncmp(cmd, "ARENA", 5) == 0) {
        /* The two sample engines share one PSRAM block, so MEM's PSRAM figures
         * no longer say who holds what — everything inside the arena looks
         * allocated to the general heap whichever engine is up. This is the
         * only view of it. */
        /* native: the engine holds a kit, or (without the prebuilt streamer)
         * the arena is simply its own and empty until the next take. */
#if CONFIG_CROSSPAD_SAMPLER_MARCEL
        const char *owner = marcel_engine_running() ? "marcel"
                          : crosspad::pitchedKitActive() ? "pitched"
                          : native_sampler_active() ? "native" : "none";
#else
        const char *owner = crosspad::pitchedKitActive() ? "pitched" : "native";
#endif
        char reply[80];
        snprintf(reply, sizeof(reply), "ARENA: cap_kb=%u used_kb=%u owner=%s\r\n",
                 (unsigned)(engine_arena_capacity() / 1024),
                 (unsigned)(engine_arena_used() / 1024), owner);
        cdc_reply(reply);
        return true;
    }
    return false;
}

/* The instrument host (instrument_host.h), driven without Pitch Play's
 * screen: INST_LOAD <logical wav> builds a one-zone instrument, as picking
 * a sample from its list does; INST_STATUS says where the host is and how
 * long its last request took; INST_RELEASE hands the engine back. */
__attribute__((noinline)) static bool verb_inst_load(const char *cmd, void (*cdc_reply)(const char *text))
{
    if (strncmp(cmd, "INST_LOAD ", 10) == 0) {
        auto* h = crosspad::getPlatformServices().instrumentHost;
        /* On the heap: a KitInfo is over a kilobyte, and this frame is under every verb. */
        std::unique_ptr<crosspad::KitInfo> spec(new (std::nothrow) crosspad::KitInfo());
        if (!spec) { cdc_reply("INST: ERR no_mem\r\n"); return true; }
        spec->name = "hil";
        spec->engine = crosspad::KitEngine::Pitched;
        crosspad::InstrumentZoneSpec z;
        z.sample = cmd + 10;
        spec->instrument.zones.push_back(z);
        cdc_reply(h && h->requestLoad(*spec) ? "INST: OK\r\n" : "INST: ERR no_host\r\n");
        return true;
    }
    return false;
}

__attribute__((noinline)) static bool verb_inst_release(const char *cmd, void (*cdc_reply)(const char *text))
{
    if (strncmp(cmd, "INST_RELEASE", 12) == 0) {
        auto* h = crosspad::getPlatformServices().instrumentHost;
        if (h) h->release();
        cdc_reply(h ? "INST: OK\r\n" : "INST: ERR no_host\r\n");
        return true;
    }
    return false;
}

__attribute__((noinline)) static bool verb_inst_status(const char *cmd, void (*cdc_reply)(const char *text))
{
    if (strncmp(cmd, "INST_STATUS", 11) == 0) {
        auto* h = crosspad::getPlatformServices().instrumentHost;
        if (!h) { cdc_reply("INST: ERR no_host\r\n"); return true; }
        static const char* kStates[] = {"idle", "busy", "ready", "failed"};
        std::string msg = h->message();
        for (auto& c : msg) if (c == ' ') c = '_';
        EXT_RAM_BSS_ATTR static char reply[192];
        snprintf(reply, sizeof(reply), "INST: state=%s owned=%d beside=%d last_ms=%u msg=%s\r\n",
                 kStates[(int)h->state()], instrument_host_owns_engine() ? 1 : 0,
                 instrument_host_beside() ? 1 : 0,
                 (unsigned)instrument_host_last_ms(), msg.empty() ? "-" : msg.c_str());
        cdc_reply(reply);
        return true;
    }
    return false;
}

__attribute__((noinline)) static bool verb_pitched_status(const char *cmd, void (*cdc_reply)(const char *text))
{
    if (strncmp(cmd, "PITCHED_STATUS", 14) == 0) {
        /* rt_max_us resets on read, like SMPL_PEAK's — a scenario samples it
         * per phase and wants the worst block of that phase, not of the boot.
         * Static, as the reply: the CDC loop's stack is not the place for the
         * status and its roots. */
        EXT_RAM_BSS_ATTR static crosspad::PitchedKitStatus st;
        crosspad::pitchedKitGetStatus(st);
        /* voices= is what is in force now -- the editor re-applies it -- cap=
         * the board's ceiling, shed= the steals an overloaded render forced
         * below it. The error text is already free of spaces (PitchedKitPort
         * sanitises it), so it stays one field. */
        const HilPitchedBoard board{
            crosspad::pitchedSampleRtMaxUs().exchange(0), st.lastError,
            audio_rt_busy_max(AUDIO_RT_BUSY_PITCHED, nullptr), audio_rt_overruns(), st.kitMaxVoices};
        EXT_RAM_BSS_ATTR static char reply[kHilPitchedLineChars];
        hil_text_pitched_status(reply, sizeof(reply), st, board);
        cdc_reply(reply);
        return true;
    }
    return false;
}

__attribute__((noinline)) static bool verb_pitched_cap(const char *cmd, void (*cdc_reply)(const char *text))
{
    int a = -1;
    if (sscanf(cmd, "PITCHED_CAP %d", &a) == 1 && a >= 1 && a <= 28) {
        /* Bench: the pitched voice cap (PitchedSampleNode::kVoiceCap), from
         * the next setParams on -- a load, or an edit in the kit editor.
         * Until the next restart. */
        if (auto *inst = crosspad::getPlatformServices().pitchedInstrument) inst->setVoiceCap((uint8_t)a);
        cdc_reply("OK\r\n");
        return true;
    }
    return false;
}

__attribute__((noinline)) static bool verb_pitched_bench(const char *cmd, void (*cdc_reply)(const char *text))
{
    if (strncmp(cmd, "PITCHED_BENCH", 13) == 0) {
        int iters = kBenchDefaultIters;
        sscanf(cmd, "PITCHED_BENCH %d", &iters);
        if (iters < kBenchMinIters) iters = kBenchMinIters;
        if (iters > kBenchMaxIters) iters = kBenchMaxIters;
        if (s_bench_busy) { cdc_reply("BENCH: ERR busy\r\n"); return true; }
        s_bench_iters = iters;
        s_bench_reply = cdc_reply;
        s_bench_busy = true;
        /* Stack from PSRAM: 8 kB of internal RAM is more than the largest
         * free internal block once a kit is loaded, and this task never runs
         * with the flash cache disabled. */
        if (xTaskCreatePinnedToCoreWithCaps(pitched_bench_task, "pitched_bench", 8192,
                                            nullptr, 1, nullptr, 0,
                                            MALLOC_CAP_SPIRAM) != pdPASS) {
            s_bench_busy = false;
            cdc_reply("BENCH: ERR no task\r\n");
        }
        return true;
    }
    return false;
}

__attribute__((noinline)) static bool verb_smpl_poly(const char *cmd, void (*cdc_reply)(const char *text))
{
#if CONFIG_CROSSPAD_SAMPLER_MARCEL
    int a = -1;
    if (sscanf(cmd, "SMPL_POLY %d", &a) == 1 && a >= 0 && a <= 17 && marcel_engine_running()) {
        /* The prebuilt streamer holds the kit: its voice cap
         * (SampleStreamPlayer_SetMaxPolyphony()). Bench knob: it holds over
         * the port's cap of 16, across kit loads, until SMPL_POLY 0. Above
         * the native engine's SMPL_POLY, which would match first. */
        sample_player_port_set_poly_cap((uint8_t)a);
        cdc_reply("OK\r\n");
        return true;
    }
#endif
    if (strncmp(cmd, "SMPL_POLY", 9) == 0) {
        /* The voice cap, so a polyphony sweep can see past the default 16 --
         * the engine's own ceiling is higher. `SMPL_POLY` alone reports it. */
        /* `SMPL_POLY <total> [streaming]` -- the second is the ceiling on
         * voices being fed off the card, which is the one that limits long
         * samples and has to be movable to find out why. */
        int tot = 0, strm = 0;
        char reply[80];
        const int n = sscanf(cmd + 9, "%d %d", &tot, &strm);
        if (n >= 1) {
            /* `SMPL_POLY 0`: both back to the engine's defaults (16/10), the
             * way 0 meant "back to the kit's budget" on the prebuilt one. A
             * take resets them too: a raise is for the kit it was made on. */
            /* The streaming budget first: it takes the loader's lock, and a
             * take holding it answers busy before anything has changed. */
            const uint8_t gotS = (n >= 2)   ? native_sampler_set_max_streaming((uint8_t)strm)
                                 : tot == 0 ? native_sampler_set_max_streaming(0)
                                            : native_sampler_max_streaming();
            if (gotS == NATIVE_SAMPLER_BUSY) { cdc_reply("ERR busy\r\n"); return true; }
            const uint8_t gotT = native_sampler_set_max_voices((uint8_t)tot);
            snprintf(reply, sizeof(reply), "SMPLPOLY: max_voices=%u max_streaming=%u\r\n",
                     (unsigned)gotT, (unsigned)gotS);
        } else {
            snprintf(reply, sizeof(reply), "SMPLPOLY: max_voices=%u max_streaming=%u\r\n",
                     (unsigned)native_sampler_max_voices(),
                     (unsigned)native_sampler_max_streaming());
        }
        cdc_reply(reply);
        return true;
    }
    return false;
}

__attribute__((noinline)) static bool verb_smpl_peak(const char *cmd, void (*cdc_reply)(const char *text))
{
    if (strncmp(cmd, "SMPL_PEAK", 9) == 0) {
        /* Peak rendered since the last read (int16 scale) plus free WAV
         * slots: a silent engine vs a bus that carried nothing out. The louder
         * of the two sample engines, so a pitched kit — where the prebuilt
         * engine is stopped and its node renders nothing — is not reported as silence.
         * Both are read-and-cleared, whichever wins. */
        int32_t nativePeak = 0;
        uint32_t nativeRtMaxUs = 0, nativeUnderruns = 0;
        native_sampler_peak_take(&nativePeak, &nativeRtMaxUs, &nativeUnderruns);
#if CONFIG_CROSSPAD_SAMPLER_MARCEL
        const int32_t marcelPeak = crosspad::marcelSamplePeak().exchange(0);
        const uint32_t marcelRtMaxUs = crosspad::marcelSampleRtMaxUs().exchange(0);
#else
        const int32_t marcelPeak = 0;
        const uint32_t marcelRtMaxUs = 0;
#endif
        const int32_t pitchedPeak = crosspad::pitchedSamplePeak().exchange(0);
        int32_t peak = marcelPeak > pitchedPeak ? marcelPeak : pitchedPeak;
        if (nativePeak > peak) peak = nativePeak;
        /* free=/poly=/rt_max_us= of the engine that holds the kit: the native
         * one when it does (poly= its voice cap), else the prebuilt streamer. */
#if CONFIG_CROSSPAD_SAMPLER_MARCEL
        const bool nat = native_sampler_active();
        const unsigned poly = nat ? native_sampler_max_voices() : marcel_engine_poly();
#else
        const bool nat = true;
        const unsigned poly = native_sampler_max_voices();
#endif
        const unsigned rtMax = nat ? nativeRtMaxUs : marcelRtMaxUs;
        const unsigned underruns = nat ? nativeUnderruns : g_engine_underrun.load();
        /* The library's GetLoad and GetMaxc accessors are not reported: they
         * read nothing useful here (`nan`), and on an engine
         * marcel_engine_stop() has stopped -- a board with no kit loaded or
         * on a pitched kit -- they read a null pointer.
         *
         * What is on this line is measured by the port: peak,
         * free slots, the voice cap, rt_max_us (MarcelSampleNode times
         * SampleStreamPly_Process alone), rxskip, noblock and underrun. */
        /* rt_busy_max_us: the whole render pass, I2S waits excluded (read and
         * cleared); overruns: passes longer than a block, since boot (main). */
        char reply[256];
        /* `unpaced` is the one that matters when a board "glitches": a render
         * pass whose block no output took means nothing was slowing the RT
         * loop down, and it then runs as fast as the core allows. Anything
         * but 0 is a fault, and it is read here because this verb is one of
         * the few the USB-audio profile can answer at all. */
        snprintf(reply, sizeof(reply), "SMPLPEAK: %d free=%d poly=%u rt_max_us=%u rxskip=%u noblock=%u underrun=%u unpaced=%u"
                 " rt_busy_max_us=%u overruns=%u\r\n",
                 (int)peak, hil_free_slots(), poly, rtMax,
                 (unsigned)audio_rx_skips(),
                 (unsigned)g_engine_noblock.load(), underruns,
                 (unsigned)audio_rt_unpaced_passes(),
                 (unsigned)audio_rt_busy_max(AUDIO_RT_BUSY_SMPL_PEAK, nullptr), (unsigned)audio_rt_overruns());
        cdc_reply(reply);
        return true;
    }
    return false;
}

__attribute__((noinline)) static bool verb_smpl_pitch(const char *cmd, void (*cdc_reply)(const char *text))
{
    int a = -1, b = -1;
    if (sscanf(cmd, "SMPL_PITCH %d %d", &a, &b) == 2 &&
        a >= 0 && a < 16 && b >= -24 && b <= 24) {
        /* A pad's step, from the bench, through the same door the pad editor
         * uses: write the kit model and ask for that one pad back.
         *
         * It exists because a realtime step cannot be heard over a serial
         * cable and no kit on a card sets `pitch` at all -- so without it the
         * one feature this engine was built for has no way of being shown to
         * work on real hardware. On the prebuilt engine it does what it always
         * did: renders a transposed copy and reloads, which is the comparison. */
        crosspad::KitInfo* kit = crosspad::getKitManager()
                                     ? crosspad::getKitManager()->getCurrentKit() : nullptr;
        if (!kit || !kit->parsed) { cdc_reply("ERR no_kit\r\n"); return true; }
        kit->pads[a].pitch = b;
        kit->pads[a].dirty = true;
        /* The editor's own path: one number where the engine can take it, a
         * pad rebuild only where it cannot. Measuring anything else would
         * measure a route the instrument does not use. */
        const bool stepped = native_sampler_set_pad_pitch((uint8_t)a, b);
        char reply[64];
        snprintf(reply, sizeof(reply), "SMPLPITCH: pad=%d semi=%d engine=%s\r\n",
                 a, b, native_sampler_active() ? "native"
#if CONFIG_CROSSPAD_SAMPLER_MARCEL
                       : "marcel");
#else
                       : "none");
#endif
        cdc_reply(reply);   /* reply first, then the hand-off */
        if (!stepped) {
            /* The rebuild is the kit loader's (the pad is marked modified
             * above), never this task's: a pad reload reads the card, may
             * render a copy, and on a pitched kit builds the whole bank.
             * KIT_STATUS / SMPL_ENGINE say when it is done. */
            lv_async_call_locked([](void*) { crosspad_sampler::kit_load_task_start(true, -1); }, nullptr);
        }
        return true;
    }
    return false;
}

__attribute__((noinline)) static bool verb_smpl_loops(const char *cmd, void (*cdc_reply)(const char *text))
{
    if (strcmp(cmd, "SMPL_LOOPS") == 0) {
        static char reply[96];
        native_sampler_loops(reply, sizeof(reply));
        cdc_reply(reply);
        return true;
    }
    return false;
}

__attribute__((noinline)) static bool verb_smpl_engine(const char *cmd, void (*cdc_reply)(const char *text))
{
    if (strncmp(cmd, "SMPL_ENGINE", 11) == 0) {
        /* Which of the two sample engines holds the kit. They share the PSRAM
         * arena, so this is a handover, not a fan-out -- and it is a runtime
         * choice so the same kit can be heard through both on one board.
         *
         * Reloads the kit on the way in: the native engine reads every
         * sample's header and its resident head off the card, which is the
         * same work a kit load does and takes about as long. */
        const char *arg = cmd + 11;
        while (*arg == ' ') ++arg;
        if (*arg == '\0' || *arg == '\r' || *arg == '\n') {
            /* Static, and room to spare: ~440 B on a busy kit, ~500 at the
             * counters' widest, and a truncated line loses its CRLF, which the
             * host reads as no reply at all. The main task's 4 kB stack is no
             * place for it. */
            EXT_RAM_BSS_ATTR static char reply[640];
            native_sampler_status(reply, sizeof(reply));
            cdc_reply(reply);
            return true;
        }
        if (strncmp(arg, "native", 6) == 0) {
            native_sampler_set_preferred(true);
            /* Answers at once; the take runs on its own task because it reads
             * the whole kit off the card. SMPL_ENGINE with no argument says
             * where it got to. */
            if (!native_sampler_take_kit()) { cdc_reply("ERR no_kit\r\n"); return true; }
            cdc_reply("OK loading\r\n");
            return true;
        }
        if (strncmp(arg, "marcel", 6) == 0) {
#if CONFIG_CROSSPAD_SAMPLER_MARCEL
            /* And stop preferring it, or the next kit load takes it straight
             * back and the choice looks like it did not stick. */
            native_sampler_set_preferred(false);
            native_sampler_release();
            if (!marcel_engine_running()) marcel_engine_start();
            cdc_reply("OK marcel\r\n");
#else
            /* Not built (Kconfig CROSSPAD_SAMPLER_MARCEL): the native engine
             * is the only one; SMPL_ENGINE's engines= says so too. */
            cdc_reply("ERR only_native\r\n");
#endif
            return true;
        }
#if CONFIG_CROSSPAD_SAMPLER_MARCEL
        cdc_reply("ERR usage SMPL_ENGINE [native|marcel]\r\n");
#else
        cdc_reply("ERR usage SMPL_ENGINE [native]\r\n");
#endif
        return true;
    }
    return false;
}

#if !CONFIG_CROSSPAD_SAMPLER_MARCEL
__attribute__((noinline)) static bool verb_smpl_bkg(const char *cmd, void (*cdc_reply)(const char *text))
{
    int a = -1;
    if (sscanf(cmd, "SMPL_BKG %d", &a) == 1 && (a == 0 || a == 1)) {
        /* No prebuilt streamer in this image. */
        cdc_reply("ERR only_native\r\n");
        return true;
    }
    return false;
}
#endif

__attribute__((noinline)) static bool verb_smpl_preview(const char *cmd, void (*cdc_reply)(const char *text))
{
    if (strncmp(cmd, "SMPL_PREVIEW ", 13) == 0) {
        /* The preview voice directly: a silent preview vs a UI path that
         * never fires. */
        char clean[128];
        strncpy(clean, cmd + 13, sizeof(clean) - 1);
        clean[sizeof(clean) - 1] = '\0';
        for (char *q = clean; *q; ++q) {
            if (*q == '\r' || *q == '\n') { *q = '\0'; break; }
        }
        char *path = clean[0] == '/' ? clean + 1 : clean;
        /* The native engine's audition voice (the file browser's path), on
         * the Preview channel; SMPL_PREVIEW_STOP ends it. Started on the LVGL
         * thread, the browser's: the engine's request is a sequence-locked
         * record with one writer, and this verb was a second one. */
        if (native_sampler_active()) {
            char* fs = static_cast<char*>(malloc(160));
            if (!fs) { cdc_reply("ERR no_mem\r\n"); return true; }
            snprintf(fs, 160, "/sdcard/%s", path);
            cdc_reply("OK\r\n");   /* reply first */
            lv_async_call_locked([](void* p) {
                char* f = static_cast<char*>(p);
                if (!native_sampler_preview(f, 0, 0, 100, 0)) ESP_LOGW(TAG, "SMPL_PREVIEW %s refused", f);
                free(f);
            }, fs);
            return true;
        }
#if CONFIG_CROSSPAD_SAMPLER_MARCEL
        if (!marcel_engine_running()) { cdc_reply("ERR stopped\r\n"); return true; }
        SampleStreamPlayer_Preview(path);
        cdc_reply("OK\r\n");
#else
        /* The native engine holds no kit (a pitched bank has the arena). */
        cdc_reply("ERR no_kit\r\n");
#endif
        return true;
    }
    if (strncmp(cmd, "SMPL_PREVIEW_STOP", 17) == 0) {
        /* Through the same owner as the start, so a start and a stop sent in
         * that order happen in that order. */
        cdc_reply("OK\r\n");   /* reply first */
        lv_async_call_locked([](void*) { native_sampler_preview_stop(); }, nullptr);
        return true;
    }
    return false;
}

/* In the order hil_control_handle_cdc() tried them. */
bool sampler_verbs_handle(const char *cmd, void (*reply)(const char *text))
{
    return verb_smpl_pace(cmd, reply)
        || verb_smpl_stall(cmd, reply)
        || verb_smpl_last(cmd, reply)
#if !CONFIG_CROSSPAD_SAMPLER_MARCEL
        || verb_smpl_pool(cmd, reply)
#endif
        || verb_arena(cmd, reply)
        || verb_inst_load(cmd, reply)
        || verb_inst_release(cmd, reply)
        || verb_inst_status(cmd, reply)
        || verb_pitched_status(cmd, reply)
        || verb_pitched_cap(cmd, reply)
        || verb_pitched_bench(cmd, reply)
        || verb_smpl_poly(cmd, reply)
        || verb_smpl_peak(cmd, reply)
        || verb_smpl_pitch(cmd, reply)
        || verb_smpl_loops(cmd, reply)
        || verb_smpl_engine(cmd, reply)
#if !CONFIG_CROSSPAD_SAMPLER_MARCEL
        || verb_smpl_bkg(cmd, reply)
#endif
        || verb_smpl_preview(cmd, reply);
}
