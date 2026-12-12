#pragma once
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif
/* The sequencer and audio-song verbs (SEQ_DUMP, SEQ, SONG, ASONG_SEQ,
 * ASONG_TRK, ASONG_DBG, ASONG, CLIP). True when `cmd` was one, answered
 * through `reply`. Runs on the CDC drain loop or the companion's main task. */
bool song_verbs_handle(const char *cmd, void (*reply)(const char *text));
#ifdef __cplusplus
}
#endif
