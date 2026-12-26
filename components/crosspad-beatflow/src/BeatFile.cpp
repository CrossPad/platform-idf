// SPDX-License-Identifier: GPL-3.0-or-later
#include "beatflow/BeatFile.hpp"

#include <ArduinoJson.h>

#include <algorithm>
#include <cstring>

namespace beatflow {

namespace {
constexpr char kSeqMagic[4] = {'B', 'F', 'S', 'Q'};
constexpr uint8_t kSeqVersion = 1;

void jsonString(std::string& out, const std::string& s) {
    out += '"';
    for (char c : s) {
        if (c == '"' || c == '\\') { out += '\\'; out += c; }
        else if ((unsigned char)c < 0x20) out += ' ';
        else out += c;
    }
    out += '"';
}

void put16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
void put32(uint8_t* p, uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i)); }
uint16_t get16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }
} // namespace

/// A sequence's sound; @p names: with what the pads of their own are called.
static std::string soundJson(const SeqSound& snd, const BeatMeta& meta, bool names) {
    std::string o = "\"eq\": [";
    char num[64];
    for (int t = 0; t < kTracks; ++t) {
        std::snprintf(num, sizeof num, "%s[%d, %d, %d]", t ? ", " : "", snd.eq[t][kEqLow], snd.eq[t][kEqMid], snd.eq[t][kEqHigh]);
        o += num;
    }
    o += "],\n  \"pads\": [";
    for (int p = 0; p < kPads; ++p) {
        const PadMix& m = snd.pads[p];
        std::snprintf(num, sizeof num, "%s[%u, %d, %d", p ? ", " : "", m.level, m.pan, m.semis);
        o += num;
        if (names && (meta.ownPads & (1u << p))) {
            o += ", ";
            jsonString(o, meta.padName[p]);
        }
        o += ']';
    }
    o += "],\n  \"pad_edit\": [";
    bool first = true;
    auto edited = [&](const char* what, int at, const PadEdit& e) {
        std::snprintf(num, sizeof num, "%s{\"%s\": %d", first ? "" : ", ", what, at);
        o += num;
        first = false;
        if (e.trim) {
            std::snprintf(num, sizeof num, ", \"start\": %u, \"end\": %u", (unsigned)e.start, (unsigned)e.end);
            o += num;
        }
        if (e.fx) {
            std::snprintf(num, sizeof num, ", \"hp\": %u, \"lp\": %u, \"reverse\": %s", e.hp, e.lp, e.reverse ? "true" : "false");
            o += num;
        }
        if (e.norm) o += ", \"norm\": true";
        if (e.choke >= 0) {
            std::snprintf(num, sizeof num, ", \"choke\": %d", e.choke);
            o += num;
        }
    };
    for (int p = 0; p < kPads; ++p) {
        if (!snd.edit[p].any()) continue;
        edited("pad", p, snd.edit[p]);
        o += '}';
    }
    auto knobs = [&](const Tone& t) {
        for (int k = 0; k < kToneKnobs; ++k) {
            std::snprintf(num, sizeof num, "%s%d", k ? ", " : "", t.v[k]);
            o += num;
        }
    };
    o += "],\n  \"slice_edit\": [";
    first = true;
    for (int p = 0; p < kPads; ++p) {
        const SliceEdit& s = snd.slice[p];
        if (!meta.hasSample || !(s.any() || snd.sliceTones.has(p))) continue;
        edited("slice", p, s.edit);
        std::snprintf(num, sizeof num, ", \"level\": %u, \"pan\": %d, \"semis\": %d", s.mix.level, s.mix.pan, s.mix.semis);
        o += num;
        if (snd.sliceTones.has(p)) {
            o += ", \"tone\": [";
            knobs(snd.sliceTones.tone[p]);
            o += ']';
        }
        o += '}';
    }
    if (meta.hasSample && snd.tone.any()) {
        o += "],\n  \"tone\": [";
        knobs(snd.tone);
    }
    o += ']';
    return o;
}

std::string beatJson(const BeatData& beat, const BeatMeta& meta) {
    std::string o;
    o.reserve(2048);
    char num[64];
    o += "{\n  \"format\": \"crosspad-beatflow\",\n  \"version\": 1,\n  \"name\": ";
    jsonString(o, meta.name);
    std::snprintf(num, sizeof num, ",\n  \"bpm\": %.2f,\n  \"swing\": %u,\n  \"quant\": %u,\n  \"kit\": ",
                  (double)beat.bpm, beat.swing, (unsigned)beat.quant);
    o += num;
    jsonString(o, meta.kit);
    o += ",\n  \"bass\": ";
    jsonString(o, meta.bass);
    o += ",\n  \"pitch\": ";
    jsonString(o, meta.pitch);
    std::snprintf(num, sizeof num, ",\n  \"scale\": %u,\n  \"root\": %u,\n  \"pitch_oct\": %u,\n",
                  (unsigned)meta.scale, meta.root, meta.pitchOct);
    o += num;
    std::snprintf(num, sizeof num, "  \"mix\": [%u, %u, %u, %u],\n", meta.level[0], meta.level[1], meta.level[2],
                  meta.level[3]);
    o += num;
    o += "  \"master\": [";
    for (int i = 0; i < kMasterKnobs; ++i) {
        std::snprintf(num, sizeof num, "%s%u", i ? ", " : "", meta.master.knob[i]);
        o += num;
    }
    std::snprintf(num, sizeof num, "],\n  \"master_on\": %s,\n  ", meta.master.on ? "true" : "false");
    o += num;
    /* The first sequence's sound stands for all (and is what an older Beat Flow
     * reads); one that sounds otherwise is said after it, or like which other. */
    int first = 0;
    while (first < kSeqs && !beat.seqs[first].used) ++first;
    if (first == kSeqs) first = 0;
    o += soundJson(meta.sound[first], meta, true);
    o += ",\n  \"sounds\": [";
    std::string said[kSeqs];
    said[first] = soundJson(meta.sound[first], meta, false);
    for (int s = first + 1, n = 0; s < kSeqs; ++s) {
        if (!beat.seqs[s].used) continue;
        said[s] = soundJson(meta.sound[s], meta, false);
        int as = first;
        while (said[as] != said[s]) ++as;
        if (as == first) continue;
        std::snprintf(num, sizeof num, "%s{\"seq\": %d, ", n++ ? ",\n    " : "\n    ", s);
        o += num;
        if (as < s) {
            std::snprintf(num, sizeof num, "\"as\": %d", as);
            o += num;
        } else {
            o += said[s];
        }
        o += '}';
    }
    o += "],\n";
    o += "  \"sample\": ";
    if (meta.hasSample) {
        o += "{\"file\": \"sample.wav\", \"from\": ";
        jsonString(o, meta.sampleFrom);
        std::snprintf(num, sizeof num, ", \"chop\": %u, \"end\": %u, \"cuts\": [", (unsigned)meta.chopMode,
                      (unsigned)meta.slices.end);
        o += num;
        for (int i = 0; i < meta.slices.count; ++i) {
            std::snprintf(num, sizeof num, "%s%u", i ? ", " : "", (unsigned)meta.slices.start[i]);
            o += num;
        }
        o += "]}";
    } else {
        o += "null";
    }
    o += ",\n  \"seqs\": [";
    for (int s = 0; s < kSeqs; ++s) {
        o += s ? ",\n    {\"name\": " : "\n    {\"name\": ";
        jsonString(o, beat.seqs[s].name);
        std::snprintf(num, sizeof num, ", \"bars\": %u, \"used\": %s}", beat.seqs[s].bars,
                      beat.seqs[s].used ? "true" : "false");
        o += num;
    }
    o += "\n  ],\n  \"chain\": [";
    for (int i = 0; i < beat.chainLen; ++i) {
        std::snprintf(num, sizeof num, "%s[%u, %u]", i ? ", " : "", beat.chain[i].seq, beat.chain[i].repeats);
        o += num;
    }
    o += "]\n}\n";
    return o;
}

/// A sequence's sound out of @p doc; with @p meta the names of the pads of their own too.
static void readSound(JsonObjectConst doc, SeqSound& snd, BeatMeta* meta) {
    JsonArrayConst eq = doc["eq"].as<JsonArrayConst>();
    for (int t = 0; t < kTracks; ++t)
        for (int b = 0; b < kEqBands; ++b) snd.eq[t][b] = (int8_t)std::clamp<int>(eq[t][b] | 0, -kEqMax, kEqMax);
    JsonArrayConst pads = doc["pads"].as<JsonArrayConst>();
    for (int p = 0; p < kPads && p < (int)pads.size(); ++p) {
        snd.pads[p].level = (uint8_t)std::clamp<int>(pads[p][0] | 100, 0, kPadLevelMax);
        snd.pads[p].pan = (int8_t)std::clamp<int>(pads[p][1] | 0, -50, 50);
        snd.pads[p].semis = (int8_t)std::clamp<int>(pads[p][2] | 0, -12, 12);
        if (const char* own = meta ? pads[p][3].as<const char*>() : nullptr) {
            meta->ownPads |= (uint16_t)(1u << p);
            meta->padName[p] = own;
        }
    }
    auto edited = [](JsonObjectConst o, PadEdit& e) {
        e.trim = !o["start"].isNull();
        e.start = o["start"] | 0u;
        e.end = o["end"] | 0u;
        e.fx = !o["hp"].isNull();
        e.hp = (uint16_t)std::min<unsigned>(o["hp"] | 0u, 20000);
        e.lp = (uint16_t)std::min<unsigned>(o["lp"] | 0u, 20000);
        e.reverse = o["reverse"] | false;
        e.norm = o["norm"] | false;
        e.choke = (int8_t)std::clamp<int>(o["choke"] | -1, -1, 7);
    };
    for (JsonObjectConst o : doc["pad_edit"].as<JsonArrayConst>()) {
        const int p = o["pad"] | -1;
        if (p >= 0 && p < kPads) edited(o, snd.edit[p]);
    }
    auto toneOf = [](JsonArrayConst a, Tone& t) {
        for (int k = 0; k < kToneKnobs && k < (int)a.size(); ++k) t.v[k] = (int8_t)std::clamp<int>(a[k] | 0, -100, 100);
    };
    for (JsonObjectConst o : doc["slice_edit"].as<JsonArrayConst>()) {
        const int p = o["slice"] | -1;
        if (p < 0 || p >= kPads) continue;
        SliceEdit& s = snd.slice[p];
        edited(o, s.edit);
        s.mix.level = (uint8_t)std::clamp<int>(o["level"] | 100, 0, kPadLevelMax);
        s.mix.pan = (int8_t)std::clamp<int>(o["pan"] | 0, -50, 50);
        s.mix.semis = (int8_t)std::clamp<int>(o["semis"] | 0, -12, 12);
        if (o["tone"].isNull()) continue;
        toneOf(o["tone"].as<JsonArrayConst>(), snd.sliceTones.tone[p]);
        snd.sliceTones.own |= (uint16_t)(1u << p);
    }
    toneOf(doc["tone"].as<JsonArrayConst>(), snd.tone);
}

bool parseBeatJson(const std::string& text, BeatData& beat, BeatMeta& meta, std::string* why) {
    JsonDocument doc;
    if (deserializeJson(doc, text)) {
        if (why) *why = "beat.json is not JSON";
        return false;
    }
    if (std::strcmp(doc["format"] | "", "crosspad-beatflow") != 0) {
        if (why) *why = "not a Beat Flow beat";
        return false;
    }
    meta = BeatMeta{};
    meta.name = doc["name"] | "";
    meta.kit = doc["kit"] | "";
    meta.bass = doc["bass"] | "";
    meta.pitch = doc["pitch"] | "";
    meta.scale = (Scale)std::min<unsigned>(doc["scale"] | 0u, (unsigned)Scale::Count - 1);
    meta.root = (uint8_t)std::clamp<int>(doc["root"] | 36, 12, 96);
    meta.pitchOct = (uint8_t)std::clamp<int>(doc["pitch_oct"] | 2, 0, kPitchOctMax);
    JsonArrayConst mix = doc["mix"].as<JsonArrayConst>();
    for (int t = 0; t < kTracks && t < (int)mix.size(); ++t) meta.level[t] = (uint8_t)std::min<int>(mix[t] | 80, 100);
    JsonArrayConst knobs = doc["master"].as<JsonArrayConst>();
    for (int i = 0; i < kMasterKnobs && i < (int)knobs.size(); ++i)
        meta.master.knob[i] = (uint8_t)std::clamp<int>(knobs[i] | 50, 0, 100);
    meta.master.on = doc["master_on"] | true;
    readSound(doc.as<JsonObjectConst>(), meta.sound[0], &meta);
    for (int s = 1; s < kSeqs; ++s) meta.sound[s] = meta.sound[0];
    for (JsonObjectConst o : doc["sounds"].as<JsonArrayConst>()) {
        const int at = o["seq"] | -1, as = o["as"] | -1;
        if (at < 0 || at >= kSeqs) continue;
        if (as >= 0 && as < kSeqs) {
            meta.sound[at] = meta.sound[as];
        } else {
            meta.sound[at] = SeqSound{};
            readSound(o, meta.sound[at], nullptr);
        }
    }
    JsonArrayConst tone = doc["tone"].as<JsonArrayConst>();
    meta.spaceIn = tone.size() == 8 && (tone[(int)kToneSpace] | 0) != 0;
    beat.bpm = std::clamp<float>(doc["bpm"] | 90.0f, 40.0f, 240.0f);
    beat.swing = (uint8_t)std::min<int>(doc["swing"] | 0, 100);
    beat.quant = (Quant)std::min<unsigned>(doc["quant"] | 2u, (unsigned)Quant::SixteenthT);
    JsonObjectConst smp = doc["sample"].as<JsonObjectConst>();
    if (!smp.isNull()) {
        meta.hasSample = true;
        meta.sampleFrom = smp["from"] | "";
        meta.chopMode = (ChopMode)std::min<unsigned>(smp["chop"] | 0u, (unsigned)ChopMode::Count - 1);
        meta.slices.end = smp["end"] | 0u;
        JsonArrayConst cuts = smp["cuts"].as<JsonArrayConst>();
        for (JsonVariantConst c : cuts) {
            if (meta.slices.count >= Slices::kMax) break;
            meta.slices.start[meta.slices.count++] = c | 0u;
        }
    }
    JsonArrayConst seqs = doc["seqs"].as<JsonArrayConst>();
    for (int s = 0; s < kSeqs; ++s) {
        Seq& q = beat.seqs[s];
        JsonObjectConst js = s < (int)seqs.size() ? seqs[s].as<JsonObjectConst>() : JsonObjectConst();
        std::memset(q.name, 0, sizeof q.name);
        const char* name = js["name"] | "";
        if (!std::strcmp(name, "ZWROTKA")) name = "VERSE";       // the names of beats before 0.6
        else if (!std::strcmp(name, "REFREN")) name = "CHORUS";
        std::strncpy(q.name, name, sizeof q.name - 1);
        const int bars = js["bars"] | 2;
        q.bars = (uint8_t)(Seq::validBars(bars) ? bars : 2);
        q.used = js["used"] | (s == 0);
    }
    beat.chainLen = 0;
    for (JsonArrayConst step : doc["chain"].as<JsonArrayConst>()) {
        if (beat.chainLen >= kChainMax) break;
        const unsigned seq = step[0] | 0u, rep = step[1] | 1u;
        if (seq >= (unsigned)kSeqs) continue;
        beat.chain[beat.chainLen].seq = (uint8_t)seq;
        beat.chain[beat.chainLen].repeats = (uint8_t)std::clamp<unsigned>(rep, 1, 16);
        ++beat.chainLen;
    }
    return true;
}

bool writeSeqBin(std::FILE* f, const BeatData& beat) {
    uint8_t hdr[8] = {};
    std::memcpy(hdr, kSeqMagic, 4);
    hdr[4] = kSeqVersion;
    hdr[5] = kSeqs;
    hdr[6] = kTracks;
    if (std::fwrite(hdr, 1, sizeof hdr, f) != sizeof hdr) return false;
    for (const Seq& s : beat.seqs) {
        for (const EventList& list : s.tracks) {
            uint8_t c[2];
            put16(c, list.count);
            if (std::fwrite(c, 1, 2, f) != 2) return false;
            for (uint16_t i = 0; i < list.count; ++i) {
                const Event& e = list.ev[i];
                uint8_t b[8];
                put16(b, e.tick);
                b[2] = e.id;
                b[3] = e.vel;
                put16(b + 4, e.len);
                put16(b + 6, 0);
                if (std::fwrite(b, 1, 8, f) != 8) return false;
            }
        }
    }
    return true;
}

bool readSeqBin(std::FILE* f, BeatData& beat) {
    uint8_t hdr[8];
    if (std::fread(hdr, 1, sizeof hdr, f) != sizeof hdr || std::memcmp(hdr, kSeqMagic, 4) || hdr[4] != kSeqVersion)
        return false;
    const int seqs = std::min<int>(hdr[5], kSeqs), tracks = std::min<int>(hdr[6], kTracks);
    for (int s = 0; s < hdr[5]; ++s) {
        for (int t = 0; t < hdr[6]; ++t) {
            uint8_t c[2];
            if (std::fread(c, 1, 2, f) != 2) return false;
            const uint16_t n = get16(c);
            EventList* list = s < seqs && t < tracks ? &beat.seqs[s].tracks[t] : nullptr;
            if (list) list->clear();
            for (uint16_t i = 0; i < n; ++i) {
                uint8_t b[8];
                if (std::fread(b, 1, 8, f) != 8) return false;
                if (!list || list->count >= kMaxEvents) continue;
                Event& e = list->ev[list->count++];
                e.tick = get16(b);
                e.id = b[2];
                e.vel = b[3];
                e.len = get16(b + 4);
                e.flags = 0;
            }
        }
    }
    return true;
}

void wavHeader(uint8_t* h, uint32_t ch, uint32_t rate, uint32_t frames) {
    const uint32_t bytes = frames * ch * 2;
    std::memcpy(h, "RIFF", 4);
    put32(h + 4, 36 + bytes);
    std::memcpy(h + 8, "WAVEfmt ", 8);
    put32(h + 16, 16);
    put16(h + 20, 1);
    put16(h + 22, (uint16_t)ch);
    put32(h + 24, rate);
    put32(h + 28, rate * ch * 2);
    put16(h + 32, (uint16_t)(ch * 2));
    put16(h + 34, 16);
    std::memcpy(h + 36, "data", 4);
    put32(h + 40, bytes);
}

bool writeWav(const char* path, const SampleBuf& buf) {
    if (!buf.data || !buf.frames) return false;
    std::FILE* f = std::fopen(path, "wb");
    if (!f) return false;
    const uint32_t ch = buf.channels == 2 ? 2 : 1, bytes = buf.frames * ch * 2;
    uint8_t h[44];
    wavHeader(h, ch, buf.rate, buf.frames);
    bool ok = std::fwrite(h, 1, sizeof h, f) == sizeof h;
    /* Little-endian targets only (the board, the host): the samples as they are. */
    ok = ok && std::fwrite(buf.data, 1, bytes, f) == bytes;
    ok = std::fclose(f) == 0 && ok;
    return ok;
}

std::string beatFolderName(const std::string& name) {
    std::string out;
    for (char c : name) {
        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-') out += c;
        else if (c == ' ' && !out.empty() && out.back() != '_') out += '_';
        if (out.size() >= 24) break;
    }
    return out.empty() ? std::string("BEAT") : out;
}

} // namespace beatflow
