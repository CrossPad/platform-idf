#pragma once
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif
/* The kit and pad-model verbs (KIT_LIST, KIT_STATUS, KIT_SWAP_LOG,
 * WAVE_STATUS, KIT_LOAD, KIT_PC, KIT_DELETE, PAD_INFO, PAD_MIX,
 * KIT_SAVE_STATUS, KIT_SAVE). True when `cmd` was one, answered through
 * `reply`. Runs on the CDC drain loop or the companion's main task. */
bool kit_verbs_handle(const char *cmd, void (*reply)(const char *text));
#ifdef __cplusplus
}
#endif
