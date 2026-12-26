// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

/* Everything Beat Flow does with the card, on a task of its own: the lists
 * (kits, Pitch Play's instruments, the Slicer's kits, takes, beats), the
 * sounds read into the stores and banks of Studio's engines (StudioKit.hpp,
 * StudioSampler.hpp), the sample's cuts, a beat saved and opened, the export.
 * The screen asks (latest wins per kind) and reads a snapshot; it never waits
 * for the card.
 *
 * The worker is the only one that changes what the engines play: a pad at a
 * time, and a head goes back once no voice reads it (sweep()).
 *
 * What is edited is a sequence's own (Look): its pads' and slices' EDIT, its
 * FX. What two of them have the same is one file and one head. */

#include "beatflow/BeatFile.hpp"
#include "beatflow/BeatPlayer.hpp"
#include "beatflow/Chop.hpp"
#include "beatflow/Export.hpp"
#include "beatflow/MicClean.hpp"
#include "beatflow/SampleTone.hpp"
#include "beatflow/StudioKit.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace beatflow {

struct ListEntry {
    std::string path;   ///< kit.json (logical), a WAV or a beat's folder (full)
    std::string name;
    bool dir = false;   ///< a folder (View::folderEntries)
};

/// A list with one copy in memory, the worker's and the screen's: a change makes a new one.
class SharedList {
public:
    using List = std::vector<ListEntry>;
    const List& all() const { return *list_; }
    size_t size() const { return list_->size(); }
    bool empty() const { return list_->empty(); }
    const ListEntry& operator[](size_t i) const { return (*list_)[i]; }
    List::const_iterator begin() const { return list_->begin(); }
    List::const_iterator end() const { return list_->end(); }
    void set(List&& l) {
        l.shrink_to_fit();
        list_ = std::make_shared<const List>(std::move(l));
    }

private:
    std::shared_ptr<const List> list_ = std::make_shared<const List>();
};

#if !defined(ESP_PLATFORM)
inline uint32_t hostPsramFree = 8u * 1024 * 1024;   ///< a test's PSRAM: what is said to be free
#endif

class Worker {
public:
    /// Starts the task; @p player is the live one the sets go to.
    bool start(BeatPlayer& player);

    /// A pass of the live voices' streaming, where no audio_bg makes it (a host).
    static void stream();

    // ── requests (the LVGL thread) ───────────────────────────────────────
    void scanLists();
    void loadKit(int index);
    /// A folder's folders and WAVs, to View::folderEntries; "" is where to start: the places sounds are in.
    void browse(const std::string& folder);
    /// A sound of its own on drum pad @p pad, none with an empty @p path; @p take: just recorded, so trimmed;
    /// @p mic: from the built-in mics, so cleaned first (MicClean).
    void loadPad(uint8_t pad, const std::string& path, bool take, bool mic = false);
    /// Pad @p pad's sound in sequence @p seq as @p edit has it from now on; a new sound on the pad starts without one.
    void editPad(uint8_t seq, uint8_t pad, uint32_t rev, const PadEdit& edit);   ///< @p rev: the padRev it was made over; dropped when the pad has another sound by then
    /// The same for slice @p slice; @p rev: the cutsRev it was made over.
    void editSlice(uint8_t seq, uint8_t slice, uint32_t rev, const SliceEdit& edit);
    /// What a pad of @p track (drums, slices) is made of, to View::padSound.
    void inspect(uint8_t seq, uint8_t track, uint8_t pad);
    /// Sequence @p to (made or copied over) sounds as @p from from now on, at once, and has its own from there.
    void copySound(uint8_t from, uint8_t to);
    /// A new beat: sequence A sounds as @p seq did, the others are gone.
    void keepSound(uint8_t seq);
    /// SLICER's sample through @p tone from now on in @p seq, all of it; the slices' own FX are over.
    void setTone(uint8_t seq, const Tone& tone);
    /// Slices through FX of their own from now on, a bit of @p which each; @p rev: the cutsRev they were made over.
    void setSliceTones(uint8_t seq, uint16_t which, uint32_t rev, const Tone (&tones)[kPads]);
    /// Only slice @p slice of @p seq, its first two seconds, to hear it (View::trial); the rest as it is.
    void tryTone(uint8_t seq, const Tone& tone, uint8_t slice);
    /// The slice tried as the others again.
    void endTrial();
    /// @p track: kBass (from View::basses) or kPitch (from View::pitches).
    void loadInstrument(uint8_t track, int index);
    /// A WAV played as notes on @p track: its pitch is heard out of it, and it joins the track's list.
    /// @p take: just recorded, its silence goes; @p mic: by the built-in mics, cleaned first.
    void loadNotes(uint8_t track, const std::string& path, bool take = false, bool mic = false);
    /// A WAV, or a Slicer kit's kit.json with the cuts it was saved with.
    /// @p mic: a take from the built-in mics, cleaned first.
    void loadSample(const std::string& path, bool mic = false);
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
    /// MIX → FREEZE: @p track of sequence @p seq to audio; the result comes
    /// back in View::frozen (the screen hands it to the engine).
    void freeze(uint8_t track, uint8_t seq, const BeatMeta& meta);
    /// A freeze the engine no longer holds: its memory back.
    void releaseFrozen(const FrozenAudio* f);

    // ── what the screen reads ────────────────────────────────────────────
    struct View {
        uint32_t rev = 0;               ///< moves with every change below
        uint32_t listsRev = 0;          ///< moves when the lists do
        bool     listsReady = false;
        SharedList kits, basses, pitches, samples, beats;
        uint32_t browseRev = 0;         ///< moves with every folder read
        std::string browsed;            ///< the one asked for
        SharedList folderEntries;
        int      kit = -1, bass = -1, pitch = -1;
        std::string kitName, sampleName;
        uint16_t ownPads = 0;           ///< pads with a sound over the kit's
        std::string padName[kPads];     ///< what they are called
        uint32_t padsRev = 0;           ///< moves with every one of them
        uint32_t padRev[kPads] = {};    ///< moves when a pad has another sound: its edit is over
        struct {
            uint8_t  track = 0;
            int      pad = -1;          ///< whose
            uint32_t rev = 0;           ///< its padRev then, a slice's sliceRev
            uint8_t  seq = 0;
            uint32_t frames = 0, rate = 44100;   ///< of the file (of the slice), 0: nothing to cut
            PadEdit  own;               ///< as it comes, every field said
            uint8_t  wave[152] = {};
        } padSound;
        bool     hasSample = false;
        float    sampleSeconds = 0;
        ChopMode chopMode = ChopMode::Equal16;
        Slices   slices;
        uint32_t cutsRev = 0;           ///< moves with new cuts: the slices' edits are over
        uint32_t sliceRev = 0;          ///< ... and when what is in them changes
        uint32_t sampleRev = 0;         ///< moves with another sample, or none
        struct Look {
            Tone     tone;              ///< what it is rendered through
            SliceTones sliceTones;      ///< ... and the slices with their own
            uint8_t  wave[152] = {};
        } look[kSeqs];                  ///< in each sequence
        struct { int slice = -1; uint8_t seq = 0; Tone tone; uint32_t rev = 0; } trial;   ///< tryTone()'s, ready to be heard
        uint32_t sampleFrames = 0;
        std::string busy;               ///< what it is doing now ("" idle)
        uint8_t  progress = 0;          ///< percent, while busy with a long job
        std::string message;            ///< the last result, for a moment on screen
        uint32_t messageRev = 0;
        uint32_t psramFree = 0;
        // A beat opened: the screen hands it to the engine and takes its meta.
        uint32_t openedRev = 0;
        std::shared_ptr<const BeatData> opened;   ///< the screen gives it back (beatTaken())
        std::shared_ptr<const BeatMeta> openedMeta;
        std::string folder;             ///< where the beat was last saved or opened from
        uint32_t saveRev = 0;           ///< moves when a save is over
        bool     saveOk = false;        ///< ... and whether it went through
        uint32_t frozenRev = 0;         ///< moves with every freeze rendered
        const FrozenAudio* frozen = nullptr;   ///< the last one rendered
    };
    /// The engine has read the beat opened as @p rev: its memory back.
    void beatTaken(uint32_t rev);
    /// A copy, when it moved past @p rev; false otherwise.
    bool view(uint32_t rev, View& out);

private:
    static void taskEntry(void* self);
    void run();
    void post(uint32_t bit);
    // jobs
    void doScan();
    void doBoot();
    void doBrowse(const std::string& folder);
    bool doLoadKit(int index);
    bool doLoadInstrument(uint8_t track, int index, const char* note = "");
    crosspad::SampleBank* buildBank(const std::string& path, crosspad::InstrumentParams& params, std::string& why);
    int noteFile(uint8_t track, const std::string& path);
    void doLoadNotes(uint8_t track, const std::string& path, bool mic = false);
    bool doLoadSample(const std::string& path, const Slices* cuts, ChopMode mode);
    void doRechop(ChopMode mode);
    void doMoveCut(int slice, int32_t frames);
    void doSetCuts(const Slices& cuts);
    struct PadJob { uint8_t pad; std::string path; bool take, mic; };
    std::string cleanMic(const std::string& path);
    std::string noteTake(const std::string& take, bool mic);
    bool doLoadPad(const PadJob& job, const std::string& name, bool keepEdit = false);
    void doEmptyPad(uint8_t pad);
    void doInspect(uint8_t seq, uint8_t track, uint8_t pad);
    bool rebuildSlice(uint8_t seq, uint8_t slice);
    void doEditSlice(uint8_t seq, uint8_t slice, const SliceEdit& edit);
    bool doTone(uint8_t seq, const Tone& tone, std::string& why);
    void doToneAll(uint8_t seq, const Tone& tone);
    void doSliceTones(uint8_t seq, uint16_t which, const Tone (&tones)[kPads]);
    void doTry(uint8_t seq, const Tone& tone, uint8_t slice);
    void doEndTrial();
    void newSound(uint8_t pad);
    bool rebuildPad(uint8_t seq, uint8_t pad);
    void cleanEdits();
    void doClearSample();
    void doSave(const BeatMeta& meta, bool quiet);
    void doOpen(const std::string& folder);
    void doExport(const BeatMeta& meta, uint8_t seq);
    void doFreeze(const BeatMeta& meta, uint8_t track, uint8_t seq);
    void doRelease();
    // sounds
    void setPad(uint8_t seq, uint8_t track, uint8_t pad, const crosspad::KitPad& next);
    void setPads(uint8_t track, uint8_t pad, const crosspad::KitPad& next);
    void makeRoom(uint8_t track);
    void sweep();
    void setBank(uint8_t track, crosspad::SampleBank* bank, const crosspad::InstrumentParams& p);
    bool publishSlices();
    void dropSample();
    bool readPeaks(const WavFile& f, Peaks& out, uint32_t hop, uint32_t start = 0, uint32_t end = 0);
    float peakOf(const WavFile& f, uint32_t start, uint32_t end);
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
    uint8_t  reqInspect_ = 0, reqInspectTrack_ = 0, reqInspectSeq_ = 0;
    /// What is asked of a sequence's sound; there only while something is.
    struct SeqReq {
        PadEdit    edit[kPads];
        uint32_t   editRev[kPads] = {};
        SliceEdit  slice[kPads];
        uint32_t   sliceRev[kPads] = {};
        uint16_t   edited = 0, sliced = 0, toned = 0;   ///< pads, slices, slices with FX of their own
        bool       toneAll = false;
        Tone       tone, sliceTone[kPads];
        uint32_t   tonedRev = 0;
    };
    std::unique_ptr<SeqReq> req_[kSeqs];
    SeqReq* reqOf(uint8_t seq);
    /// copySound() and keepSound() (to: kSeqs), in their order.
    struct Copy { uint8_t from, to; };
    std::vector<Copy> reqCopies_;
    Tone     reqTryTone_;
    uint8_t  reqTrySeq_ = 0;
    int      reqTry_ = -1;              ///< the slice to try, -1: the trial is over
    std::string reqSample_, reqFolder_, reqBrowse_, reqNotes_[2];
    bool reqSampleMic_ = false, reqNoteTake_[2] = {}, reqNoteMic_[2] = {};
    const char* micNote_ = "";         ///< said after the last take's name
    std::unique_ptr<MicRoom> room_;     ///< the mics' noise, for a take with no quiet in it
    float roomGainDb_ = 0;              ///< and the gain it was heard at
    BeatMeta reqMeta_;
    bool     reqQuiet_ = false;
    uint8_t  reqSeq_ = 0;
    uint8_t  reqFreezeTrack_ = 0, reqFreezeSeq_ = 0;
    static constexpr int kMaxRetired = 8;
    const FrozenAudio* retired_[kMaxRetired] = {};
    // Sounds (the worker's own; the engines read the stores and the banks).
    CardSource src_;
    crosspad::SampleStore stores_[2];        ///< the drums' heads, the slices'
    TrackSounds sounds_[kTracks];            ///< what every track plays, as an export takes it
    bool      dirty_ = false;                ///< a head waits for its last voice to end
    /// A drum pad with a sound of its own: what of which file.
    struct OwnPad { WavFile file; uint32_t start = 0, end = 0; float gain = 1.0f; };
    std::unique_ptr<OwnPad> own_[kPads];
    bool composePad(uint8_t seq, uint8_t pad, const OwnPad* own, const PadEdit& edit, crosspad::KitPad& out);
    std::unique_ptr<crosspad::TakeSpec> spec_;   ///< the kit, for a pad of it built again
    std::string short_;                      ///< what the memory was too short for, said with the next done()
    std::vector<std::string> fxOld_;         ///< rendered copies no longer wanted
    uint32_t  fxCount_ = 0;
    /// Rendered copies, let go of with the last sequence that plays them.
    struct Files {
        Worker& w;
        std::vector<std::string> path;
        explicit Files(Worker& owner) : w(owner) {}
        ~Files() { for (const std::string& p : path) w.letGo(p); }
    };
    /// The part of a slice that plays: a copy with its filters and reverse, its peak.
    struct SlicePart : Files {
        using Files::Files;
        std::string from;                    ///< the file it is cut from
        uint32_t start = 0, end = 0;
        crosspad::SampleFx fx;
        float peak = -1;                     ///< of the source, -1: not looked for
    };
    /// Frames of the sample through FX, a slice's or all of them.
    struct Toned : Files {
        using Files::Files;
        WavFile file;
        Tone made;
        uint32_t start = 0, len = 0;
        std::string saved;                   ///< the same file in a beat's folder, once it is there
    };
    /// A sequence's: its pads edited, SLICER's cuts edited, its sample through FX.
    struct Look {
        PadEdit    edits[kPads];
        std::shared_ptr<Files> copies[kPads];
        uint16_t   stale = 0;                ///< pads that could not be built as edited
        SliceEdit  sliceEdits[kPads];
        std::shared_ptr<SlicePart> parts[kPads];
        Tone       tone;
        std::shared_ptr<Toned> toned;        ///< the sample through it, played in its place
        SliceTones sliceTones;
        std::shared_ptr<Toned> sliceFiles[kPads];
    };
    std::unique_ptr<Look> looks_[kSeqs];     ///< the sequences there are; the first always
    Look& look(uint8_t seq) { return *looks_[looks_[seq] ? seq : 0]; }
    bool addLook(uint8_t seq, uint8_t from);
    void dropLooks();
    void doCopy(const Copy& c);
    struct { int slice = -1; uint8_t seq = 0; std::unique_ptr<WavFile> file; } trial_;
    bool trying(uint8_t seq, uint8_t slice) const { return trial_.file && trial_.slice == slice && trial_.seq == seq; }
    std::shared_ptr<Toned> renderedTone(const Tone& made, uint32_t start, uint32_t len, int slice, Peaks* peaks, std::string& why);
    bool sliceSource(uint8_t seq, uint8_t slice, WavFile& f, uint32_t& base);
    void showTones();
    void showWave(uint8_t seq, const Peaks& peaks);
    void sendsOf(uint8_t seq, uint8_t (&knob)[BeatPlayer::kSends]);
    const WavFile& played(uint8_t seq) { return look(seq).toned ? look(seq).toned->file : *sampleFile_; }
    bool composeSlice(uint8_t seq, uint8_t slice, crosspad::KitPad& out);
    std::string editFile();
    void letGo(const std::string& path);
    void useTone(uint8_t seq, std::shared_ptr<Toned> file, const Tone& tone);
    void fillLooks(ExportJob& job, const BeatMeta& meta);
    void dropTrial();
    void newCuts();
    static bool toneStep(void* self, uint8_t percent);
    ToneSource near_;                        ///< what a slice tried is made from
    void holdNear(uint32_t first, uint32_t end);
    void dropNear();
    bool trying_ = false;                    ///< the render under way is a trial's
    void doReloadSample(const std::string& folder, const BeatMeta& meta);
    std::string padFrom_[kPads];             ///< an own pad's file, once it is in the beat's folder
    std::unique_ptr<WavFile> sampleFile_;    ///< SLICER's; a Slicer kit's PITCH is in its rate
    Peaks     peaks_;
    std::string kitPath_, notePath_[2], sampleFrom_;
};

} // namespace beatflow
