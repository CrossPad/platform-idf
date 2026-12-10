#pragma once
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif
/* The sample-engine verbs (SMPL_PACE, SMPL_STALL, SMPL_LAST, SMPL_POOL, ARENA,
 * INST_LOAD, INST_RELEASE, INST_STATUS, PITCHED_STATUS, PITCHED_CAP,
 * PITCHED_BENCH, SMPL_POLY, SMPL_PEAK, SMPL_PITCH, SMPL_LOOPS, SMPL_ENGINE,
 * SMPL_BKG, SMPL_PREVIEW, SMPL_PREVIEW_STOP). True when `cmd` was one,
 * answered through `reply`; PITCHED_BENCH answers later, from a task of its
 * own. Runs on the CDC drain loop or the companion's main task. */
bool sampler_verbs_handle(const char *cmd, void (*reply)(const char *text));

/* Free sample slots of whichever engine holds the kit (-1: none does):
 * SMPL_PEAK's free=, and PAD_STATS's. */
int hil_free_slots(void);
#ifdef __cplusplus
}
#endif
