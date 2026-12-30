#pragma once
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif
/* The output and mixer verbs (OUTVOL, SPEAKERS, MIX_EQ, MIX_LVL, MIX_PRESET,
 * INPUT_MON, MIX_ROUTE, MIX_SOLO, MIX_SC, MIX_MUTE, MIX_VOL, MIX_OUT_MUTE,
 * MIX_OUT_VOL). True when `cmd` was one, answered through `reply`; MIX_PRESET
 * answers later, from a task of its own. Runs on the CDC drain loop or the
 * companion's main task. */
bool mixer_verbs_handle(const char *cmd, void (*reply)(const char *text));
#ifdef __cplusplus
}
#endif
