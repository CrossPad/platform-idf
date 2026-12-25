// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

/* Everything Beat Flow does with the card, on a task of its own: the lists
 * (kits, Pitch Play's instruments, the Slicer's kits, takes, beats), the sounds' heads read into PSRAM
 * and handed to the sampler (what comes after a head the voice streams, CardSound.hpp), the sample's cuts, a beat saved and opened, the
 * export. The screen asks (latest wins per kind) and reads a snapshot; it
 * never waits for the card.
 *
 * The worker is the only one that changes the sampler's sets: a set goes to
 * the render, and only once the render has taken the next one (or nothing)
 * is the memory under the old one freed. */

#include "beatflow/BeatFile.hpp"
#include "beatflow/BeatPlayer.hpp"
#include "beatflow/Chop.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace beatflow {

struct ListEntry {
    std::string path;   ///< kit.json (logical), a WAV or a beat's folder (full)
    std::string name;
};

class Worker {
public:
    /// Starts the task; @p player is the live one the sets go to.
    bool start(BeatPlayer& player);

    /// A pass of the live voices' streaming, where no audio_bg makes it (a host).
    static void stream();

    // ── requests (the LVGL thread) ───────────────────────────────────────
    void scanLists();
    void loadKit(int index);
    /// A sound of its own on drum pad @p pad, none with an empty @p path; @p take: just recorded, so trimmed.
    void loadPad(uint8_t pad, const std::string& path, bool take);
    /// @p track: kBass (from View::basses) or kPitch (from View::pitches).
    void loadInstrument(uint8_t track, int index);
    /// A WAV, or a Slicer kit's kit.json with the cuts it was saved with.
    void loadSample(const std::string& path);
    void rechop(ChopMode mode);
    void moveCut(int slice, int32_t frames);
    /// The cuts made by hand.
    void setCuts(const Slices& cuts);
    void clearSample();
    /// @p meta: what the screen owns (name, scale, root, levels); the rest is filled in.
    /// @p quiet: an autosave, which only speaks when it fails.
    void save(const BeatMeta& meta, bool quiet = false);
    void openBeat(const std::string& folder);
    void exportBeat(const BeatMeta& meta, uint8_t seq);
    /// MIX → ZAMROŹ: @p track of sequence @p seq to audio; the result comes
    /// back in View::frozen (the screen hands it to the engine).
    void freeze(uint8_t track, uint8_t seq, const PadMix (&pads)[kPads]);
    /// A freeze the engine no longer holds: its memory back.
    void releaseFrozen(const FrozenAudio* f);

    // ── what the screen reads ────────────────────────────────────────────
    struct View {
        uint32_t rev = 0;               ///< moves with every change below
        uint32_t listsRev = 0;          ///< moves when the lists do (copied only then)
        bool     listsReady = false;
        std::vector<ListEntry> kits, basses, pitches, samples, beats;
        int      kit = -1, bass = -1, pitch = -1;
        std::string kitName, sampleName;
        uint16_t ownPads = 0;           ///< pads with a sound over the kit's
        std::string padName[kPads];     ///< what they are called
        uint32_t padsRev = 0;           ///< moves with every one of them
        bool     hasSample = false;
        float    sampleSeconds = 0;
        ChopMode chopMode = ChopMode::Equal16;
        Slices   slices;
        uint8_t  wave[152] = {};
        uint32_t sampleFrames = 0;
        std::string busy;               ///< what it is doing now ("" idle)
        uint8_t  progress = 0;          ///< percent, while busy with a long job
        std::string message;            ///< the last result, for a moment on screen
        uint32_t messageRev = 0;
        uint32_t psramFree = 0;
        // A beat opened: the screen hands it to the engine and takes its meta.
        uint32_t openedRev = 0;
        const BeatData* opened = nullptr;
        BeatMeta openedMeta;
        std::string folder;             ///< where the beat was last saved or opened from
        uint32_t saveRev = 0;           ///< moves when a save is over
        bool     saveOk = false;        ///< ... and whether it went through
        uint32_t frozenRev = 0;         ///< moves with every freeze rendered
        const FrozenAudio* frozen = nullptr;   ///< the last one rendered
    };
    /// A copy, when it moved past @p rev; false otherwise.
    bool view(uint32_t rev, View& out);

private:
    static void taskEntry(void* self);
    void run();
    void post(uint32_t bit);
    // jobs
    void doScan();
    void doBoot();
    bool doLoadKit(int index);
    bool doLoadInstrument(uint8_t track, int index);
    bool doLoadSample(const std::string& path, const Slices* cuts, ChopMode mode);
    void doRechop(ChopMode mode);
    void doMoveCut(int slice, int32_t frames);
    void doSetCuts(const Slices& cuts);
    struct PadJob { uint8_t pad; std::string path; bool take; };
    bool doLoadPad(const PadJob& job, const std::string& name);
    void doEmptyPad(uint8_t pad);
    void publishDrums(int next);
    void doClearSample();
    void doSave(const BeatMeta& meta, bool quiet);
    void doOpen(const std::string& folder);
    void doExport(const BeatMeta& meta, uint8_t seq);
    void doFreeze(uint8_t track, uint8_t seq);
    void doRelease();
    // sets
    void detach(uint8_t track);
    void attach(uint8_t track, const SoundSet* set);
    void publishSlices();
    bool holdCuts(const Slices& cuts);
    void dropSample();
    bool readPeaks(const WavFile& f, Peaks& out, uint32_t hop);
    void setBusy(const char* what);
    void done(const std::string& message);
    void touch();

    BeatPlayer* player_ = nullptr;
    void* task_ = nullptr;
    void* lock_ = nullptr;
    View view_;
    // Requests (under lock_).
    uint32_t pending_ = 0;
    int      reqKit_ = -1, reqBass_ = -1, reqPitch_ = -1, reqSlice_ = 0;
    int32_t  reqCutFrames_ = 0;
    ChopMode reqChop_ = ChopMode::Equal16;
    Slices   reqCuts_;
    std::vector<PadJob> reqPads_;
    std::string reqSample_, reqFolder_;
    BeatMeta reqMeta_;
    bool     reqQuiet_ = false;
    uint8_t  reqSeq_ = 0;
    PadMix   reqMix_[kPads];
    uint8_t  reqFreezeTrack_ = 0, reqFreezeSeq_ = 0;
    static constexpr int kMaxRetired = 8;
    const FrozenAudio* retired_[kMaxRetired] = {};
    // Sounds (the worker's own).
    struct CardSound { WavFile file; SampleBuf buf; };   ///< buf.file is the one beside it
    std::unique_ptr<CardSound> drumBuf_[SoundSet::kSounds];
    SoundSet  drums_[2];                ///< the one the render has, and the next
    int       drumsAt_ = 0;
    std::string padFrom_[SoundSet::kSounds];   ///< an own pad's file, once it is in the beat's folder
    CardSound noteBuf_[2][SoundSet::kSounds];   ///< 808, PITCH
    SoundSet  notes_[2];
    std::unique_ptr<WavFile> sampleFile_;    ///< SLICER's
    uint32_t  sampleRate_ = 44100;           ///< what it is played as: a Slicer kit's PITCH is in it
    Peaks     peaks_;
    SampleBuf sampleBuf_;                    ///< all of it, when it is short
    std::vector<std::shared_ptr<SampleBuf>> cutHeads_, nextHeads_;   ///< else a head for every cut
    SoundSet  slices_[2];
    int       slicesAt_ = 0;
    std::string kitPath_, notePath_[2], sampleFrom_;
    BeatData* opened_ = nullptr;
};

} // namespace beatflow
