/**
 * @file mixer_verbs.cpp
 * @brief The output and mixer verbs: OUTVOL, SPEAKERS, MIX_EQ, MIX_LVL,
 *        MIX_PRESET, INPUT_MON, MIX_ROUTE, MIX_SOLO, MIX_MUTE, MIX_VOL,
 *        MIX_OUT_MUTE, MIX_OUT_VOL (docs/subsystems/audio-routing.md).
 *
 * Run on the CDC drain loop and, for MIX_LVL, on the companion's main task.
 * A set that saves the desk posts the save to the LVGL thread, after the reply.
 */
#include "mixer_verbs.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "esp_err.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"

#if __has_include(<crosspad-mixer/AudioMixerEngine.hpp>)
#include <crosspad-mixer/AudioMixerEngine.hpp>
#include <crosspad-mixer/MixerPresets.hpp>
#define HIL_HAS_MIXER 1
#endif
#include "CrosspadPlatform.hpp"
#include "bsp_es8388.h"
#include "crosspad/audio/IInputMonitor.hpp"
#include "crosspad/audio/IOutputLevels.hpp"
#include "crosspad/audio/OutputEq.hpp"
#include "crosspad/control/MixerLevels.hpp"
#include "crosspad/platform/PlatformServices.hpp"
#include "crosspad/sampletools/RecInput.hpp"
#include "crosspad/settings/CrosspadSettings.hpp"
#include "crosspad/stm32/Stm32Manager.hpp"
#include "hil_text.h"
#include "lv_async_safe.h"
#include "stm32_reg_map.h"

/* One function per verb, never inlined: they run on the 5 kB main task under
 * hil_control_handle_cdc()'s frame, and one merged frame would hold every
 * verb's buffers at once. */

/* OUTVOL [out pct] -- a codec's whole output volume, older than the
 * per-output levels (OutputLevelsPort). out 1 is codec 1, Line out (the
 * jack marked Out 3/4); out 2 is codec 0, every pair of it: the Speakers
 * and the Phones (the jack marked Out 1/2). A set is hardware only. Bare
 * OUTVOL reads the saved Line out and Speakers levels and the speakers'
 * switch (masterFX.speakersEnabled). The out1=/out2= keys stay as they
 * are: crosspad-hil reads them, and the text in brackets is not parsed. */
__attribute__((noinline)) static bool verb_outvol(const char *cmd, void (*cdc_reply)(const char *text))
{
    if (strncmp(cmd, "OUTVOL", 6) == 0 && (cmd[6] == 0 || cmd[6] == ' ')) {
        const char* arg = cmd[6] ? cmd + 7 : "";
        while (*arg == ' ') ++arg;
        if (*arg) {
            unsigned out = 1, pct = 50;
            if (sscanf(arg, "%u %u", &out, &pct) != 2 || out < 1 || out > 2 || pct > 100) {
                cdc_reply("ERR OUTVOL out(1|2) pct(0..100)\r\n");
                return true;
            }
            /* out 1 is codec 1, out 2 is codec 0. */
            const esp_err_t err = bsp_es8388_set_volume(
                (out == 1) ? BSP_I2S_INTERFACE_1 : BSP_I2S_INTERFACE_0, (int)pct);
            cdc_reply(err == ESP_OK ? "OK\r\n" : "ERR OUTVOL codec not up\r\n");
            return true;
        }
        crosspad::CrosspadSettings* st = crosspad::CrosspadSettings::getInstance();
        char reply[176];
        snprintf(reply, sizeof(reply),
                 "OUTVOL: out1=%u out2=%u spk_amp=%s"
                 "  (out1=codec1=Line out 3/4, out2=Speakers; set 2 = all codec0: Speakers+Phones 1/2)\r\n",
                 st ? (unsigned)st->masterFX.outVolumeCodec[1][0] : 0u,
                 st ? (unsigned)st->masterFX.outVolumeCodec[0][0] : 0u,
                 (st && st->masterFX.speakersEnabled) ? "on" : "off");
        cdc_reply(reply);
        return true;
    }
    return false;
}

/* SPEAKERS [0|1 [pct]] -- Settings -> Audio's Speakers switch and the
 * speakers' saved level, set as that switch and the output's slider set
 * them (IOutputLevels: saved; off drops the amp at once). Bare reads
 * "SPEAKERS: on=0|1 level=N". A UI walk that lands on the switch leaves
 * it on across reboots; crosspad-hil puts it back with this. The set runs
 * on the LVGL thread (NVS writes), after the reply. */
__attribute__((noinline)) static bool verb_speakers(const char *cmd, void (*cdc_reply)(const char *text))
{
    if (strncmp(cmd, "SPEAKERS", 8) == 0 && (cmd[8] == 0 || cmd[8] == ' ')) {
        static int s_spkOn = -1, s_spkPct = -1;
        auto* st = crosspad::CrosspadSettings::getInstance();
        int on = -1, pct = -1;
        const int n = cmd[8] ? sscanf(cmd + 9, "%d %d", &on, &pct) : 0;
        if (n == 0 && cmd[8] == 0) {
            char reply[64];
            snprintf(reply, sizeof(reply), "SPEAKERS: on=%d level=%u\r\n",
                     (st && st->masterFX.speakersEnabled) ? 1 : 0,
                     st ? (unsigned)st->masterFX.outVolumeCodec[0][0] : 0u);
            cdc_reply(reply);
            return true;
        }
        if (n < 1 || (on != 0 && on != 1) || (n == 2 && (pct < 0 || pct > 100)) ||
            !crosspad::getPlatformServices().outputLevels) {
            cdc_reply("ERR SPEAKERS [0|1 [pct]]\r\n");
            return true;
        }
        s_spkOn = on;
        s_spkPct = n == 2 ? pct : -1;
        cdc_reply("OK\r\n");
        lv_async_call_locked([](void*) {
            auto* ol = crosspad::getPlatformServices().outputLevels;
            for (int i = 0; ol && i < ol->outputs(); ++i) {
                if (strcmp(ol->name(i), "Speakers") != 0) continue;
                if (s_spkPct >= 0) ol->setLevel(i, s_spkPct);
                ol->setMuted(i, s_spkOn == 0);
            }
            if (s_spkOn == 0) {
                if (auto* cs = crosspad::getStm32Manager().configSync()) cs->writeReg8(REG_CTL_AUDIO_EN, 0);
            }
        }, nullptr);
        return true;
    }
    return false;
}

/* MIX_EQ [out ON|OFF|FLAT | out band OFF | out band PEAK|LOSHELF|HISHELF|HP|LP hz [db] [q]]
 * -- the four bands across an output, for evening out what it plays
 * through. Bare MIX_EQ reports a line per output; db is in tenths and q
 * in hundredths, because this task has no room for printf's float path
 * (see MIX_LVL). */
__attribute__((noinline)) static bool verb_mix_eq(const char *cmd, void (*cdc_reply)(const char *text))
{
    if (strncmp(cmd, "MIX_EQ", 6) == 0 && (cmd[6] == 0 || cmd[6] == ' ')) {
        auto& mx = getMixerEngine();
        const char* arg = cmd[6] ? cmd + 7 : "";
        while (*arg == ' ') ++arg;
        if (*arg) {
            unsigned out = 0;
            char rest[80] = {0};
            if (sscanf(arg, "%u %79[^\r\n]", &out, rest) < 1 || out >= mx.maxOutputs()) {
                cdc_reply("ERR MIX_EQ out band ...\r\n");
                return true;
            }
            /* More outputs than EQs: past the last one the engine sets nothing. */
            if (out >= kMixerEqOutputs) {
                cdc_reply("ERR MIX_EQ out has no EQ\r\n");
                return true;
            }
            crosspad::EqSettings eq = mx.getOutputEq((uint8_t)out);
            if (strncmp(rest, "ON", 2) == 0)       eq.on = true;
            else if (strncmp(rest, "OFF", 3) == 0) eq.on = false;
            else if (strncmp(rest, "FLAT", 4) == 0) eq = crosspad::EqSettings{};
            else {
                unsigned band = 0;
                char kind[12] = {0};
                int hz = 1000, dbT = 0, qH = 70;
                const int got = sscanf(rest, "%u %11s %d %d %d", &band, kind, &hz, &dbT, &qH);
                if (got < 2 || band >= crosspad::kEqBands) {
                    cdc_reply("ERR MIX_EQ out band PEAK|LOSHELF|HISHELF|HP|LP hz [db*10] [q*100]\r\n");
                    return true;
                }
                crosspad::EqBand& b = eq.band[band];
                if      (!strcmp(kind, "OFF"))     b.kind = crosspad::EqKind::Off;
                else if (!strcmp(kind, "PEAK"))    b.kind = crosspad::EqKind::Peak;
                else if (!strcmp(kind, "LOSHELF")) b.kind = crosspad::EqKind::LowShelf;
                else if (!strcmp(kind, "HISHELF")) b.kind = crosspad::EqKind::HighShelf;
                else if (!strcmp(kind, "HP"))      b.kind = crosspad::EqKind::HighPass;
                else if (!strcmp(kind, "LP"))      b.kind = crosspad::EqKind::LowPass;
                else { cdc_reply("ERR MIX_EQ kind\r\n"); return true; }
                if (got >= 3) b.hz = (float)hz;
                if (got >= 4) b.gainDb = (float)dbT / 10.0f;
                if (got >= 5) b.q = (float)qH / 100.0f;
                /* A band worth having is a band that is on. */
                if (b.kind != crosspad::EqKind::Off) eq.on = true;
            }
            mx.setOutputEq((uint8_t)out, eq);
            /* A host's command sticks: the desk is saved, off this task (the
             * platform defers it to the LVGL thread). */
            mx.notifyStateChanged();
            cdc_reply("OK\r\n");
            return true;
        }
        static const char* kKinds[] = {"off", "loshelf", "peak", "hishelf", "hp", "lp"};
        for (uint8_t o = 0; o < mx.numOutputs(); ++o) {
            const crosspad::EqSettings eq = mx.getOutputEq(o);
            /* On the stack, not static: this task has a few hundred bytes of
             * internal RAM to spare at boot and every static here is BSS.
             * Safe because nothing below formats a float (see MIX_LVL). */
            char reply[220];
            int n = snprintf(reply, sizeof(reply) - 3, "MIXEQ: out=%u on=%d live=%d", (unsigned)o,
                             eq.on ? 1 : 0, mx.isOutputEqActive(o) ? 1 : 0);
            for (int i = 0; i < crosspad::kEqBands; ++i) {
                const crosspad::EqBand& b = eq.band[i];
                const int k = (int)b.kind;
                n += snprintf(reply + n, sizeof(reply) - 3 - n, " b%d=%s/%d/%d/%d", i,
                              k >= 0 && k <= 5 ? kKinds[k] : "?", (int)b.hz,
                              (int)(b.gainDb * 10.0f), (int)(b.q * 100.0f));
                n = std::min(n, (int)sizeof(reply) - 3);
            }
            snprintf(reply + n, sizeof(reply) - n, "\r\n");
            cdc_reply(reply);
        }
        cdc_reply("MIXEQ: end\r\n");
        return true;
    }
    return false;
}

#ifdef HIL_HAS_MIXER
/* MIX_PRESET, off the main task: see its verb. */
static volatile bool s_mix_preset_busy = false;
static char s_mix_preset_cmd[160];   // as long as a CDC line can be

static void mix_preset_task(void *arg)
{
    const auto cdc_reply = reinterpret_cast<void (*)(const char *)>(arg);   // the verb's reply path
    auto& pr = crosspad::getMixerPresets();
    const HilMixPresetCmd c = hil_parse_mix_preset(s_mix_preset_cmd);
    bool ok = true;   // a bare MIX_PRESET only reports
    if (c.action == HilMixPresetAction::Load)      ok = pr.load(c.slot - 1);
    else if (c.action == HilMixPresetAction::Save) ok = pr.save(c.slot - 1, c.name);
    else if (c.action == HilMixPresetAction::Undo) ok = pr.undo();
    pr.refresh();
    char reply[320];
    int len = snprintf(reply, sizeof(reply), "MIXPRE: ok=%d undo=%d dir=%s", ok ? 1 : 0, pr.canUndo() ? 1 : 0,
                       pr.dir().c_str());
    for (int s = 0; s < crosspad::MixerPresets::kSlots && len < (int)sizeof(reply) - 32; ++s) {
        const auto& i = pr.info(s);
        const char k = i.kind == crosspad::MixerPresets::Kind::Saved ? 's'
                     : i.kind == crosspad::MixerPresets::Kind::Factory ? 'f' : 'e';
        len += snprintf(reply + len, sizeof(reply) - len, " %d=%c:%s", s + 1, k, i.name.c_str());
    }
    snprintf(reply + std::min(len, (int)sizeof(reply) - 3), 3, "\r\n");
    cdc_reply(reply);
    s_mix_preset_busy = false;
    /* Created WithCaps, so it must be deleted WithCaps or the stack leaks. */
    vTaskDeleteWithCaps(nullptr);
}

/* Per-channel and per-output mixer meters, with each channel's route/volume/
 * mute — to place where a rendered voice (SMPL_PEAK non-zero) is lost before
 * the output bus the amp gate reads. */
static void handle_mix_lvl(void (*cdc_reply)(const char *text))
{
    crosspad::control::readMixerLevels(getMixerEngine(),
        [cdc_reply](const crosspad::control::MixerChannelLevel &row) {
            char reply[176];
            hil_text_mix_channel(reply, sizeof(reply), row);
            cdc_reply(reply);
        },
        [cdc_reply](const crosspad::control::MixerOutputLevel &row) {
            char reply[144];
            hil_text_mix_output(reply, sizeof(reply), row);
            cdc_reply(reply);
        },
        /* The limiter's deepest gain since the last MIX_LVL (1.000 = it never
         * acted): on each output above, and on the pads tap bounces and
         * takes record. */
        [cdc_reply](const crosspad::control::MixerTapLevel &row) {
            char reply[48];
            hil_text_mix_tap(reply, sizeof(reply), row);
            cdc_reply(reply);
        });
    cdc_reply("MIXLVL: end\r\n");
}

__attribute__((noinline)) static bool verb_mix_lvl(const char *cmd, void (*cdc_reply)(const char *text))
{
    if (strncmp(cmd, "MIX_LVL", 7) == 0) {
        handle_mix_lvl(cdc_reply);
        return true;
    }
    return false;
}

/* MIX_PRESET [LOAD n|SAVE n name|UNDO] -- the Mixer's presets, slots 1..6:
 * each slot's kind (s saved, f starting point, e empty) and name. On a
 * task of its own, as FW_LIST: every form reads the card, and on the 4 kB
 * main task the FATFS open under it overflowed the stack and rebooted the
 * board (09.10.2026). */
__attribute__((noinline)) static bool verb_mix_preset(const char *cmd, void (*cdc_reply)(const char *text))
{
    if (strncmp(cmd, "MIX_PRESET", 10) == 0 && (cmd[10] == 0 || cmd[10] == ' ')) {
        if (hil_parse_mix_preset(cmd).action == HilMixPresetAction::Bad) {
            cdc_reply("MIXPRE: ERR MIX_PRESET [LOAD n|SAVE n name|UNDO]\r\n");
            return true;
        }
        if (s_mix_preset_busy) { cdc_reply("MIXPRE: ERR busy\r\n"); return true; }
        s_mix_preset_busy = true;
        snprintf(s_mix_preset_cmd, sizeof(s_mix_preset_cmd), "%s", cmd);
        if (xTaskCreatePinnedToCoreWithCaps(mix_preset_task, "mix_preset", 8192,
                                            reinterpret_cast<void *>(cdc_reply), 1, nullptr, 0,
                                            MALLOC_CAP_SPIRAM) != pdPASS) {
            s_mix_preset_busy = false;
            cdc_reply("MIXPRE: ERR no task\r\n");
        }
        return true;
    }
    return false;
}

/* INPUT_MON MIC|LINE|MICLINE|USB [0|1] -- an input heard live or not, as
 * Arrange's audio track sets it (IInputMonitor: the Mixer's MONITOR at
 * all or off for that input's channels). Bare: whether it is. CDC only,
 * as MIX_ROUTE: it changes the desk. */
__attribute__((noinline)) static bool verb_input_mon(const char *cmd, void (*cdc_reply)(const char *text))
{
    if (strncmp(cmd, "INPUT_MON ", 10) == 0) {
        char name[12] = {};
        int on = -1;
        const int got = sscanf(cmd + 10, "%11s %d", name, &on);
        crosspad::RecInput in = crosspad::RecInput::Mic;
        bool known = true;
        if (strcmp(name, "MIC") == 0)          in = crosspad::RecInput::Mic;
        else if (strcmp(name, "LINE") == 0)    in = crosspad::RecInput::Line;
        else if (strcmp(name, "MICLINE") == 0) in = crosspad::RecInput::MicLine;
        else if (strcmp(name, "USB") == 0)     in = crosspad::RecInput::Usb;
        else                                   known = false;
        crosspad::IInputMonitor* mon = crosspad::getPlatformServices().inputMonitor;
        if (!known || got < 1 || (got == 2 && on != 0 && on != 1)) {
            cdc_reply("ERR usage INPUT_MON MIC|LINE|MICLINE|USB [0|1]\r\n");
        } else if (!mon || !mon->canMonitor(in)) {
            cdc_reply("ERR no_monitor\r\n");
        } else {
            if (got == 2 && !mon->setMonitoring(in, on == 1)) { cdc_reply("ERR set\r\n"); return true; }
            char out[40];
            snprintf(out, sizeof(out), "INPUT_MON: %s %d\r\n", name, mon->monitoring(in) ? 1 : 0);
            cdc_reply(out);
        }
        return true;
    }
    return false;
}

/* MIX_ROUTE ch out 0|1 -- a send on or off, as the Mixer's MONITOR and
 * ROUTE set them (an IN channel sent anywhere holds its ADC on the input):
 * a send switched on whose level was dragged to nothing comes back at unity. */
__attribute__((noinline)) static bool verb_mix_route(const char *cmd, void (*cdc_reply)(const char *text))
{
    {
        int ch = -1, out = -1, on = -1;
        if (sscanf(cmd, "MIX_ROUTE %d %d %d", &ch, &out, &on) == 3) {
            auto& mx = getMixerEngine();
            const bool ok = ch >= 0 && ch < mx.maxChannels() && mx.isChannelActive((uint8_t)ch) &&
                            out >= 0 && out < mx.numOutputs() && (on == 0 || on == 1);
            if (ok) {
                if (on == 1 && mx.getRouteVolume((uint8_t)ch, (uint8_t)out) <= 0.0f) {
                    mx.setRouteVolume((uint8_t)ch, (uint8_t)out, 1.0f);
                }
                mx.setRouteEnabled((uint8_t)ch, (uint8_t)out, on == 1);
            }
            cdc_reply(ok ? "OK\r\n" : "ERR MIX_ROUTE ch out 0|1\r\n");
            return true;
        }
    }
    return false;
}

/* MIX_SOLO -- the soloed channels (MIX_LVL numbering), "-" for none;
 * MIX_SOLO ch 0|1 sets one, as the Mixer's S button does. A solo the desk
 * keeps in NVS silences every other channel, USB playback included, and
 * MIX_LVL does not show it: an audio test then measures silence. Saved
 * like MIX_MUTE, after the reply. CDC only. */
__attribute__((noinline)) static bool verb_mix_solo(const char *cmd, void (*cdc_reply)(const char *text))
{
    if (strncmp(cmd, "MIX_SOLO", 8) == 0 && (cmd[8] == 0 || cmd[8] == ' ')) {
        auto& mx = getMixerEngine();
        int ch = -1, on = -1;
        const int n = sscanf(cmd, "MIX_SOLO %d %d", &ch, &on);
        if (n == 2) {
            const bool ok = ch >= 0 && ch < mx.maxChannels() && mx.isChannelActive((uint8_t)ch) &&
                            (on == 0 || on == 1);
            if (!ok) { cdc_reply("ERR MIX_SOLO [ch 0|1]\r\n"); return true; }
            mx.setChannelSolo((uint8_t)ch, on == 1);
            cdc_reply("OK\r\n");
            lv_async_call_locked([](void*) { getMixerEngine().notifyStateChanged(); }, nullptr);
            return true;
        }
        if (cmd[8] != 0) { cdc_reply("ERR MIX_SOLO [ch 0|1]\r\n"); return true; }
        char reply[96];
        size_t len = (size_t)snprintf(reply, sizeof(reply), "MIXSOLO: ch=");
        bool any = false;
        for (int i = 0; i < mx.maxChannels() && len < sizeof(reply) - 8; ++i) {
            if (!mx.isChannelActive((uint8_t)i) || !mx.isChannelSoloed((uint8_t)i)) continue;
            len += (size_t)snprintf(reply + len, sizeof(reply) - len, "%s%d", any ? "," : "", i);
            any = true;
        }
        snprintf(reply + len, sizeof(reply) - len, "%s\r\n", any ? "" : "-");
        cdc_reply(reply);
        return true;
    }
    return false;
}

/* MIX_SC -- the sidechain: "MIXSC: key=… duck=… thr=… depth=… atk=… rel=…
 * gain=…" (channels in MIX_LVL numbering, "-" for none; gain is the deepest
 * duck since the last MIX_SC, 1.000 for none). MIX_SC ch off|key|duck sets
 * what one channel is to it, as the channel window's buttons do;
 * MIX_SC PARAM thrDb depthDb atkMs relMs sets the shared detector (clamped
 * by the engine). Saved like MIX_SOLO, after the reply. CDC only. */
__attribute__((noinline)) static bool verb_mix_sc(const char *cmd, void (*cdc_reply)(const char *text))
{
    if (strncmp(cmd, "MIX_SC", 6) != 0 || (cmd[6] != 0 && cmd[6] != ' ')) return false;
    auto& mx = getMixerEngine();
    int ch = -1;
    char role[8] = {};
    float thr = 0, depth = 0, atk = 0, rel = 0;
    if (sscanf(cmd, "MIX_SC PARAM %f %f %f %f", &thr, &depth, &atk, &rel) == 4) {
        mx.setSidechain({thr, depth, atk, rel});
    } else if (sscanf(cmd, "MIX_SC %d %7s", &ch, role) == 2) {
        const bool key = !strcmp(role, "key"), duck = !strcmp(role, "duck"), off = !strcmp(role, "off");
        if (ch < 0 || ch >= mx.maxChannels() || !mx.isChannelActive((uint8_t)ch) || !(key || duck || off)) {
            cdc_reply("ERR MIX_SC [ch off|key|duck | PARAM thrDb depthDb atkMs relMs]\r\n");
            return true;
        }
        mx.setSidechainKey((uint8_t)ch, key);
        mx.setSidechainDuck((uint8_t)ch, duck);
    } else if (cmd[6] != 0) {
        cdc_reply("ERR MIX_SC [ch off|key|duck | PARAM thrDb depthDb atkMs relMs]\r\n");
        return true;
    }
    if (cmd[6] != 0) {
        cdc_reply("OK\r\n");
        lv_async_call_locked([](void*) { getMixerEngine().notifyStateChanged(); }, nullptr);
        return true;
    }
    char reply[160];
    size_t len = (size_t)snprintf(reply, sizeof(reply), "MIXSC:");
    for (int pass = 0; pass < 2; ++pass) {
        len += (size_t)snprintf(reply + len, sizeof(reply) - len, pass ? " duck=" : " key=");
        bool any = false;
        for (int i = 0; i < mx.maxChannels() && len < sizeof(reply) - 64; ++i) {
            if (!mx.isChannelActive((uint8_t)i)) continue;
            if (!(pass ? mx.isSidechainDuck((uint8_t)i) : mx.isSidechainKey((uint8_t)i))) continue;
            len += (size_t)snprintf(reply + len, sizeof(reply) - len, "%s%d", any ? "," : "", i);
            any = true;
        }
        if (!any) len += (size_t)snprintf(reply + len, sizeof(reply) - len, "-");
    }
    const AudioMixerEngine::SidechainParams p = mx.getSidechain();
    snprintf(reply + len, sizeof(reply) - len, " thr=%.1f depth=%.1f atk=%.1f rel=%.0f gain=%.3f\r\n",
             (double)p.thresholdDb, (double)p.depthDb, (double)p.attackMs, (double)p.releaseMs,
             (double)mx.takeSidechainGain());
    cdc_reply(reply);
    return true;
}

/* MIX_MUTE ch 0|1, MIX_VOL ch pct, MIX_OUT_MUTE out 0|1, MIX_OUT_VOL out pct
 * -- a channel's (MIX_LVL numbering) or an output's mute and level, set
 * with the setters the Mixer's M button and fader use. pct is linear gain
 * in percent: 100 is unity, MIX_LVL's vol=1.00. The Mixer screen, when it
 * is open, shows the change on its next tick (it is written from the
 * engine). The desk is saved as the Mixer's close saves it
 * (notifyStateChanged), so a reboot keeps it -- after the reply: the save
 * is posted to the LVGL thread, never run on this task. CDC only, as
 * MIX_ROUTE: nothing on the companion allow-list changes the desk. */
__attribute__((noinline)) static bool verb_mix_set(const char *cmd, void (*cdc_reply)(const char *text))
{
    {
        int id = -1, v = -1;
        const bool isMute = sscanf(cmd, "MIX_MUTE %d %d", &id, &v) == 2;
        const bool isVol  = !isMute && sscanf(cmd, "MIX_VOL %d %d", &id, &v) == 2;
        const bool isOMut = !isMute && !isVol && sscanf(cmd, "MIX_OUT_MUTE %d %d", &id, &v) == 2;
        const bool isOVol = !isMute && !isVol && !isOMut && sscanf(cmd, "MIX_OUT_VOL %d %d", &id, &v) == 2;
        const bool named  = strncmp(cmd, "MIX_MUTE", 8) == 0 || strncmp(cmd, "MIX_VOL", 7) == 0 ||
                            strncmp(cmd, "MIX_OUT_MUTE", 12) == 0 || strncmp(cmd, "MIX_OUT_VOL", 11) == 0;
        if (isMute || isVol || isOMut || isOVol || named) {
            auto& mx = getMixerEngine();
            const bool chOk  = id >= 0 && id < mx.maxChannels() && mx.isChannelActive((uint8_t)id);
            const bool outOk = id >= 0 && id < mx.numOutputs();
            const bool flagOk = v == 0 || v == 1;
            const bool pctOk  = v >= 0 && v <= 100;
            const char* err = nullptr;
            if      (isMute) { if (!chOk || !flagOk)  err = "ERR MIX_MUTE ch 0|1\r\n"; }
            else if (isVol)  { if (!chOk || !pctOk)   err = "ERR MIX_VOL ch pct(0..100)\r\n"; }
            else if (isOMut) { if (!outOk || !flagOk) err = "ERR MIX_OUT_MUTE out 0|1\r\n"; }
            else if (isOVol) { if (!outOk || !pctOk)  err = "ERR MIX_OUT_VOL out pct(0..100)\r\n"; }
            else err = "ERR MIX_MUTE ch 0|1 | MIX_VOL ch pct | MIX_OUT_MUTE out 0|1 | MIX_OUT_VOL out pct\r\n";
            if (err) { cdc_reply(err); return true; }
            const uint8_t i = (uint8_t)id;
            if      (isMute) mx.setChannelMute(i, v == 1);
            else if (isVol)  mx.setChannelVolume(i, (float)v / 100.0f);
            else if (isOMut) mx.setOutputMute(i, v == 1);
            else             mx.setOutputVolume(i, (float)v / 100.0f);
            cdc_reply("OK\r\n");
            lv_async_call_locked([](void*) { getMixerEngine().notifyStateChanged(); }, nullptr);
            return true;
        }
    }
    return false;
}
#endif

/* In the order hil_control_handle_cdc() tried them. */
bool mixer_verbs_handle(const char *cmd, void (*reply)(const char *text))
{
    if (verb_outvol(cmd, reply)
        || verb_speakers(cmd, reply)
        || verb_mix_eq(cmd, reply)) return true;
#ifdef HIL_HAS_MIXER
    if (verb_mix_lvl(cmd, reply)
        || verb_mix_preset(cmd, reply)
        || verb_input_mon(cmd, reply)
        || verb_mix_route(cmd, reply)
        || verb_mix_solo(cmd, reply)
        || verb_mix_sc(cmd, reply)
        || verb_mix_set(cmd, reply)) return true;
#endif
    return false;
}
