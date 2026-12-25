// SPDX-License-Identifier: GPL-3.0-or-later
#include "beatflow/Export.hpp"

#include "beatflow/BeatPlayer.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>

namespace beatflow {

namespace {
constexpr uint32_t kPiece = 512;   // frames a block

void put16(uint8_t* p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
void put32(uint8_t* p, uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i)); }

void wavHeader(uint8_t* h, uint32_t rate, uint32_t frames) {
    const uint32_t bytes = frames * 4;
    std::memcpy(h, "RIFF", 4);
    put32(h + 4, 36 + bytes);
    std::memcpy(h + 8, "WAVEfmt ", 8);
    put32(h + 16, 16);
    put16(h + 20, 1);
    put16(h + 22, 2);
    put32(h + 24, rate);
    put32(h + 28, rate * 4);
    put16(h + 32, 4);
    put16(h + 34, 16);
    std::memcpy(h + 36, "data", 4);
    put32(h + 40, bytes);
}
} // namespace

/// The music without its tail, a loop at a time as the engine counts it.
uint32_t musicFrames(const ExportJob& job) {
    const BeatData& b = *job.beat;
    const double spt = (double)job.rate * 60.0 / ((double)std::clamp(b.bpm, 40.0f, 240.0f) * kPpq);
    const uint64_t sptQ16 = (uint64_t)(spt * 65536.0);
    auto loop = [&](uint8_t s) { return (uint32_t)(((uint64_t)b.seqs[s].lengthTicks() * sptQ16) >> 16); };
    uint64_t frames = 0;
    if (b.chainLen) {
        for (int i = 0; i < b.chainLen; ++i) frames += (uint64_t)loop(b.chain[i].seq) * std::max<uint8_t>(1, b.chain[i].repeats);
    } else {
        frames = loop(job.seq < kSeqs ? job.seq : 0);
    }
    return (uint32_t)frames;
}

uint32_t exportFrames(const ExportJob& job) {
    if (!job.beat) return 0;
    return musicFrames(job) + job.rate;   // a second of tail
}

bool exportBeat(const ExportJob& job, const char* path, ExportProgress progress, void* ctx, std::string* why) {
    auto fail = [why](const char* w) { if (why) *why = w; return false; };
    if (!job.beat) return fail("nothing to export");
    std::unique_ptr<BeatEngine> engine(new (std::nothrow) BeatEngine());
    if (!engine) return fail("not enough memory to export");
    std::unique_ptr<BeatPlayer> player(new (std::nothrow) BeatPlayer(*engine));
    if (!player) return fail("not enough memory to export");
    player->setRate(job.rate);
    player->setClickEnabled(false);
    for (uint8_t p = 0; p < kPads; ++p) player->sampler().setPadMix(p, job.pads[p]);
    player->master().set(job.master);
    for (uint8_t t = 0; t < kTracks; ++t) {
        player->setLevel(t, job.level[t]);
        player->sampler().publish(t, job.sets[t]);
    }
    Cmd c;
    c.type = CmdType::Load;
    c.ptr = job.beat;
    engine->pushCmd(c);
    c = Cmd{};
    if (job.beat->chainLen) {
        c.type = CmdType::Chain;
        c.b = 1;
    } else {
        c.type = CmdType::Select;
        c.a = job.seq;
    }
    engine->pushCmd(c);
    c = Cmd{};
    c.type = CmdType::Metronome;
    c.b = 0;
    engine->pushCmd(c);
    c.type = CmdType::Play;
    engine->pushCmd(c);

    std::FILE* f = std::fopen(path, "wb");
    if (!f) return fail("cannot write the file");
    const uint32_t music = musicFrames(job);
    const uint32_t total = music + job.rate;
    uint8_t hdr[44];
    wavHeader(hdr, job.rate, total);
    bool ok = std::fwrite(hdr, 1, sizeof hdr, f) == sizeof hdr;
    float mix[kPiece * 2];
    int16_t pcm[kPiece * 2];
    uint8_t lastPct = 255;
    bool stopped = false;
    for (uint32_t done = 0; ok && done < total;) {
        /* A block ends where the music does: there the engine stops (a chain
         * would go round again) and the tail rings on. */
        if (done == music) {
            Cmd stop;
            stop.type = CmdType::Stop;
            engine->pushCmd(stop);
        }
        const uint32_t n = std::min(kPiece, (done < music ? music : total) - done);
        std::fill(mix, mix + n * 2, 0.0f);
        player->render(mix, n);
        for (uint32_t i = 0; i < n * 2; ++i) {
            const float x = std::clamp(mix[i], -1.0f, 1.0f);
            pcm[i] = (int16_t)(x * 32767.0f);
        }
        ok = std::fwrite(pcm, sizeof(int16_t), n * 2, f) == n * 2;
        done += n;
        const uint8_t pct = (uint8_t)((uint64_t)done * 100 / total);
        if (pct != lastPct) {
            lastPct = pct;
            if (progress && !progress(ctx, pct)) { stopped = true; break; }
        }
    }
    ok = std::fclose(f) == 0 && ok;
    if (stopped) {
        std::remove(path);
        return fail("stopped");
    }
    if (!ok) return fail("the card refused the file");
    return true;
}

bool renderFreeze(const ExportJob& job, uint8_t track, FrozenAudio& out, const Allocator& mem, std::string* why) {
    auto fail = [why](const char* w) { if (why) *why = w; return false; };
    if (!job.beat || track >= kTracks || job.seq >= kSeqs) return fail("nothing to freeze");
    std::unique_ptr<BeatEngine> engine(new (std::nothrow) BeatEngine());
    if (!engine) return fail("not enough memory to freeze");
    std::unique_ptr<BeatPlayer> player(new (std::nothrow) BeatPlayer(*engine));
    if (!player) return fail("not enough memory to freeze");
    player->setRate(job.rate);
    player->setClickEnabled(false);
    for (uint8_t p = 0; p < kPads; ++p) player->sampler().setPadMix(p, job.pads[p]);
    for (uint8_t t = 0; t < kTracks; ++t) player->setLevel(t, t == track ? 1.0f : 0.0f);
    player->sampler().publish(track, job.sets[track]);
    Cmd c;
    c.type = CmdType::Load;
    c.ptr = job.beat;
    engine->pushCmd(c);
    c = Cmd{};
    c.type = CmdType::Select;
    c.a = job.seq;
    engine->pushCmd(c);
    c = Cmd{};
    c.type = CmdType::Metronome;
    engine->pushCmd(c);
    c.type = CmdType::Play;
    engine->pushCmd(c);
    float mix[kPiece * 2];
    player->render(mix, 0);   // the commands
    const uint32_t loop = engine->loopFrames(job.seq);
    if (!loop) return fail("an empty loop");
    auto* pcm = static_cast<int16_t*>(mem.alloc((size_t)loop * 2 * sizeof(int16_t)));
    if (!pcm) return fail("not enough memory to freeze");
    for (int pass = 0; pass < 2; ++pass) {
        for (uint32_t done = 0; done < loop;) {
            const uint32_t n = std::min(kPiece, loop - done);
            std::fill(mix, mix + n * 2, 0.0f);
            player->render(mix, n);
            if (pass == 1) {
                for (uint32_t i = 0; i < n * 2; ++i)
                    pcm[(size_t)done * 2 + i] = (int16_t)(std::clamp(mix[i], -1.0f, 1.0f) * 32767.0f);
            }
            done += n;
        }
    }
    out.pcm = pcm;
    out.frames = loop;
    out.seq = job.seq;
    out.track = track;
    return true;
}

} // namespace beatflow
