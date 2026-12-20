/**
 * @file song_verbs.cpp
 * @brief The sequencer and audio-song verbs: SEQ_DUMP, SEQ, SONG, ASONG_SEQ,
 *        ASONG_TRK, ASONG_DBG, ASONG, CLIP, ASEQS (docs/subsystems/audio-song.md).
 *
 * Run on the CDC drain loop and, for the forms on the companion's allow-list,
 * on the companion's main task: every verb only asks -- the card work runs on
 * the song engine's worker.
 */
#include "song_verbs.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>

#include "esp_attr.h"

#include "CrosspadPlatform.hpp"
#include "SequenceStorePort.hpp"
#include "SongEnginePort.hpp"
#include "crosspad/instrument/InstrumentPlayState.hpp"
#include "crosspad/platform/PlatformServices.hpp"
#include "crosspad/sequencer/PatternSequencer.hpp"
#include "crosspad/song/ISongEngine.hpp"

/* One function per verb, never inlined: they run on the 5 kB main task under
 * hil_control_handle_cdc()'s frame, and one merged frame would hold every
 * verb's buffers at once. */

/* SEQ_DUMP -- every recorded event, so a scenario can check the grid a take
 * landed on without listening to it. len= is how long the pad was held, in
 * samples, 0 for a tap. Its own verb rather than a SEQ
 * subcommand: the reply is multi-line and a reader cannot tell the two
 * shapes apart from one prefix. */
__attribute__((noinline)) static bool verb_seq_dump(const char *cmd, void (*cdc_reply)(const char *text))
{
    if (strncmp(cmd, "SEQ_DUMP", 8) == 0) {
        auto& sq = getSequencer();
        for (uint8_t s = 0; s < crosspad::PatternSequencer::kNumSequences; ++s) {
            for (uint16_t i = 0; i < sq.eventCount(s); ++i) {
                uint32_t pos = 0; uint8_t pad = 0, vel = 0;
                if (!sq.eventAt(s, i, pos, pad, vel)) break;
                char row[112];
                /* len: samples the note is held, 0 for a hit. */
                snprintf(row, sizeof(row), "SEQDUMP: seq=%u i=%u pos=%lu pad=%u vel=%u len=%lu\r\n",
                         (unsigned)s, (unsigned)i, (unsigned long)pos,
                         (unsigned)pad, (unsigned)vel, (unsigned long)sq.eventLength(s, i));
                cdc_reply(row);
            }
        }
        cdc_reply("SEQDUMP: end\r\n");
        return true;
    }
    return false;
}

/* SEQ [REC|OVERDUB|PLAY|STOP|CLEAR|DOUBLE|HALF|ERASE 0|1|COUNTIN 0|1|BARS n|BPM n|QUANT n] -- the loop recorder.
 * Bare SEQ reports, so a scenario can check what was captured without
 * listening to it. */
__attribute__((noinline)) static bool verb_seq(const char *cmd, void (*cdc_reply)(const char *text))
{
    if (strncmp(cmd, "SEQ", 3) == 0 && (cmd[3] == 0 || cmd[3] == ' ')) {
        auto& sq = getSequencer();
        const char* arg = cmd + 3;
        while (*arg == ' ') ++arg;
        int n = 0, n2 = 0;
        if      (strncmp(arg, "REC", 3) == 0)     sq.record();
        else if (strncmp(arg, "OVERDUB", 7) == 0) sq.overdub();
        else if (strncmp(arg, "PLAY", 4) == 0)    sq.playback();
        else if (strncmp(arg, "STOP", 4) == 0)    sq.stop();
        else if (strncmp(arg, "CLEAR", 5) == 0)   sq.reset();
        else if (sscanf(arg, "SCENE %d", &n) == 1 && n >= 0) sq.selectScene((uint8_t)n);
        else if (strncmp(arg, "SAVE", 4) == 0) crosspad::sequence_store_save_soon();
        else if (sscanf(arg, "BARS %d %d", &n, &n2) == 2 && n >= 0 && n2 > 0)
            sq.setSceneBars((uint8_t)n, (uint8_t)n2);
        else if (sscanf(arg, "BARS %d", &n) == 1 && n > 0)  sq.setBars((uint8_t)n);
        else if (sscanf(arg, "BPM %d", &n) == 1 && n > 0)   sq.setClickBpm((float)n);
        else if (strncmp(arg, "ADD", 3) == 0)     sq.addScene();
        else if (strncmp(arg, "DOUBLE", 6) == 0)  sq.doubleScene(sq.activeScene());
        else if (strncmp(arg, "HALF", 4) == 0)    sq.halveScene(sq.activeScene());
        else if (sscanf(arg, "ERASE %d", &n) == 1) sq.setErasing(n != 0);
        else if (sscanf(arg, "COUNTIN %d", &n) == 1) sq.setCountIn(n != 0);
        else if (sscanf(arg, "DEL %d", &n) == 1 && n >= 0) sq.removeScene((uint8_t)n);
        else if (strncmp(arg, "DEL", 3) == 0)     sq.removeScene(sq.activeScene());
        else if (sscanf(arg, "QUANT %d", &n) == 1)
            sq.setQuantization((crosspad::Quantization)n);
        else if (*arg) { cdc_reply("ERR SEQ REC|OVERDUB|PLAY|STOP|CLEAR|SAVE|SCENE n|ADD|DEL [n]|DOUBLE|HALF|ERASE 0|1|COUNTIN 0|1|BARS [s] n|BPM n|QUANT n\r\n"); return true; }

        /* Every scene the engine can hold, not four: a scenario that adds a
         * scene of its own lands past the player's, at any index up to 7. */
        char bars[48] = "", ev[64] = "";
        for (uint8_t s = 0; s < crosspad::PatternSequencer::kNumSequences; ++s) {
            const char* sep = s ? "/" : "";
            snprintf(bars + strlen(bars), sizeof(bars) - strlen(bars), "%s%u", sep, (unsigned)sq.sceneBars(s));
            snprintf(ev + strlen(ev), sizeof(ev) - strlen(ev), "%s%u", sep, (unsigned)sq.eventCount(s));
        }
        EXT_RAM_BSS_ATTR static char reply[320];   // static: the path makes it too big for the 5 kB main task
        snprintf(reply, sizeof(reply),
                 "SEQ: mode=%u state=%u scenes=%u scene=%u>%u bars=%s "
                 "ev=%s bpm=%.1f quant=%u pos=%.3f dirty=%d erase=%d countin=%d file=%s\r\n",
                 (unsigned)sq.mode(), (unsigned)sq.state(), (unsigned)sq.sceneCount(),
                 (unsigned)sq.activeScene(), (unsigned)sq.pendingScene(),
                 bars, ev,
                 sq.getClickBpm(), (unsigned)sq.quantization(),
                 (double)sq.progress(), sq.dirty() ? 1 : 0, sq.erasing() ? 1 : 0, sq.countIn() ? 1 : 0,
                 crosspad::sequence_store_current_file());
        cdc_reply(reply);
        return true;
    }
    return false;
}

/* SONG [ADD s r|SET i s r|DEL i|CLEAR|PLAY [i]|LOOP 0|1] -- the song
 * arrangement. Bare SONG reports the blocks and where playback is. */
__attribute__((noinline)) static bool verb_song(const char *cmd, void (*cdc_reply)(const char *text))
{
    if (strncmp(cmd, "SONG", 4) == 0 && (cmd[4] == 0 || cmd[4] == ' ')) {
        auto& sq = getSequencer();
        const char* arg = cmd + 4;
        while (*arg == ' ') ++arg;
        int a = 0, b = 0, c = 0;
        if      (sscanf(arg, "ADD %d %d", &a, &b) == 2) sq.songInsert(sq.songLength(), (uint8_t)a, (uint8_t)b);
        else if (sscanf(arg, "SET %d %d %d", &a, &b, &c) == 3) sq.songSet((uint8_t)a, (uint8_t)b, (uint8_t)c);
        else if (sscanf(arg, "DEL %d", &a) == 1) sq.songRemove((uint8_t)a);
        else if (strncmp(arg, "CLEAR", 5) == 0) { while (sq.songLength()) sq.songRemove(0); }
        else if (sscanf(arg, "LOOP %d", &a) == 1) sq.setSongLoop(a != 0);
        else if (strncmp(arg, "PLAY", 4) == 0) {
            if (sscanf(arg, "PLAY %d", &a) != 1) a = 0;
            sq.setSongMode(true);
            sq.songLocate((uint8_t)a);
            sq.playback();
        }
        else if (*arg) { cdc_reply("ERR SONG ADD s r|SET i s r|DEL i|CLEAR|PLAY [i]|LOOP 0|1\r\n"); return true; }

        char reply[240];
        constexpr int kTail = 3;
        int n = snprintf(reply, sizeof(reply), "SONG: mode=%d loop=%d len=%u pos=%u pass=%u scene=%u blocks=",
                         sq.songMode() ? 1 : 0, sq.songLoop() ? 1 : 0, (unsigned)sq.songLength(),
                         (unsigned)sq.songPosition(), (unsigned)sq.songPass(), (unsigned)sq.activeScene());
        for (uint8_t i = 0; i < sq.songLength(); ++i) {
            uint8_t sc = 0, r = 0;
            sq.songBlock(i, sc, r);
            n += snprintf(reply + n, sizeof(reply) - kTail - n, "%s%u:%u", i ? "," : "", (unsigned)sc, (unsigned)r);
            n = std::min(n, (int)sizeof(reply) - kTail);
        }
        snprintf(reply + n, sizeof(reply) - n, "\r\n");
        cdc_reply(reply);
        return true;
    }
    return false;
}

/* ASONG_SEQ [track] -- a seq track's blocks (the first seq track's
 * without one), one "ASEQ:" row each (bar, bars, from, notes, own=1 for
 * notes of their own, 0 for the scene's), then the take running, the
 * block the seq view edits, the track's route and the armed track. */
__attribute__((noinline)) static bool verb_asong_seq(const char *cmd, void (*cdc_reply)(const char *text))
{
    if (strncmp(cmd, "ASONG_SEQ", 9) == 0 && (cmd[9] == 0 || cmd[9] == ' ')) {
        auto* se = crosspad::getPlatformServices().songEngine;
        if (!se) { cdc_reply("ASEQ: no engine\r\n"); return true; }
        static char row[112];
        int track = -1, route = -1, armed = -1;
        int asked = -1;
        if (sscanf(cmd + 9, " %d", &asked) != 1) asked = -1;
        {
            std::lock_guard<std::recursive_mutex> l(se->songMutex());
            const crosspad::AudioSong& song = se->song();
            for (int t = 0; t < crosspad::AudioSong::kTracks && track < 0; ++t)
                if (song.seqRoute(t) >= 0 && (asked < 0 || t == asked)) track = t;
            route = song.seqRoute(track);
            armed = song.armedSeqTrack();
            if (track >= 0) {
                for (const auto& c : song.tracks[track].clips) {
                    snprintf(row, sizeof(row), "ASEQ: bar=%u bars=%u from=%u notes=%u own=%d\r\n",
                             (unsigned)c.bar, (unsigned)c.bars, (unsigned)c.from,
                             (unsigned)(c.notes ? c.notes->notes.size() : 0), c.notes ? 1 : 0);
                    cdc_reply(row);
                }
            }
        }
        snprintf(row, sizeof(row), "ASEQ: track=%d take=%d punchable=%d edit=%d route=%d armed=%d\r\n", track,
                 (int)se->seqTake(), se->seqPunchable() ? 1 : 0, (int)se->seqEditBar(), route, armed);
        cdc_reply(row);
        return true;
    }
    return false;
}

/* ASONG_TRK -- every track in use, one "ATRK:" row each: its kind (a
 * audio, s seq), the route its notes take and the one they take now
 * (AudioSong::liveRoute(): -1 for a kit track the kits' engine does not
 * hold), its freeze (FreezeState: 0 none, 1 frozen, 2 stale, 3 freezing),
 * its blocks and its meter now (lvl=, the louder side, what the lane's
 * meter shows; a seq engine's peak is taken by the ask); then the armed
 * track and the live kit track (liveKit). */
__attribute__((noinline)) static bool verb_asong_trk(const char *cmd, void (*cdc_reply)(const char *text))
{
    if (strcmp(cmd, "ASONG_TRK") == 0) {
        auto* se = crosspad::getPlatformServices().songEngine;
        if (!se) { cdc_reply("ATRK: no engine\r\n"); return true; }
        EXT_RAM_BSS_ATTR static char row[96];
        int armed = -1, live_kit = -1, used = 0;
        for (int t = 0; t < crosspad::AudioSong::kTracks; ++t) {
            bool inUse = false, seq = false;
            int route = -1, live = -1;
            unsigned blocks = 0;
            {
                std::lock_guard<std::recursive_mutex> l(se->songMutex());
                const crosspad::AudioSong& song = se->song();
                const crosspad::SongTrack& tr = song.tracks[t];
                inUse = tr.inUse;
                seq = tr.kind == crosspad::TrackKind::Seq;
                route = song.seqRoute(t);
                live = song.liveRoute(t);
                blocks = (unsigned)tr.clips.size();
                armed = song.armed;
                live_kit = song.liveKit;
            }
            if (!inUse) continue;
            ++used;
            float ll = 0.0f, lr = 0.0f;
            se->trackLevels(t, ll, lr);
            snprintf(row, sizeof(row), "ATRK: t=%d kind=%c route=%d live=%d fz=%d blocks=%u lvl=%.2f\r\n", t,
                     seq ? 's' : 'a', route, live, (int)se->freezeState((uint8_t)t), blocks, std::max(ll, lr));
            cdc_reply(row);
        }
        snprintf(row, sizeof(row), "ATRK: used=%d armed=%d live_kit=%d\r\n", used, armed, live_kit);
        cdc_reply(row);
        return true;
    }
    return false;
}

/* Why a playing song can be silent. ASONG already fills its 300-byte
 * budget on the 5 kB main task, so this is its own line. */
__attribute__((noinline)) static bool verb_asong_dbg(const char *cmd, void (*cdc_reply)(const char *text))
{
    if (strcmp(cmd, "ASONG_DBG") == 0) {
        auto* se = crosspad::getPlatformServices().songEngine;
        if (!se) { cdc_reply("ASONGDBG: no engine\r\n"); return true; }
        /* Static: the line outgrew what this task's stack should carry. */
        EXT_RAM_BSS_ATTR static char row[544];
        snprintf(row, sizeof(row), "ASONGDBG: %s\r\n", se->debugLine());
        cdc_reply(row);
        return true;
    }
    return false;
}

/* ASONG [OPEN name|BOUNCE scene track|PLAY [bar]|STOP|CANCEL|LEN bars|SYNC 0|1|TEMPO bpm|RENAME name|
 *        REGION a b|MERGE mask from to|IMPORT path a b track bar lead|EXPORT|EXPORTWAV|REPORT|
 *        REC bar [beats]|DUB bar [beats]|PUNCH R|D|N|BOUNCESEQ track|VOL track pct|MUTE track 0|1|
 *        CUT track bar|DUPREGION|SEQTRACK [kit]|PITCHTRACK instrument|DELTRACK track|
 *        DUP track block|DELBLOCK track block|MOVE track block bar|PASTE a b at|TRACKKIT track kit] -- the
 * audio song: the open project, a bounce in progress, playback. Scene and
 * track are 0-based. Every verb only asks -- the card work runs on the
 * song engine's worker, never on this drain loop -- so ok=1 means the
 * request was taken; poll bare ASONG for open=, play= and bounce=.
 * EXPORT writes the song as an Ableton Live Set into its folder (edit=
 * says when it is done); REPORT puts the last export's lines, one
 * "REPORT:" row each, before the status. REC and DUB record the pads onto
 * the seq track from a bar (Arrange's REC/DUB, beats of count-in), PUNCH
 * puts a REC or DUB in, or the take out, while the song plays; ASONG_SEQ
 * says what landed. */
__attribute__((noinline)) static bool verb_asong(const char *cmd, void (*cdc_reply)(const char *text))
{
    if (strncmp(cmd, "ASONG", 5) == 0 && (cmd[5] == 0 || cmd[5] == ' ')) {
        auto* se = crosspad::getPlatformServices().songEngine;
        if (!se) { cdc_reply("ERR ASONG no song engine\r\n"); return true; }
        const char* arg = cmd + 5;
        while (*arg == ' ') ++arg;
        int a = 0, b = 0, c3 = 0;
        bool ok = true;
        if      (strncmp(arg, "OPEN ", 5) == 0)             ok = se->requestOpen(arg + 5);
        else if (sscanf(arg, "BOUNCESEQ %d", &a) == 1)      ok = se->bounceSeqTrack((uint8_t)a);   // as Arrange's BOUNCE
        else if (sscanf(arg, "VOL %d %d", &a, &b) == 2 || sscanf(arg, "MUTE %d %d", &a, &b) == 2) {
            /* A track's fader in percent, or its M -- as Arrange's MIX sets them. */
            ok = a >= 0 && a < crosspad::AudioSong::kTracks;
            if (ok) {
                {
                    std::lock_guard<std::recursive_mutex> l(se->songMutex());
                    auto& t = se->song().tracks[a];
                    if (arg[0] == 'V') t.volume = (float)(b < 0 ? 0 : b) / 100.0f;
                    else               t.muted = b != 0;
                }
                se->commit();
            }
        }
        else if (sscanf(arg, "FREEZE %d", &a) == 1) {
            /* Freeze track a now (Arrange does it when ARM moves on): renders
             * found on the card are taken, the rest made. */
            ok = a >= 0 && a < crosspad::AudioSong::kTracks && se->freezeTrack((uint8_t)a);
        }
        else if (sscanf(arg, "OFFLINE %d", &a) == 1) {
            /* A freeze off the clock (1, the default) or in real time (0). */
            crosspad::song_engine_set_offline(a != 0);
        }
        else if (sscanf(arg, "ARM %d", &a) == 1) {
            /* The seq track REC and DUB take onto -- Arrange's ARM. */
            {
                std::lock_guard<std::recursive_mutex> l(se->songMutex());
                se->song().armed = (int8_t)a;
            }
            se->commit();
        }
        else if (strncmp(arg, "SEQTRACK ", 9) == 0 || strcmp(arg, "SEQTRACK") == 0) {
            /* A kit track on the lowest free track, armed, with a scene of
             * its own -- what Arrange's ADD TRACK > KITS does -- playing the
             * kit named (a kit.json as the kit list names it), or the song's.
             * It plays live once Arrange hands it the kits' engine. */
            const char* kit = arg[8] == ' ' ? arg + 9 : "";
            auto* sq = crosspad::getPlatformServices().sequencer;
            const bool added = sq && sq->addScene();
            {
                std::lock_guard<std::recursive_mutex> l(se->songMutex());
                auto& song = se->song();
                const int scene = song.sceneForNewSeq(sq ? sq->getSceneCount() : 1, added);
                const int t = song.freeTrack();
                ok = t >= 0 && scene >= 0 && song.addSeqTrack(t, crosspad::SeqSource::Kit, (uint8_t)scene, kit);
                if (ok) song.armed = (int8_t)t;
            }
            if (ok) se->commit();
        }
        else if (strncmp(arg, "PITCHTRACK ", 11) == 0) {
            /* A Pitch track on the lowest free track, armed, with a scene of
             * its own, playing the instrument named (an instrument.json, or a
             * pitched kit.json, from the card's root) -- Arrange's KITS >
             * PITCH with the instrument already picked. Beside two kit tracks
             * since core 2.6 (route 2). */
            auto* sq = crosspad::getPlatformServices().sequencer;
            const bool added = sq && sq->addScene();
            {
                std::lock_guard<std::recursive_mutex> l(se->songMutex());
                auto& song = se->song();
                const int scene = song.sceneForNewSeq(sq ? sq->getSceneCount() : 1, added);
                const int t = song.freeTrack();
                ok = t >= 0 && scene >= 0 && song.addSeqTrack(t, crosspad::SeqSource::Pitch, (uint8_t)scene);
                if (ok) {
                    song.armed = (int8_t)t;
                    song.instrument = arg + 11;
                }
            }
            if (ok) {
                se->commit();
                /* What a pick in Pitch Play leaves behind: Arrange keeps this
                 * instrument loaded for the track (its sound keeper). */
                crosspad::InstrumentPlayState& ps = crosspad::instrumentPlayState();
                ps.instrumentPath = arg + 11;
                crosspad::instrumentPlayStatePublished();
            }
        }
        else if (sscanf(arg, "DELTRACK %d", &a) == 1) {
            /* DEL on a track's header, confirmed: its clips leave the song,
             * the tracks under it move up. */
            {
                std::lock_guard<std::recursive_mutex> l(se->songMutex());
                auto& song = se->song();
                ok = a >= 0 && a < crosspad::AudioSong::kTracks && song.tracks[a].inUse;
                if (ok) song.removeTrack(a);
            }
            if (ok) se->commit();
        }
        else if (sscanf(arg, "DUP %d %d", &a, &b) == 2 || sscanf(arg, "DELBLOCK %d %d", &a, &b) == 2 ||
                 sscanf(arg, "MOVE %d %d %d", &a, &b, &c3) == 3) {
            /* A block's DUP (a copy straight after it), DEL, or MOVE to bar c3:
             * block b of track a, as the keys a block opens in Arrange. */
            {
                std::lock_guard<std::recursive_mutex> l(se->songMutex());
                auto& song = se->song();
                ok = a >= 0 && a < crosspad::AudioSong::kTracks && b >= 0 &&
                     b < (int)song.tracks[a].clips.size() && c3 >= 0;
                if (ok) {
                    auto& cs = song.tracks[a].clips;
                    if (arg[1] == 'U') {
                        crosspad::SongClip copy = cs[(size_t)b];
                        copy.bar = cs[(size_t)b].bar + cs[(size_t)b].bars;
                        cs.push_back(copy);
                    } else if (arg[0] == 'D') {
                        cs.erase(cs.begin() + b);
                    } else {
                        cs[(size_t)b].bar = (uint32_t)c3;
                    }
                    song.sortTrack(a);
                }
            }
            if (ok) se->commit();
        }
        else if (sscanf(arg, "PASTE %d %d %d", &a, &b, &c3) == 3) {
            /* EDIT's copy of bars [a, b) and paste at bar c3: what was there
             * moves on, cut where the paste starts if it crossed it. */
            {
                std::lock_guard<std::recursive_mutex> l(se->songMutex());
                auto& song = se->song();
                ok = a >= 0 && b > a && c3 >= 0;
                if (ok) {
                    song.seqBlocksExplicit(se->playEndBars());
                    const uint32_t spb = se->framesPerBar();
                    const auto part = song.copyRange((uint32_t)a, (uint32_t)b, spb);
                    song.insertBars((uint32_t)c3, (uint32_t)(b - a), spb);
                    song.pasteRange(part, (uint32_t)c3);
                }
            }
            if (ok) se->commit();
        }
        else if (int at = 0; sscanf(arg, "TRACKKIT %d %n", &a, &at) == 1 && at > 0 && arg[at]) {
            /* A kit track's kit picked again in Arrange's kit loader: the
             * song's too while it is the live one. */
            {
                std::lock_guard<std::recursive_mutex> l(se->songMutex());
                auto& song = se->song();
                ok = song.seqRoute(a) == 0;
                if (ok) song.setTrackKit(a, arg + at);
            }
            if (ok) se->commit();
        }
        else if (sscanf(arg, "BOUNCE %d %d", &a, &b) == 2)  ok = se->bounceScene((uint8_t)a, (uint8_t)b);
        else if (sscanf(arg, "PLAY %d", &a) == 1)           ok = se->play((uint32_t)a);
        else if (strncmp(arg, "PLAY", 4) == 0)              ok = se->play(0);
        else if (strncmp(arg, "STOP", 4) == 0)              se->stop();
        else if (strncmp(arg, "CANCEL", 6) == 0)            se->cancelBounce();
        else if (sscanf(arg, "REC %d %d", &a, &b) >= 1)     ok = se->recordSeq((uint32_t)a, crosspad::SyncTake::Record, (uint8_t)b);
        else if (sscanf(arg, "DUB %d %d", &a, &b) >= 1)     ok = se->recordSeq((uint32_t)a, crosspad::SyncTake::Overdub, (uint8_t)b);
        else if (strncmp(arg, "PUNCH ", 6) == 0)            ok = se->seqPunch(arg[6] == 'R' ? crosspad::SyncTake::Record
                                                                          : arg[6] == 'D' ? crosspad::SyncTake::Overdub
                                                                                          : crosspad::SyncTake::None);
        else if (sscanf(arg, "TEMPO %d", &a) == 1)         ok = se->requestTempo((float)a);
        else if (sscanf(arg, "MERGE %d %d %d", &a, &b, &c3) == 3) ok = se->requestMerge((uint32_t)a, (uint32_t)b, (uint32_t)c3);
        else if (strncmp(arg, "IMPORT ", 7) == 0) {
            EXT_RAM_BSS_ATTR static char src[128];
            unsigned ia = 0, ib = 0, it = 0, ibar = 0, ilead = 0;
            ok = sscanf(arg + 7, "%127s %u %u %u %u %u", src, &ia, &ib, &it, &ibar, &ilead) == 6 &&
                 se->requestImport(src, ia, ib, (uint8_t)it, ibar, ilead);
        }
        else if (sscanf(arg, "REGION %d %d", &a, &b) == 2) {
            {
                std::lock_guard<std::recursive_mutex> l(se->songMutex());
                se->song().loopStart = a > 0 ? (uint32_t)a : 0;
                se->song().loopEnd = b > 0 ? (uint32_t)b : 0;
            }
            se->commit();
        }
        else if (sscanf(arg, "CUT %d %d", &a, &b) == 2) {
            /* EDIT's "Cut track T at bar B": the block of track a running
             * across bar b in two there (ok=0 when none does). */
            int second = -1;
            if (a >= 0 && a < crosspad::AudioSong::kTracks && b >= 0) {
                std::lock_guard<std::recursive_mutex> l(se->songMutex());
                auto& song = se->song();
                song.seqBlocksExplicit(se->playEndBars());
                second = song.cutClip(a, (uint32_t)b, se->framesPerBar());
            }
            ok = second >= 0;
            if (ok) se->commit();
        }
        else if (strcmp(arg, "DUPREGION") == 0) {
            /* EDIT's "Duplicate the region x2": the region's bars again right
             * after it, every track, and the region twice as long. */
            {
                std::lock_guard<std::recursive_mutex> l(se->songMutex());
                auto& song = se->song();
                ok = song.hasRegion();
                if (ok) {
                    const uint32_t w = song.loopEnd - song.loopStart;
                    song.seqBlocksExplicit(se->playEndBars());
                    const uint32_t spb = se->framesPerBar();
                    const auto part = song.copyRange(song.loopStart, song.loopEnd, spb);
                    song.insertBars(song.loopEnd, w, spb);
                    song.pasteRange(part, song.loopEnd);
                    song.loopEnd += w;
                }
            }
            if (ok) se->commit();
        }
        else if (strncmp(arg, "RENAME ", 7) == 0)           ok = se->requestRename(arg + 7);
        else if (strcmp(arg, "DELETE") == 0)                 ok = se->requestDelete();   // the open project, clips and all
        else if (strcmp(arg, "EXPORT") == 0)                 ok = se->requestExportLiveSet();
        else if (strcmp(arg, "EXPORTWAV") == 0)              ok = se->requestExportWav();
        else if (strcmp(arg, "REPORT") == 0) {
            EXT_RAM_BSS_ATTR static char row[200];
            for (const auto& ln : se->editReport()) {
                snprintf(row, sizeof(row), "REPORT: %s\r\n", ln.c_str());
                cdc_reply(row);
            }
        }
        else if (sscanf(arg, "SYNC %d", &a) == 1) {
            {
                std::lock_guard<std::recursive_mutex> l(se->songMutex());
                se->song().syncSeq = a != 0;
            }
            se->commit();
        }
        else if (sscanf(arg, "LEN %d", &a) == 1) {          // 0 = to the last block
            {
                std::lock_guard<std::recursive_mutex> l(se->songMutex());
                se->song().length = a > 0 ? (uint32_t)a : 0;
            }
            se->commit();
        }
        else if (*arg) { cdc_reply("ERR ASONG OPEN name|BOUNCE scene track|PLAY [bar]|STOP|CANCEL|LEN bars|SYNC 0|1|TEMPO bpm|RENAME name|REGION a b|MERGE mask from to|IMPORT path a b track bar lead|EXPORT|EXPORTWAV|REPORT|REC bar [beats]|DUB bar [beats]|PUNCH R|D|N|BOUNCESEQ track|VOL track pct|MUTE track 0|1|CUT track bar|DUPREGION|ARM track|SEQTRACK [kitjson]|DELTRACK t|DUP t b|DELBLOCK t b|MOVE t b bar|PASTE a b at|TRACKKIT t kitjson\r\n"); return true; }

        const crosspad::BounceStatus bs = se->bounceStatus();
        std::lock_guard<std::recursive_mutex> songLock(se->songMutex());
        const crosspad::AudioSong& song = se->song();
        /* Static and integer-only: this runs on the 5 kB main task, where a
         * 300-byte frame plus printf's float path is enough to overflow it. */
        EXT_RAM_BSS_ATTR static char reply[448];   /* PSRAM: the bounce fields stand before file=/err= */
        constexpr int kTail = 3;   // "\r\n" and the terminator always fit
        const int posCenti = (int)(se->positionBars() * 100.0);
        /* Names last: a project may have spaces and an error always does, so
         * everything before them is key=value a host splits on spaces, and
         * "project=" / " err=" take the rest of the line. */
        int n = snprintf(reply, sizeof(reply) - kTail,
                         "ASONG: ok=%d open=%d edit=%d eprog=%u rgn=%u-%u bpm=%d len=%u sync=%d play=%d pos=%d.%02d under=%u "
                         "openfail=%u bounce=%d done=%u total=%u clips=",
                         ok ? 1 : 0, (int)se->openState(), (int)se->editState(), (unsigned)se->editProgress(),
                         (unsigned)song.loopStart, (unsigned)song.loopEnd, (int)lroundf(song.bpm),
                         (unsigned)song.playEnd(), song.syncSeq ? 1 : 0, se->playing() ? 1 : 0,
                         posCenti / 100, posCenti % 100, (unsigned)se->underruns(),
                         (unsigned)se->openFailures(), (int)bs.state,
                         (unsigned)bs.framesDone, (unsigned)bs.framesTotal);
        /* snprintf answers what it would have written: a long name or error
         * makes that more than the buffer, and every offset after it must be
         * clamped or the next write lands past the end. */
        n = std::min(n, (int)sizeof(reply) - kTail);
        for (int t = 0; t < std::max(song.usedTracks(), crosspad::AudioSong::kTracksV5); ++t) {
            n += snprintf(reply + n, sizeof(reply) - kTail - n, "%s%u", t ? "/" : "",
                          (unsigned)song.tracks[t].clips.size());
            n = std::min(n, (int)sizeof(reply) - kTail);
        }
        /* How the card kept up with the last bounce: what it could take is
         * 4096000 / chunk_avg_us kB/s; drain_kbps is the bus's own rate
         * while it keeps up. io_fb: pieces through stdio, since boot. */
        n += snprintf(reply + n, sizeof(reply) - kTail - n,
                      " chunks=%u chunk_avg_us=%u chunk_max_us=%u drain_kbps=%u io_fb=%u pieces=%u/%u",
                      (unsigned)bs.chunks, (unsigned)bs.chunkAvgUs, (unsigned)bs.chunkMaxUs,
                      (unsigned)bs.drainKBps, (unsigned)crosspad::song_engine_io_fallbacks(),
                      (unsigned)bs.piecesDone, (unsigned)bs.pieces);
        n = std::min(n, (int)sizeof(reply) - kTail);
        n += snprintf(reply + n, sizeof(reply) - kTail - n, " file=%s project=%s%s%s",
                      bs.file.empty() ? "-" : bs.file.c_str(), song.name.c_str(),
                      bs.error.empty() ? "" : " err=", bs.error.c_str());
        n = std::min(n, (int)sizeof(reply) - kTail);
        snprintf(reply + n, sizeof(reply) - n, "\r\n");
        cdc_reply(reply);
        return true;
    }
    return false;
}

/* CLIP [LAUNCH track file [bars]|STOP [track]|Q bars] -- the clip
 * launcher's live transport. Bare CLIP reports a line per track: the
 * song's fader and mute (what the engine plays it at), the loop and how
 * far into it, and the clip waiting for the next line. Names last. */
__attribute__((noinline)) static bool verb_clip(const char *cmd, void (*cdc_reply)(const char *text))
{
    if (strncmp(cmd, "CLIP", 4) == 0 && (cmd[4] == 0 || cmd[4] == ' ')) {
        crosspad::ISongEngine* se = crosspad::getPlatformServices().songEngine;
        if (!se) { cdc_reply("ERR CLIP no song engine\r\n"); return true; }
        const char* arg = cmd[4] ? cmd + 5 : "";
        while (*arg == ' ') ++arg;
        if (strncmp(arg, "LAUNCH", 6) == 0) {
            unsigned tr = 0, bars = 0;
            char file[96] = {0};
            /* The file may hold spaces: the track and the bars are read off
             * the front and the rest of the line is the name. */
            if (sscanf(arg + 6, " %u %95[^\r\n]", &tr, file) < 2) {
                cdc_reply("ERR CLIP LAUNCH track file [bars]\r\n");
                return true;
            }
            char* sp = strrchr(file, ' ');
            if (sp && sscanf(sp + 1, "%u", &bars) == 1 && bars) *sp = 0;
            cdc_reply(se->liveLaunch((uint8_t)tr, std::string(file), (uint16_t)bars)
                          ? "OK\r\n" : "ERR CLIP launch refused\r\n");
            return true;
        }
        if (strncmp(arg, "STOP", 4) == 0) {
            unsigned tr = crosspad::AudioSong::kTracks;
            sscanf(arg + 4, " %u", &tr);
            cdc_reply(se->liveStop((uint8_t)tr) ? "OK\r\n" : "ERR CLIP not running\r\n");
            return true;
        }
        if (strncmp(arg, "Q", 1) == 0 && (arg[1] == 0 || arg[1] == ' ')) {
            unsigned q = 1;
            sscanf(arg + 1, " %u", &q);
            se->liveQuant((uint8_t)q);
            cdc_reply("OK\r\n");
            return true;
        }
        if (*arg) { cdc_reply("ERR CLIP LAUNCH track file [bars]|STOP [track]|Q bars\r\n"); return true; }
        /* On the heap: a track's state is ~64 B, kTracks of them too much for this task's stack. */
        auto live = std::make_unique<crosspad::ISongEngine::LiveState>();
        crosspad::ISongEngine::LiveState& st = *live;
        if (!se->liveState(st)) { cdc_reply("ERR CLIP no live transport\r\n"); return true; }
        EXT_RAM_BSS_ATTR static char reply[220];
        const int barCenti = (int)(st.bars * 100.0);
        snprintf(reply, sizeof(reply), "CLIP: on=%d bars=%d.%02d q=%u fpb=%u\r\n",
                 st.on ? 1 : 0, barCenti / 100, barCenti % 100,
                 (unsigned)st.quantBars, (unsigned)st.framesPerBar);
        cdc_reply(reply);
        for (int t = 0; t < crosspad::AudioSong::kTracks; ++t) {
            float vol = 0.0f;
            bool muted = false;
            {
                std::lock_guard<std::recursive_mutex> l(se->songMutex());
                vol = se->song().tracks[t].volume;
                muted = se->song().tracks[t].muted;
            }
            const crosspad::ISongEngine::LiveTrack& lt = st.tracks[t];
            const int volCenti = (int)(vol * 100.0f);
            snprintf(reply, sizeof(reply),
                     "CLIP: t=%d vol=%d.%02d mute=%d bars=%u loop=%u phase=%u stop=%d pend=%s file=%s\r\n",
                     t, volCenti / 100, volCenti % 100, muted ? 1 : 0, (unsigned)lt.bars,
                     (unsigned)lt.loopFrames, (unsigned)lt.phase, lt.stopping ? 1 : 0,
                     lt.pending.empty() ? "-" : lt.pending.c_str(),
                     lt.file.empty() ? "-" : lt.file.c_str());
            cdc_reply(reply);
        }
        cdc_reply("CLIP: end\r\n");
        return true;
    }
    return false;
}

/* ASEQS -- the song's sequences (AudioSong::seqs) and order, and the
 * engine's live / song mode: one "SEQS:" row per sequence (slot, start
 * and bars on the timeline, colour, launch 0 now 1 beat 2 bar 3 end,
 * then 0 loop 1 next 2 stop, tracks=bit mask, hidden= clips past its
 * end, name last), one row with the order (seq:repeat ...), then
 * mode=0 timeline 1 live 2 song, play, slot, queued, entry, pass, bars
 * into the sequence. Edits as Arrange's sequences screens make them:
 * ASEQS NEW k | BARS k n | COPY a b | CLEAR k | SWAP a b | LAUNCH k q |
 * THEN k t | NAME k text | ORDER k:r k:r ... | ADOPT; playback:
 * ASEQS GO k (live launch) | CANCEL | SONG [entry]. Slots from 0. */
__attribute__((noinline)) static bool verb_aseqs(const char *cmd, void (*cdc_reply)(const char *text))
{
    if (strncmp(cmd, "ASEQS", 5) == 0 && (cmd[5] == 0 || cmd[5] == ' ')) {
        auto* se = crosspad::getPlatformServices().songEngine;
        if (!se) { cdc_reply("ERR ASEQS no song engine\r\n"); return true; }
        EXT_RAM_BSS_ATTR static char row[160];
        const char* arg = cmd + 5;
        while (*arg == ' ') ++arg;
        int a = 0, b = 0;
        if (*arg) {
            bool ok = true, edit = true;
            const uint32_t spb = se->framesPerBar();
            constexpr int kSlots = crosspad::AudioSong::kSeqSlots;
            {
                std::lock_guard<std::recursive_mutex> l(se->songMutex());
                crosspad::AudioSong& s = se->song();
                if      (sscanf(arg, "NEW %d", &a) == 1)          ok = s.seqCreate(a);
                else if (sscanf(arg, "BARS %d %d", &a, &b) == 2)  ok = b > 0 && s.seqSetBars(a, (uint32_t)b, spb);
                else if (sscanf(arg, "COPY %d %d", &a, &b) == 2)  ok = s.seqCopy(a, b, spb);
                else if (sscanf(arg, "CLEAR %d", &a) == 1)        ok = s.seqClear(a, spb);
                else if (sscanf(arg, "SWAP %d %d", &a, &b) == 2)  ok = s.seqSwap(a, b);
                else if (sscanf(arg, "LAUNCH %d %d", &a, &b) == 2) {
                    ok = a >= 0 && a < kSlots && s.seqs[a].used() && b >= 0 && b <= 3;
                    if (ok) s.seqs[a].launch = (crosspad::SeqLaunch)b;
                } else if (sscanf(arg, "THEN %d %d", &a, &b) == 2) {
                    ok = a >= 0 && a < kSlots && s.seqs[a].used() && b >= 0 && b <= 2;
                    if (ok) s.seqs[a].then = (crosspad::SeqThen)b;
                } else if (sscanf(arg, "NAME %d", &a) == 1) {
                    const char* n = strchr(arg + 5, ' ');
                    ok = a >= 0 && a < kSlots && s.seqs[a].used() && n && n[1];
                    if (ok) s.seqs[a].name = std::string(n + 1).substr(0, crosspad::SongSeq::kNameMax);
                } else if (strncmp(arg, "ORDER", 5) == 0) {
                    s.order.clear();
                    const char* p2 = arg + 5;
                    int k = 0, r = 0, used = 0;
                    while (sscanf(p2, " %d:%d%n", &k, &r, &used) == 2) {
                        if (k >= 0 && k < kSlots && (int)s.order.size() < crosspad::AudioSong::kMaxEntries)
                            s.order.push_back({(uint8_t)k, (uint8_t)std::max(1, std::min(r, 16))});
                        p2 += used;
                    }
                } else if (strcmp(arg, "ADOPT") == 0) {
                    ok = s.seqAdoptWhole(se->playEndBars());
                } else {
                    edit = false;
                }
            }
            if (edit) {
                if (ok) se->commit();
            } else if (sscanf(arg, "GO %d", &a) == 1) {
                ok = a >= 0 && se->seqLaunch((uint8_t)a);
            } else if (strcmp(arg, "CANCEL") == 0) {
                se->seqCancel();
            } else if (strncmp(arg, "SONG", 4) == 0) {
                a = 0;
                sscanf(arg + 4, " %d", &a);
                ok = se->seqPlaySong(a, -1);
            } else {
                cdc_reply("ERR ASEQS NEW|BARS|COPY|CLEAR|SWAP|LAUNCH|THEN|NAME|ORDER|ADOPT|GO|CANCEL|SONG\r\n");
                return true;
            }
            cdc_reply(ok ? "OK\r\n" : "ERR ASEQS refused\r\n");
            return true;
        }
        {
            std::lock_guard<std::recursive_mutex> l(se->songMutex());
            const crosspad::AudioSong& s = se->song();
            for (int k = 0; k < crosspad::AudioSong::kSeqSlots; ++k) {
                const crosspad::SongSeq& q = s.seqs[k];
                if (!q.used() && !q.cleared) continue;
                snprintf(row, sizeof(row),
                         "SEQS: slot=%d start=%u bars=%u colour=%u launch=%u then=%u tracks=%lx hidden=%d cleared=%u name=%s\r\n",
                         k, (unsigned)q.start, (unsigned)q.bars, (unsigned)q.colour, (unsigned)q.launch,
                         (unsigned)q.then, (unsigned long)s.seqTrackMask(k), s.seqHiddenClips(k),
                         (unsigned)q.cleared, q.name.c_str());
                cdc_reply(row);
            }
            int n = snprintf(row, sizeof(row), "SEQS: order=");
            for (const auto& e : s.order) {
                if (n > (int)sizeof(row) - 12) break;
                n += snprintf(row + n, sizeof(row) - n, "%u:%u ", (unsigned)e.seq, (unsigned)e.repeat);
            }
            snprintf(row + n, sizeof(row) - n, "\r\n");
            cdc_reply(row);
        }
        crosspad::ISongEngine::SeqState st;
        se->seqState(st);
        snprintf(row, sizeof(row), "SEQS: mode=%u play=%d slot=%d queued=%d entry=%d pass=%u bars=%.2f song=%.2f\r\n",
                 (unsigned)st.mode, st.playing ? 1 : 0, (int)st.slot, (int)st.queued, (int)st.entry,
                 (unsigned)st.pass, st.seqBars, st.songBars);
        cdc_reply(row);
        return true;
    }
    return false;
}

/* In the order hil_control_handle_cdc() tried them. */
bool song_verbs_handle(const char *cmd, void (*reply)(const char *text))
{
    return verb_seq_dump(cmd, reply)
        || verb_seq(cmd, reply)
        || verb_song(cmd, reply)
        || verb_asong_seq(cmd, reply)
        || verb_asong_trk(cmd, reply)
        || verb_asong_dbg(cmd, reply)
        || verb_asong(cmd, reply)
        || verb_clip(cmd, reply)
        || verb_aseqs(cmd, reply);
}
