// SPDX-License-Identifier: GPL-3.0-or-later
//
// The sound panel's side of the board (ISoundPanel). What goes to the host is
// the Mixer's USB bus, so the panel and the Mixer show the same sends: the
// app is the board's own channels, the effects bus's return and the nodes
// apps add (AppSoundBus). A take is a sum of its own beside the mixer -- the
// channels' blocks as they were rendered -- so recording changes no send and
// no desk, and costs nothing while nothing is recorded.

#include "SoundPanelPort.hpp"
#include "AppSoundBus.hpp"
#include "FxBusPort.hpp"
#include "IdfAudioModule.hpp"
#include "usb_audio_port.h"

#include <crosspad-mixer/AudioMixerEngine.hpp>
#include "crosspad/audio/ISoundPanel.hpp"
#include "crosspad/dsp/AudioKernels.hpp"
#include "crosspad/platform/PlatformServices.hpp"
#include "crosspad/sampletools/ISampleTools.hpp"

#include "esp_log.h"

#include <atomic>
#include <cstring>

/* main/usb_host_profile.cpp */
extern "C" bool sound_panel_host_mounted(void);
extern "C" bool sound_panel_card_on(void);
extern "C" bool sound_panel_card_set(bool on);
extern "C" const char* sound_panel_host_kind(void);

namespace crosspad {
namespace {

constexpr const char* TAG = "SoundPanel";
constexpr uint8_t kUsbBus = IdfAudioModule::CAPTURE_BUS;
constexpr int kSources = (int)SoundSource::Count;
/// What starts a take that waits for a sound: -40 dB, over the mics' noise.
constexpr float kSoundPeak = 0.01f;

AudioMixerEngine* s_mixer = nullptr;
uint8_t s_marker = kMixerInvalidChannelId;
uint16_t s_mask[kSources] = {};              // the mixer channels of each source
std::atomic<uint8_t> s_rec{1u << (int)SoundSource::App};
std::atomic<float> s_recLevel{1.0f};
std::atomic<bool> s_onSound{false}, s_waiting{false};
std::atomic<bool> s_listening{false};        // the take page is up
std::atomic<bool> s_take{false};             // a take startTake() opened
std::atomic<bool> s_mix{false};              // RecInput::Mix is selected, by this panel
bool s_hadInput = false;                     // what an app had selected before it
RecInput s_prevInput = RecInput::Mic;

#ifdef CROSSPAD_FW_KIT_ID
constexpr const char* kKit = CROSSPAD_FW_KIT_ID;
#else
constexpr const char* kKit = "full";
#endif

ISampleTools* tools() { return getPlatformServices().sampleTools; }
uint8_t bit(SoundSource s) { return (uint8_t)(1u << (int)s); }
float unit(float v) { return v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v; }

/// The recorder's input is the panel's while the page is up or its take is
/// open, and an app's again after.
void claim()
{
    ISampleTools* t = tools();
    if (!t || s_mix.load()) return;
    const bool had = t->listening();
    const RecInput prev = t->input();
    if (!t->selectInput(RecInput::Mix)) return;    // an app's take is open
    s_hadInput = had;
    s_prevInput = prev;
    s_mix.store(true);
}

void release()
{
    ISampleTools* t = tools();
    if (!t || !s_mix.load() || s_listening.load() || s_take.load()) return;
    s_mix.store(false);
    if (t->input() != RecInput::Mix) return;       // an app took it meanwhile
    if (s_hadInput) t->selectInput(s_prevInput);
    else            t->releaseInput();
}

class SoundPanel final : public ISoundPanel {
public:
    SoundCard soundCard() const override
    {
        if (!CROSSPAD_FW_AUDIO) return SoundCard::Unavailable;
        return sound_panel_card_on() ? SoundCard::On : SoundCard::Off;
    }
    bool setSoundCard(bool on) override { return sound_panel_card_set(on); }
    bool hostConnected() const override { return usb_audio_port_active() && sound_panel_host_mounted(); }
    const char* hostName() const override { return sound_panel_host_kind(); }

    bool hostSend(SoundSource s) const override
    {
        if (s == SoundSource::App) return sound_panel_app_to_host();
        if (s == SoundSource::Host) return false;
        for (uint8_t c = 0; c < kMixerMaxChannels; ++c)
            if ((s_mask[(int)s] & (1u << c)) && s_mixer->isRouteEnabled(c, kUsbBus)) return true;
        return false;
    }

    void setHostSend(SoundSource s, bool on) override
    {
        if (s >= SoundSource::Host) return;
        for (uint8_t c = 0; c < kMixerMaxChannels; ++c) {
            if (!(s_mask[(int)s] & (1u << c))) continue;
            if (on && s_mixer->getRouteVolume(c, kUsbBus) <= 0.0f) s_mixer->setRouteVolume(c, kUsbBus, 1.0f);
            s_mixer->setRouteEnabled(c, kUsbBus, on);
        }
        if (s == SoundSource::App) fx_bus_usb_changed();
        s_mixer->notifyStateChanged();
    }

    float hostSendLevel() const override { return unit(s_mixer->getOutputVolume(kUsbBus)); }
    void setHostSendLevel(float v) override
    {
        s_mixer->setOutputVolume(kUsbBus, unit(v));
        s_mixer->notifyStateChanged();
    }
    float hostLevel() const override { return unit(s_mixer->getChannelVolume(hostChannel())); }
    void setHostLevel(float v) override
    {
        s_mixer->setChannelVolume(hostChannel(), unit(v));
        s_mixer->notifyStateChanged();
    }

    bool recSource(SoundSource s) const override { return s_rec.load() & bit(s); }
    void setRecSource(SoundSource s, bool on) override
    {
        if (on) s_rec.fetch_or(bit(s));
        else    s_rec.fetch_and((uint8_t)~bit(s));
    }
    float recLevel() const override { return s_recLevel.load(); }
    void setRecLevel(float v) override { s_recLevel.store(unit(v)); }
    bool recOnSound() const override { return s_onSound.load(); }
    void setRecOnSound(bool on) override { s_onSound.store(on); }

    void listen(bool on) override
    {
        s_listening.store(on);
        if (on) claim();
        else    release();
    }

    bool startTake() override
    {
        ISampleTools* t = tools();
        if (!t || !s_rec.load() || s_take.load() || t->recStatus().recording) return false;
        claim();
        if (!s_mix.load()) return false;
        s_waiting.store(s_onSound.load());
        if (!t->startRecordingAs(std::strcmp(kKit, "full") == 0 ? "studio" : kKit)) {
            s_waiting.store(false);
            release();
            return false;
        }
        s_take.store(true);
        return true;
    }

    void stopTake() override
    {
        if (s_take.load()) tools()->stopRecording();   // sound_panel_poll() sees it end
    }

    bool takeOpen() const override { return s_take.load(); }
    bool waitingForSound() const override { return s_take.load() && s_waiting.load(); }

private:
    static uint8_t hostChannel()
    {
        for (uint8_t c = 0; c < kMixerMaxChannels; ++c)
            if (s_mask[(int)SoundSource::Host] & (1u << c)) return c;
        return kMixerInvalidChannelId;
    }
};

SoundPanel s_panel;

} // namespace

void sound_panel_init(AudioMixerEngine& mixer, const uint8_t (&chIn)[kInputSources], uint8_t chUsb, uint8_t chMarker)
{
    s_mixer = &mixer;
    s_marker = chMarker;
    auto mask = [](uint8_t ch) { return (uint16_t)(ch < kMixerMaxChannels ? 1u << ch : 0u); };
    s_mask[(int)SoundSource::Mic]  = mask(chIn[kInputMic]);
    s_mask[(int)SoundSource::Line] = mask(chIn[kInputLine12]);
    s_mask[(int)SoundSource::Host] = mask(chUsb);
    const uint16_t inputs = (uint16_t)(mask(chIn[kInputMic]) | mask(chIn[kInputLine12]) | mask(chIn[kInputLine34]) | mask(chUsb));
    for (uint8_t c = 0; c < kMixerMaxChannels; ++c) {
        if (!mixer.isChannelActive(c) || (inputs & (1u << c))) continue;
        const char* name = mixer.getChannelName(c);
        if (std::strcmp(name, "Click") == 0 || std::strcmp(name, "Preview") == 0) continue;
        s_mask[(int)SoundSource::App] |= (uint16_t)(1u << c);
    }
    getPlatformServices().soundPanel = &s_panel;
}

bool sound_panel_wants_input(int src)
{
    if (!s_mix.load(std::memory_order_relaxed)) return false;
    const uint8_t rec = s_rec.load(std::memory_order_relaxed);
    return (src == kInputMic && (rec & bit(SoundSource::Mic))) || (src == kInputLine12 && (rec & bit(SoundSource::Line)));
}

void sound_panel_poll()
{
    if (!s_take.load()) return;
    const RecStatus st = tools()->recStatus();
    if (st.recording) return;
    s_waiting.store(false);
    s_take.store(false);
    if (!st.error.empty()) ESP_LOGW(TAG, "take failed: %s", st.error.c_str());
    release();
}

bool sound_panel_app_to_host()
{
    return !s_mixer || s_marker >= kMixerMaxChannels || s_mixer->isRouteEnabled(s_marker, kUsbBus);
}

bool sound_panel_rt_wants_mix() { return s_mix.load(std::memory_order_relaxed); }

bool sound_panel_rt_mix(AudioMixerEngine& mixer, const AppSoundBus& app, float* out, uint32_t frames)
{
    const uint8_t rec = s_rec.load(std::memory_order_relaxed);
    uint16_t want = 0;
    for (int s = 0; s < kSources; ++s)
        if (rec & (1u << s)) want |= s_mask[s];
    uint8_t chs[kMixerMaxChannels];
    uint8_t n = 0;
    for (uint8_t c = 0; c < kMixerMaxChannels; ++c)
        if (want & (1u << c)) chs[n++] = c;
    mixer.renderTap(chs, n, out, frames);
    if (rec & bit(SoundSource::App)) {
        mixer.addFxTo(out, frames);
        app.addTo(out, 1.0f);
    }
    const float level = s_recLevel.load(std::memory_order_relaxed);
    if (level != 1.0f) dsp::scaleStereo(out, frames, level, level);
    if (!s_waiting.load(std::memory_order_relaxed)) return true;
    float pL = 0.0f, pR = 0.0f;
    dsp::peakStereo(out, frames, pL, pR);
    if (pL < kSoundPeak && pR < kSoundPeak) return false;
    s_waiting.store(false, std::memory_order_relaxed);
    return true;
}

} // namespace crosspad
