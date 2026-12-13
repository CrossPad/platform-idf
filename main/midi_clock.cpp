#include "midi_clock.h"

#include "crosspad/midi/MidiClock.hpp"
#include "crosspad/sequencer/MetronomeNode.hpp"
#include "crosspad/event/IEventBus.hpp"
#include "crosspad/transport/Transport.hpp"
#include "crosspad/protocol/SysExProtocol.h"
#include "crosspad/protocol/Stm32MessageHandler.hpp"
#include "lv_async_safe.h"
#include "lvgl.h"
#include "CrosspadPlatform.hpp"
#include "crosspad/settings/CrosspadSettings.hpp"
#include "EspBleMidi.hpp"

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <new>

static const char *TAG = "MidiClock";

namespace {

using crosspad::MidiClock;

constexpr uint8_t kClock    = 0xF8;
constexpr uint8_t kStart    = 0xFA;
constexpr uint8_t kContinue = 0xFB;
constexpr uint8_t kStop     = 0xFC;

constexpr uint16_t kTransportTempoMin10 = (uint16_t)(crosspad::kTransportTempoMin * 10);
constexpr uint16_t kTransportTempoMax10 = (uint16_t)(crosspad::kTransportTempoMax * 10);

/* While the host drives, the timer only watches for its silence. */
constexpr int64_t kPollUs = 20000;

alignas(MidiClock) unsigned char s_storage[sizeof(MidiClock)];
MidiClock *s_clock = nullptr;
portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
esp_timer_handle_t s_timer = nullptr;
int64_t s_lastHostReminderUs = 0; // uartLoop only

/* Changes alone would leave a subscriber that arrives while the host already
 * drives (the Sampler opened mid-song) without the state: repeat it once a
 * second while the host is the source. */
constexpr int64_t kHostReminderUs = 1000000;

/* The metronome follows the host tempo when it is this far off. Below the
 * published 0.05 BPM: the click runs on its own sample clock between host
 * ticks, and every 0.01 BPM is ~110 ppm of drift at 90 BPM. */
constexpr float kMetronomeDeltaBpm = 0.02f;

/* Two CrossPads, one on the other's STM port (CROSSPAD_CMD_PEER_TRANSPORT):
 * the leader, on its own clock, says so once a second through its STM, which
 * hands the frame to the device it hosts; the follower, whose host clock that
 * is, sends its tempo edits and PLAY/STOP back to it while the announcements
 * keep coming. */
constexpr int64_t kLeaderEveryUs = 1000000;
constexpr int64_t kLeaderLostUs  = 2500000;
int64_t s_lastLeaderUs = 0;                     // esp_timer task only
std::atomic<int64_t> s_leaderSeenUs{0};         // 0 = no leader
/* Requests waiting for the uartLoop, the only USB MIDI writer: the last tempo
 * asked for (BPM x 10, 0 = none) and the last PLAY/STOP. */
std::atomic<uint16_t> s_reqTempo10{0};
std::atomic<uint8_t>  s_reqTransport{0};        // CROSSPAD_PEER_PLAY / _STOP + 1, 0 = none

/* Every clock byte leaves here: BLE when a peer is connected and the router
 * forwards MIDI to it, the STM always (its own routing decides USB / TRS).
 * Both calls queue and return. */
void fan_out(uint8_t b, int64_t atUs)
{
    /* Only with a peer: without one every tick would count as a BLE drop and
     * bury the drops that mean something. */
    auto *cfg = crosspad::CrosspadSettings::getInstance();
    auto &ble = crosspad::getEspBleMidi();
    if ((!cfg || cfg->esp32Routing.Midi2BLE) && ble.isConnected()) ble.sendRealTime(b, atUs);
    crosspad::getStm32Transport().send(&b, 1);
}

void peer_frame(uint8_t *f, uint8_t what, uint16_t value)
{
    f[0] = CROSSPAD_SYSEX_START;
    f[1] = CROSSPAD_SYSEX_MANUFACTURER;
    f[2] = CROSSPAD_CMD_PEER_TRANSPORT;
    f[3] = what;
    f[4] = (uint8_t)((value >> 7) & 0x7F);
    f[5] = (uint8_t)(value & 0x7F);
    f[6] = CROSSPAD_SYSEX_END;
}

/* transport's request sink (any task, mostly LVGL): queued for the uartLoop. */
void peer_request(crosspad::TransportRequest req, float bpm)
{
    if (req == crosspad::TransportRequest::Tempo)
        s_reqTempo10.store((uint16_t)std::lround(bpm * 10.0f), std::memory_order_relaxed);
    else
        s_reqTransport.store(req == crosspad::TransportRequest::Play ? CROSSPAD_PEER_PLAY + 1
                                                                     : CROSSPAD_PEER_STOP + 1,
                             std::memory_order_relaxed);
}

/* esp_timer task: the leader's announcement, and the follower forgetting a
 * leader that went quiet (unplugged, or following a host of its own now). */
void peer_poll(bool internal, int64_t now)
{
    if (internal && now - s_lastLeaderUs >= kLeaderEveryUs) {
        s_lastLeaderUs = now;
        uint8_t f[7];
        peer_frame(f, CROSSPAD_PEER_LEADER, (uint16_t)std::lround(::getMetronome().bpm() * 10.0f));
        crosspad::getStm32Transport().send(f, sizeof f);
    }
    const int64_t seen = s_leaderSeenUs.load(std::memory_order_relaxed);
    if (seen && now - seen > kLeaderLostUs) {
        s_leaderSeenUs.store(0, std::memory_order_relaxed);
        crosspad::transportSetRequestSink(nullptr);
        ESP_LOGI(TAG, "leader CrossPad gone: tempo edits refused again");
    }
}

/* The leader commits a follower's tempo once its edit has rested this long,
 * as the transport bar commits a local edit when it ends: every commit
 * re-measures and saves an open song, and stops one that is playing. */
constexpr uint32_t kTempoCommitMs = 600;
lv_timer_t *s_tempoCommit = nullptr;   // LVGL thread only

void commit_tempo(lv_timer_t *t)
{
    lv_timer_delete(t);
    s_tempoCommit = nullptr;
    crosspad::transportCommitTempo();
}

/* The leader, on the LVGL thread: what the follower asked for. value is
 * BPM x 10 for a tempo, else the CROSSPAD_PEER_* code. */
void apply_tempo(void *v)
{
    crosspad::transportSetTempo((float)(uintptr_t)v / 10.0f);
    if (s_tempoCommit) lv_timer_reset(s_tempoCommit);
    else s_tempoCommit = lv_timer_create(commit_tempo, kTempoCommitMs, nullptr);
}
void apply_play(void *)
{
    if (crosspad::transportState() == crosspad::TransportState::Stopped) crosspad::transportPlay();
}
void apply_stop(void *)
{
    if (crosspad::transportState() != crosspad::TransportState::Stopped) crosspad::transportStop();
}

/* uartLoop: a peer frame from the USB host (the leader's announcement) or
 * from the STM (the follower's request, from the device it hosts). */
void on_peer(uint8_t what, uint16_t value)
{
    if (what == CROSSPAD_PEER_LEADER) {
        if (!s_leaderSeenUs.exchange(esp_timer_get_time(), std::memory_order_relaxed)) {
            crosspad::transportSetRequestSink(peer_request);
            ESP_LOGI(TAG, "following a CrossPad at %.1f BPM: tempo and PLAY/STOP go to it", value / 10.0);
        }
        return;
    }
    bool internal;
    portENTER_CRITICAL(&s_lock);
    internal = s_clock->source() == MidiClock::Source::Internal;
    portEXIT_CRITICAL(&s_lock);
    if (!internal) return;   /* following a clock itself: nothing to change here */
    if (what == CROSSPAD_PEER_TEMPO) {
        if (value >= kTransportTempoMin10 && value <= kTransportTempoMax10)
            lv_async_call_locked(apply_tempo, (void *)(uintptr_t)value);
    } else {
        lv_async_call_locked(what == CROSSPAD_PEER_PLAY ? apply_play : apply_stop, nullptr);
    }
}

void publish()
{
    float bpm = 0.0f;
    MidiClock::Source src{};
    bool changed;
    portENTER_CRITICAL(&s_lock);
    changed = s_clock->takeTempoChange(bpm, src);
    portEXIT_CRITICAL(&s_lock);
    if (!changed) return;
    /* The transport bar's BPM refuses an edit while the host sets the tempo. */
    crosspad::transportSetTempoFromHost(src == MidiClock::Source::Host);
    crosspad::getEventBus().postTempoChanged(
        bpm, src == MidiClock::Source::Host ? crosspad::EventSource::MidiInput
                                            : crosspad::EventSource::System);
}

void arm(int64_t dueUs, int64_t nowUs)
{
    int64_t wait = dueUs - nowUs;
    if (wait < 50) wait = 50;
    if (wait > kPollUs) wait = kPollUs;
    esp_timer_start_once(s_timer, (uint64_t)wait);
}

/* esp_timer task: the internal generator and the host timeout. */
void on_timer(void *)
{
    const int64_t now = esp_timer_get_time();
    auto &met = ::getMetronome();
    const float metBpm = met.bpm();
    bool internal, sendTick = false;
    int64_t next;

    portENTER_CRITICAL(&s_lock);
    s_clock->poll(now);
    internal = s_clock->source() == MidiClock::Source::Internal;
    if (internal) {
        s_clock->setBpm(metBpm, now);          // the metronome holds the manual tempo
        if (s_clock->nextTickDue() <= now) {
            s_clock->internalTickSent(now);
            sendTick = true;
        }
        next = s_clock->nextTickDue();
    } else {
        next = now + kPollUs;
    }
    portEXIT_CRITICAL(&s_lock);

    if (sendTick) fan_out(kClock, now);
    peer_poll(internal, now);
    publish();
    arm(next, esp_timer_get_time());
}

/* The click started or stopped (the caller's task: the Sampler, the
 * sequencer). On the internal source Start and tick 0 go out now, on the
 * click's first beat, and the generator counts from here; while the host
 * drives, its own FA/FC were already forwarded. */
void on_click_transport(bool running, void *)
{
    const int64_t now = esp_timer_get_time();
    bool internal;
    int64_t next = now;
    portENTER_CRITICAL(&s_lock);
    internal = s_clock->source() == MidiClock::Source::Internal;
    if (internal) {
        if (running) {
            s_clock->internalStart(now);
            s_clock->internalTickSent(now);
        } else {
            s_clock->internalStop(now);
        }
        next = s_clock->nextTickDue();
    }
    portEXIT_CRITICAL(&s_lock);
    if (!internal) return;
    fan_out(running ? kStart : kStop, now);
    if (!running) return;
    fan_out(kClock, now);
    esp_timer_stop(s_timer);
    arm(next, esp_timer_get_time());
}

} // namespace

extern "C" void midi_clock_init(void)
{
    const int64_t now = esp_timer_get_time();
    s_clock = new (s_storage) MidiClock(::getMetronome().bpm(), now);
    const esp_timer_create_args_t args = {
        .callback = on_timer,
        .arg = nullptr,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "midi_clock",
        .skip_unhandled_events = true,
    };
    if (esp_timer_create(&args, &s_timer) != ESP_OK) {
        ESP_LOGE(TAG, "timer not created — no internal clock");
        return;
    }
    ::getMetronome().setTransportHook(on_click_transport, nullptr);
    crosspad::getStm32MessageHandler().setPeerTransportCallback(on_peer);
    arm(now + 1000, now);
    ESP_LOGI(TAG, "MIDI clock up at %.1f BPM", ::getMetronome().bpm());
}

extern "C" void midi_clock_host_tick(void)
{
    if (!s_clock) return;
    const int64_t now = esp_timer_get_time();
    float bpm;
    portENTER_CRITICAL(&s_lock);
    s_clock->hostTick(now);
    s_clock->tickForwarded();
    bpm = s_clock->bpm();
    portEXIT_CRITICAL(&s_lock);
    fan_out(kClock, now);
    /* Re-asserted every tick: a manual edit made while the host drives lasts
     * one tick at most. */
    auto &met = ::getMetronome();
    if (std::fabs(met.bpm() - bpm) > kMetronomeDeltaBpm) met.setBpm(bpm);
    publish();
    if (now - s_lastHostReminderUs >= kHostReminderUs) {
        s_lastHostReminderUs = now;
        crosspad::getEventBus().postTempoChanged(bpm, crosspad::EventSource::MidiInput);
    }
}

static void host_transport(uint8_t status, void (MidiClock::*op)(int64_t))
{
    if (!s_clock) return;
    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_lock);
    (s_clock->*op)(now);
    portEXIT_CRITICAL(&s_lock);
    fan_out(status, now);
    auto &met = ::getMetronome();
    if (status == kStart)         met.start();
    else if (status == kContinue) met.resume();
    else                          met.stop();
    publish();
    /* A leading CrossPad's PLAY/STOP starts and stops what plays here too;
     * a DAW's moves only the click, as before. */
    if (s_leaderSeenUs.load(std::memory_order_relaxed))
        lv_async_call_locked(status == kStop ? apply_stop : apply_play, nullptr);
}

extern "C" void midi_clock_peer_pump(void (*send)(const uint8_t *frame, size_t len))
{
    uint8_t f[7];
    const uint8_t t = s_reqTransport.exchange(0, std::memory_order_relaxed);
    const uint16_t tempo10 = s_reqTempo10.exchange(0, std::memory_order_relaxed);
    if (tempo10) {
        peer_frame(f, CROSSPAD_PEER_TEMPO, tempo10);
        send(f, sizeof f);
    }
    if (t) {
        peer_frame(f, (uint8_t)(t - 1), 0);
        send(f, sizeof f);
    }
}

extern "C" void midi_clock_host_start(void)    { host_transport(kStart, &MidiClock::hostStart); }
extern "C" void midi_clock_host_continue(void) { host_transport(kContinue, &MidiClock::hostContinue); }
extern "C" void midi_clock_host_stop(void)     { host_transport(kStop, &MidiClock::hostStop); }

extern "C" int midi_clock_status(char *buf, size_t len, bool reset_stats)
{
    if (!s_clock) return snprintf(buf, len, "CLOCK: src=- bpm=0 running=0\r\n");
    const bool leader = s_leaderSeenUs.load(std::memory_order_relaxed) != 0;
    /* Scalars only: this runs on the 5 kB main task, and the clock object
     * carries a 97-slot tick window. */
    portENTER_CRITICAL(&s_lock);
    const bool     host     = s_clock->source() == MidiClock::Source::Host;
    const float    bpm      = s_clock->bpm();
    const bool     running  = s_clock->running();
    const uint32_t ticksIn  = s_clock->ticksIn();
    const uint32_t ticksOut = s_clock->ticksOut();
    const int32_t  gap      = s_clock->lastGapUs();
    const int32_t  jitter   = s_clock->maxJitterUs();
    const int32_t  late     = s_clock->maxLateUs();
    const uint32_t restarts = s_clock->restarts();
    if (reset_stats) s_clock->resetStats();
    portEXIT_CRITICAL(&s_lock);
    return snprintf(buf, len,
                    "CLOCK: src=%s bpm=%.2f running=%d ticks_in=%u ticks_out=%u "
                    "last_gap_us=%d max_jitter_us=%d max_late_us=%d restarts=%u peer_leader=%d\r\n",
                    host ? "host" : "int", (double)bpm, running ? 1 : 0,
                    (unsigned)ticksIn, (unsigned)ticksOut, (int)gap, (int)jitter, (int)late,
                    (unsigned)restarts, leader ? 1 : 0);
}
