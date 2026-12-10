// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

/**
 * @file sample_player_port.h
 * @brief What main/sample_player_port.cpp counts, for the verbs that print it
 *        (kit_verbs.cpp, sampler_verbs.cpp, PAD_STATS in hil_control.cpp).
 *
 * Plain words where one writer and a diagnostic reader are enough, atomics
 * where the render writes.
 */

#include <atomic>
#include <cstdint>

#include "sdkconfig.h"

/* The last eight note-ons the engine played (SMPL_LAST), a ring indexed by
 * g_engine_last_count. */
struct EngineNoteEvent { uint8_t note; uint8_t wavIdx; uint32_t ms; };
extern EngineNoteEvent g_engine_last[8];
extern std::atomic<uint32_t> g_engine_last_count;

/* Pad to engine latency: from the request to the voice's first block. */
extern std::atomic<uint32_t> g_note_lat_last_us, g_note_lat_max_us, g_note_lat_count;
extern std::atomic<uint32_t> g_note_lat_sum_us;

/* File calls by who made them: the streamer's task, or anyone else (and the
 * name of the last such task). */
struct PortCallers { uint32_t audio_bg; uint32_t other; char lastOther[16]; };
extern PortCallers g_port_opens, g_port_seeks, g_port_closes, g_port_reads;
extern uint32_t g_port_defer, g_port_defer_lost, g_port_evict;

/* Since boot: reads made around stdio, and the ones that fell back to it. */
extern uint32_t g_port_staged, g_port_stage_fallback;
extern uint32_t g_port_stream_staged, g_port_stream_fb;
extern uint32_t g_port_stream_read_max_us;   /* longest refill read; SMPL_LAST clears it */
extern uint32_t g_port_pf_hits, g_port_pf_misses;
extern std::atomic<uint32_t> g_port_stream_bytes;   /* bytes the streamer read off the card */

/* The prebuilt engine's "no free block" and "buffer underrun" reports. */
extern std::atomic<uint32_t> g_engine_noblock, g_engine_underrun;

/* How long a bulk reader waits for a native streaming pass to end (SMPL_PACE). */
extern std::atomic<uint32_t> g_port_pace_ms;

#if CONFIG_CROSSPAD_SAMPLER_MARCEL
/* The prebuilt streamer's voice cap (1..17), held across kit loads; 0 goes
 * back to the port's cap of 16 (SMPL_POLY). */
void sample_player_port_set_poly_cap(uint8_t cap);
#endif
