#pragma once

/* A StudioSampler over sounds that are in memory: a "card" that never waits. */

#include "beatflow/StudioSampler.hpp"

#include <crosspad/sampler/ISampleSource.hpp>

#include <cstdlib>
#include <map>
#include <memory>
#include <string>
#include <vector>

struct MemSource : crosspad::ISampleSource {
    std::map<std::string, std::vector<int16_t>> files;      // mono
    uint32_t rate = 44100;
    bool describe(const char* path, crosspad::SampleDesc& out) override {
        auto f = files.find(path);
        if (f == files.end()) return false;
        out.frames = (uint32_t)f->second.size();
        out.sampleRate = rate;
        out.channels = 1;
        out.bits = 16;
        return true;
    }
    uint32_t read(const char* path, uint32_t first, uint32_t frames, int16_t* dst) override {
        const auto& d = files.at(path);
        if (first >= d.size()) return 0;
        const uint32_t n = std::min<uint32_t>(frames, (uint32_t)d.size() - first);
        std::copy_n(d.begin() + first, n, dst);
        return n;
    }
};

struct StudioRig {
    MemSource src;
    crosspad::BlockPool pool;
    crosspad::SampleStore store[2];
    std::vector<std::unique_ptr<crosspad::SampleBank>> banks;
    beatflow::StudioSampler s;
    static inline crosspad::BlockPool* growing = nullptr;

    explicit StudioRig(uint32_t pages = 4) {
        crosspad::BlockPool::Config c;
        c.blockBytes = 16384;
        c.pageBytes = beatflow::StudioSampler::kRingBlocks * 16384;
        c.maxPages = 16;
        c.alloc = [](size_t n, void*) { return std::malloc(n); };
        c.free = [](void* p, void*) { std::free(p); };
        pool.configure(c);
        pool.reserve(pages * beatflow::StudioSampler::kRingBlocks);
        growing = &pool;
        s.setCard(&pool, [](uint32_t n) { growing->reserve(growing->stats().blocksUsed + n); });
        for (uint8_t t : {beatflow::kDrums, beatflow::kSample}) {
            store[t].bind(&src, c.alloc, c.free, nullptr);
            s.setStore(t, &store[t]);
        }
    }
    std::string sound(std::vector<int16_t> pcm) {
        const std::string p = "/s" + std::to_string(src.files.size());
        src.files[p] = std::move(pcm);
        return p;
    }
    crosspad::KitPad pad(uint8_t track, uint8_t p, const std::string& path, uint32_t start, uint32_t end, uint8_t choke = 0,
                         uint32_t head = 32768) {
        crosspad::KitPad kp;
        kp.layers[0] = {store[track].load(path.c_str(), head, start, end), start, end};
        kp.layerCount = 1;
        kp.choke = choke;
        s.setPad(track, p, kp);
        return kp;
    }
    void zone(uint8_t track, const std::vector<int16_t>& pcm, float root, uint32_t loopStart, uint32_t loopEnd, float releaseMs = 100) {
        banks.push_back(std::make_unique<crosspad::SampleBank>(std::malloc, std::free));
        crosspad::Zone z;
        z.pcm = banks.back()->allocPcm((uint32_t)pcm.size());
        std::copy(pcm.begin(), pcm.end(), z.pcm);
        z.length = (uint32_t)pcm.size();
        z.rootMidi = root;
        z.loopStart = loopStart;
        z.loopEnd = loopEnd;
        banks.back()->addZone(z);
        crosspad::InstrumentParams p;
        p.maxVoices = 4;
        p.releaseMs = releaseMs;
        s.setBank(track, banks.back().get(), p);
    }
    std::vector<float> block(uint32_t frames) {
        std::vector<float> out(frames * 2, 0.0f);
        const float gain[beatflow::kTracks] = {1, 1, 1, 1};
        s.render(out.data(), frames, gain);
        s.serviceStreams();
        return out;
    }
};
