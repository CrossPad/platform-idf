// The user's "Cancel" of a firmware download
// (components/crosspad-fw/include/fw_dl_cancel.h): the decision between it and
// the step to the slot, and core's real downloader behind FwCancelHttp, stopped
// at every step of a transfer.
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "crosspad/fw/FwDownloader.hpp"
#include "fw_dl_cancel.h"

using namespace crosspad;

TEST_CASE("cancel: nothing to ask before a download is open", "[fw][cancel]") {
    FwDlCancel c;
    CHECK_FALSE(c.ask());
    CHECK_FALSE(c.asked());
}

TEST_CASE("cancel: asked while open, again and again, until the job ends", "[fw][cancel]") {
    FwDlCancel c;
    c.open();
    CHECK_FALSE(c.asked());
    CHECK(c.ask());
    CHECK(c.ask());
    CHECK(c.asked());
    CHECK_FALSE(c.close());   // the user was first
    CHECK(c.asked());
    c.end();
    CHECK_FALSE(c.asked());
    CHECK_FALSE(c.ask());
}

TEST_CASE("cancel: after the step to the slot it is too late", "[fw][cancel]") {
    FwDlCancel c;
    c.open();
    CHECK(c.close());
    CHECK(c.close());
    CHECK_FALSE(c.ask());
    CHECK_FALSE(c.asked());
    c.end();
    CHECK_FALSE(c.ask());
}

TEST_CASE("cancel: a job that ended leaves nothing to ask, the next one is open again", "[fw][cancel]") {
    FwDlCancel c;
    c.open();
    c.end();
    CHECK_FALSE(c.ask());
    c.open();
    CHECK(c.ask());
    c.open();   // a new download does not inherit the request
    CHECK_FALSE(c.asked());
}

TEST_CASE("cancel: of a press and the step to the slot, racing, exactly one wins", "[fw][cancel]") {
    constexpr int kRounds = 20000;
    FwDlCancel c;
    std::atomic<int> round{0}, done{0};
    std::atomic<bool> askWon{false};
    std::thread user([&] {
        for (int i = 1; i <= kRounds; ++i) {
            while (round.load() != i) std::this_thread::yield();
            askWon.store(c.ask());
            done.store(i);
        }
    });
    int both = 0, neither = 0, askedWrong = 0;
    for (int i = 1; i <= kRounds; ++i) {
        c.open();
        round.store(i);
        if (i & 1) std::this_thread::yield();
        const bool closeWon = c.close();
        while (done.load() != i) std::this_thread::yield();
        both += closeWon && askWon.load();
        neither += !closeWon && !askWon.load();
        askedWrong += c.asked() != askWon.load();
    }
    user.join();
    CHECK(both == 0);
    CHECK(neither == 0);
    CHECK(askedWrong == 0);
}

// ── core's downloader behind FwCancelHttp ──
namespace {

using Bytes = std::vector<uint8_t>;

constexpr const char* kBase = "http://test:8765";
constexpr const char* kRoot = "/sd/crosspad/firmware";
const std::string kPkg = "/sd/crosspad/firmware/full-1.3.0";
constexpr uint8_t kRev = 2;
const std::string kGoodSig = "signed";
const FwPackageLayout kLayout{"/sd/crosspad", kRoot, ".complete", ".downloading", ".pinned", ".part"};

// Not SHA-256: four FNV-1a lanes are enough to tell files apart.
struct Fnv {
    uint64_t lane[4] = {1469598103934665603ull, 1099511628211ull, 0x9e3779b97f4a7c15ull, 0x2545f4914f6cdd1dull};
    void update(const uint8_t* d, size_t n) {
        for (size_t i = 0; i < n; ++i)
            for (int l = 0; l < 4; ++l) lane[l] = (lane[l] ^ d[i]) * 1099511628211ull;
    }
    void digest(uint8_t out[ISha256::kDigestLen]) const {
        for (int l = 0; l < 4; ++l)
            for (int b = 0; b < 8; ++b) out[l * 8 + b] = static_cast<uint8_t>(lane[l] >> (8 * b));
    }
};

std::string hashHex(const Bytes& data) {
    Fnv f;
    f.update(data.data(), data.size());
    uint8_t d[ISha256::kDigestLen];
    f.digest(d);
    char hex[2 * ISha256::kDigestLen + 1];
    for (size_t i = 0; i < ISha256::kDigestLen; ++i) std::snprintf(hex + 2 * i, 3, "%02x", d[i]);
    return hex;
}

struct FakeSha : ISha256 {
    Fnv f;
    void start() override { f = Fnv{}; }
    void update(const uint8_t* data, size_t n) override { f.update(data, n); }
    void finish(uint8_t digest[kDigestLen]) override { f.digest(digest); }
};

Bytes pattern(size_t n, uint8_t seed) {
    Bytes b(n);
    for (size_t i = 0; i < n; ++i) b[i] = static_cast<uint8_t>(seed + i * 7 + (i >> 8));
    return b;
}
Bytes bytesOf(const std::string& s) { return Bytes(s.begin(), s.end()); }

struct FakeFiles : IFwFiles {
    struct Handle {
        std::string path;
        size_t pos;
    };
    std::map<std::string, Bytes> files;
    std::set<std::string> dirs{"/sd", "/sd/crosspad", kRoot};

    static std::string parentOf(const std::string& p) { return p.substr(0, p.rfind('/')); }
    bool has(const std::string& p) const { return files.count(p) != 0; }
    void put(const std::string& p, const Bytes& data) {
        dirs.insert(parentOf(p));
        files[p] = data;
    }
    void* open(const char* path, FwFileMode mode) override {
        if (mode == FwFileMode::Read) {
            if (!has(path)) return nullptr;
        } else {
            if (!dirs.count(parentOf(path))) return nullptr;
            if (mode == FwFileMode::Write || !has(path)) files[path].clear();
        }
        return new Handle{path, 0};
    }
    size_t read(void* f, void* buf, size_t n) override {
        auto* h = static_cast<Handle*>(f);
        const Bytes& b = files[h->path];
        const size_t take = std::min(n, b.size() - h->pos);
        std::memcpy(buf, b.data() + h->pos, take);
        h->pos += take;
        return take;
    }
    size_t write(void* f, const void* data, size_t n) override {
        Bytes& b = files[static_cast<Handle*>(f)->path];
        const auto* p = static_cast<const uint8_t*>(data);
        b.insert(b.end(), p, p + n);
        return n;
    }
    bool close(void* f) override {
        delete static_cast<Handle*>(f);
        return true;
    }
    uint64_t size(const char* path) override { return has(path) ? files[path].size() : 0; }
    bool exists(const char* path) override { return has(path); }
    bool makeDir(const char* path) override {
        dirs.insert(path);
        return true;
    }
    bool remove(const char* path) override { return files.erase(path) != 0; }
    bool rename(const char* from, const char* to) override {
        if (!has(from) || has(to)) return false;
        files[to] = files[from];
        files.erase(from);
        return true;
    }
};

/* A server that answers 200 and 206. point() is called at every step of a
 * transfer: before and after each request, and around every chunk. */
struct FakeHttp : IHttpStream {
    struct Request {
        std::string url;
        uint64_t offset;
    };
    std::map<std::string, Bytes> bodies;
    std::vector<Request> requests;
    std::function<void(const std::string&)> point = [](const std::string&) {};
    size_t dropAt = 0;   // the stream ends at this byte of the file, once
    bool dropped = false;

    static std::string url(const std::string& name) { return std::string(kBase) + "/api/device/file/v1.3.0/" + name; }
    void serve(const std::string& name, const Bytes& body) { bodies[url(name)] = body; }

    bool getBuffer(const char* u, char* buf, size_t cap, size_t* len, HttpStreamReply* out) override {
        const std::string name = std::string(u).substr(std::string(u).rfind('/') + 1);
        *out = {};
        *len = 0;
        requests.push_back({u, 0});
        point("request " + name);
        auto it = bodies.find(u);
        if (it == bodies.end() || it->second.size() + 1 > cap) return false;
        std::memcpy(buf, it->second.data(), it->second.size());
        *len = it->second.size();
        buf[*len] = '\0';
        out->status = 200;
        point("answer " + name);
        return true;
    }

    bool getStream(const char* u, uint64_t offset, uint64_t, Sink sink, void* ctx, uint8_t* chunk, size_t chunkLen,
                   HttpStreamReply* out) override {
        const std::string name = std::string(u).substr(std::string(u).rfind('/') + 1);
        *out = {};
        requests.push_back({u, offset});
        point("request " + name);
        auto it = bodies.find(u);
        if (it == bodies.end()) return false;
        const Bytes& body = it->second;
        out->status = offset ? 206 : 200;
        size_t end = body.size();
        const bool drop = dropAt && !dropped && dropAt >= offset && dropAt < end;
        if (drop) {
            end = dropAt;
            dropped = true;
        }
        size_t k = 0;
        for (size_t pos = offset; pos < end; ++k) {
            const size_t n = std::min(chunkLen, end - pos);
            std::memcpy(chunk, body.data() + pos, n);
            point("before chunk " + std::to_string(k) + " of " + name);
            if (!sink(chunk, n, ctx)) return false;
            pos += n;
            point("after chunk " + std::to_string(k) + " of " + name);
        }
        point("end of " + name);
        return !drop;
    }
};

struct FakePlatform : IFwDownloadPlatform {
    FakeFiles& files;
    std::vector<std::string> blocked, removed;
    std::vector<FwDlEventKind> events;
    std::function<void(FwDlEventKind)> onKind = [](FwDlEventKind) {};

    explicit FakePlatform(FakeFiles& f) : files(f) {}
    void* allocBuffers(size_t bytes) override { return ::operator new(bytes); }
    void freeBuffers(void* p) override { ::operator delete(p); }
    bool verifyManifest(const uint8_t*, size_t, const uint8_t* sig, size_t sigLen) override {
        return std::string(reinterpret_cast<const char*>(sig), sigLen) == kGoodSig;
    }
    uint8_t boardRev() override { return kRev; }
    uint64_t packageBytes(const char*) override { return 0; }
    void removePackage(const char* name) override { removed.push_back(name); }
    FwDlResult cleanup(uint64_t, const char*, const char*, const char*) override { return FwDlResult::Ok; }
    bool isBlocked(const char*, const char*) override { return !blocked.empty(); }
    void block(const char*, const char* version) override { blocked.push_back(version); }
    void yieldIo() override {}
    void sleepMs(uint32_t) override {}
    void onEvent(const FwDlEvent& e) override {
        events.push_back(e.kind);
        onKind(e.kind);
    }
};

struct File {
    const char* name;     // in the package
    std::string asset;    // on the server
    Bytes body;
};

void setName(char* out, size_t cap, const std::string& s) { std::snprintf(out, cap, "%s", s.c_str()); }

/* One release with all three files, one card, one downloader behind the cancel. */
struct Bench {
    std::vector<File> release{
        {"CrossPad.bin", "CrossPad-v1.3.0-v2-full.bin", pattern(5 * kFwDlChunk + 123, 1)},
        {"assets.bin", "CrossPad-v1.3.0-v2-full-assets.bin", pattern(3 * kFwDlChunk + 7, 2)},
        {"icon.bin", "CrossPad-v1.3.0-v2-full-icon.bin", pattern(kFwIconBytes, 3)},
    };
    const std::string manifestAsset = "CrossPad-v1.3.0-v2-full-manifest.json";
    const std::string sigAsset = "CrossPad-v1.3.0-v2-full-manifest.sig";
    std::string manifest;
    FwCatalogVersion v{};
    FakeFiles files;
    FakeHttp server;
    FwDlCancel cancel;
    FwCancelHttp http{server, cancel};
    FakeSha sha;
    FakePlatform platform{files};
    FwDownloader dl{platform, files, http, sha, kLayout};
    FwDlProgress progress;

    Bench() {
        manifest = "{\"name\":\"full-1.3.0\",\"kit\":\"full\",\"version\":\"v1.3.0\",\"board_rev\":2,"
                   "\"channel\":\"stable\",\"tier\":\"official\",\"tag\":\"v1.3.0\",\"files\":{";
        for (const File& f : release)
            manifest += std::string("\"") + f.name + "\":{\"size\":" + std::to_string(f.body.size()) +
                        ",\"sha256\":\"" + hashHex(f.body) + "\"},";
        manifest.back() = '}';
        manifest += '}';

        setName(v.version, sizeof v.version, "1.3.0");
        setName(v.tag, sizeof v.tag, "v1.3.0");
        v.channel = FwChannel::Stable;
        v.tier = FwTier::Official;
        FwCatalogFile* slots[] = {&v.bin, &v.assets, &v.icon};
        for (size_t i = 0; i < release.size(); ++i) {
            setName(slots[i]->name, sizeof slots[i]->name, release[i].asset);
            slots[i]->size = static_cast<uint32_t>(release[i].body.size());
            server.serve(release[i].asset, release[i].body);
        }
        setName(v.manifest, sizeof v.manifest, manifestAsset);
        setName(v.sig, sizeof v.sig, sigAsset);
        server.serve(manifestAsset, bytesOf(manifest));
        server.serve(sigAsset, bytesOf(kGoodSig));
    }

    FwDlResult run(const char* slotA = nullptr) { return dl.run(kBase, "full", v, progress, slotA, nullptr); }
    std::string path(const std::string& name) const { return kPkg + "/" + name; }

    /* The bytes of the three images on the card, parts and whole. */
    std::map<std::string, Bytes> images() const {
        std::map<std::string, Bytes> out;
        for (const File& f : release)
            for (const char* suffix : {"", ".part"}) {
                auto it = files.files.find(path(f.name) + suffix);
                if (it != files.files.end()) out[it->first] = it->second;
            }
        return out;
    }
    size_t imageBytes() const {
        size_t n = 0;
        for (const auto& kv : images()) n += kv.second.size();
        return n;
    }
    bool whole() const {
        for (const File& f : release) {
            auto it = files.files.find(path(f.name));
            if (it == files.files.end() || it->second != f.body || files.has(path(f.name) + ".part")) return false;
        }
        return files.has(path(".complete")) && !files.has(path(".downloading")) &&
               files.files.at(path("manifest.json")) == bytesOf(manifest) &&
               files.files.at(path("manifest.sig")) == bytesOf(kGoodSig);
    }
    void requirePartsArePrefixes() const {
        for (const File& f : release) {
            auto part = files.files.find(path(f.name) + ".part");
            if (part == files.files.end()) continue;
            CAPTURE(f.name, part->second.size());
            REQUIRE(part->second.size() <= f.body.size());
            CHECK(std::equal(part->second.begin(), part->second.end(), f.body.begin()));
        }
    }
    /* The next job, not cancelled: it finishes, and fetches nothing it already has. */
    void requireResumesAndFinishes() {
        std::map<std::string, size_t> had;
        for (const File& f : release) {
            auto part = files.files.find(path(f.name) + ".part");
            const bool done = files.has(path(f.name)) && files.files.at(path(f.name)) == f.body;
            had[f.asset] = done ? f.body.size() : part != files.files.end() ? part->second.size() : 0;
        }
        const bool wasWhole = whole();
        server.point = [](const std::string&) {};
        server.requests.clear();
        platform.onKind = [](FwDlEventKind) {};
        cancel.end();
        cancel.open();
        REQUIRE(run() == FwDlResult::Ok);
        CHECK(whole());
        for (const File& f : release) {
            CAPTURE(f.name, had[f.asset]);
            std::vector<uint64_t> offsets;
            for (const auto& r : server.requests)
                if (r.url == FakeHttp::url(f.asset)) offsets.push_back(r.offset);
            if (wasWhole || had[f.asset] == f.body.size()) CHECK(offsets.empty());
            else CHECK(offsets == std::vector<uint64_t>{had[f.asset]});
        }
    }
};

/* The names of the steps of a whole download, in order. */
std::vector<std::string> steps() {
    Bench b;
    std::vector<std::string> out;
    b.server.point = [&](const std::string& s) { out.push_back(s); };
    REQUIRE(b.run() == FwDlResult::Ok);
    REQUIRE(b.whole());
    return out;
}

/* What holds after any cancelled run. */
void requireCancelledCleanly(const Bench& b, FwDlResult r) {
    CHECK((r == FwDlResult::Network || r == FwDlResult::Ok));
    CHECK(b.platform.blocked.empty());
    CHECK(b.platform.removed.empty());
    b.requirePartsArePrefixes();
    if (r == FwDlResult::Ok) CHECK(b.whole());
    else CHECK_FALSE(b.files.has(b.path(".complete")));
}

}  // namespace

TEST_CASE("cancel: asked before the first request, nothing is fetched or written", "[fw][cancel]") {
    Bench b;
    b.cancel.open();
    REQUIRE(b.cancel.ask());
    const FwDlResult r = b.run();
    CHECK(r == FwDlResult::Network);
    requireCancelledCleanly(b, r);
    CHECK(b.server.requests.empty());
    CHECK(b.files.files.empty());
    b.requireResumesAndFinishes();
}

TEST_CASE("cancel: at every step of a transfer the card is left resumable", "[fw][cancel]") {
    const std::vector<std::string> all = steps();
    // Manifest and signature twice each; six, four and two chunks twice each, a request and an end per file.
    REQUIRE(all.size() == 4 + (2 * 6 + 2) + (2 * 4 + 2) + (2 * 2 + 2));
    const size_t total = Bench().release[0].body.size() + Bench().release[1].body.size() +
                         Bench().release[2].body.size();

    for (size_t at = 0; at < all.size(); ++at) {
        INFO("cancel at step " << at << ": " << all[at]);
        Bench b;
        size_t seen = 0, onCard = 0, requests = 0, offered = 0;
        b.server.point = [&](const std::string& s) {
            if (b.cancel.asked() && s.rfind("before chunk", 0) == 0) ++offered;
            if (seen++ != at) return;
            REQUIRE(b.cancel.ask());
            onCard = b.imageBytes();
            requests = b.server.requests.size();
        };
        b.cancel.open();
        const FwDlResult r = b.run();
        requireCancelledCleanly(b, r);

        CHECK(b.imageBytes() == onCard);                  // no byte lands after the press
        CHECK(b.server.requests.size() == requests);      // and no transfer starts
        CHECK(offered <= 1);                              // the one in flight ends at its next chunk
        // Ok only when the last byte of the last file was in already.
        CHECK((r == FwDlResult::Ok) == (onCard == total));
        if (at < 4) CHECK(b.files.files.empty());         // the signature is not in: nothing changed
        b.requireResumesAndFinishes();
    }
}

TEST_CASE("cancel: pressed again on the resume, at every step, and then finished", "[fw][cancel]") {
    const size_t all = steps().size();
    for (size_t first = 6; first < all; first += 3) {
        for (size_t second = 0; second < all; second += 4) {
            INFO("cancel at step " << first << ", then at step " << second << " of the resume");
            Bench b;
            size_t seen = 0, at = first;
            b.server.point = [&](const std::string&) {
                if (seen++ == at) b.cancel.ask();
            };
            b.cancel.open();
            requireCancelledCleanly(b, b.run());
            seen = 0;
            at = second;
            b.cancel.end();
            b.cancel.open();
            requireCancelledCleanly(b, b.run());
            b.requireResumesAndFinishes();
        }
    }
}

TEST_CASE("cancel: while a dropped connection is about to be resumed", "[fw][cancel]") {
    Bench b;
    b.server.dropAt = 2 * kFwDlChunk + 50;
    b.platform.onKind = [&](FwDlEventKind k) {
        if (k == FwDlEventKind::Resuming) b.cancel.ask();
    };
    b.cancel.open();
    const FwDlResult r = b.run();
    CHECK(r == FwDlResult::Network);
    requireCancelledCleanly(b, r);
    CHECK(b.files.size((b.path("CrossPad.bin") + ".part").c_str()) == 2 * kFwDlChunk + 50);
    CHECK(b.server.requests.size() == 3);   // manifest, signature, the dropped stream
    b.server.dropAt = 0;
    b.requireResumesAndFinishes();
}

TEST_CASE("cancel: a whole but stale package in a slot is never emptied or taken for complete", "[fw][cancel]") {
    const std::vector<std::string> all = steps();
    for (size_t at = 0; at < all.size(); ++at) {
        INFO("cancel at step " << at << ": " << all[at]);
        Bench b;
        // An earlier build of the same version: other bytes, signed with a key no longer trusted.
        std::map<std::string, Bytes> old;
        for (size_t i = 0; i < b.release.size(); ++i)
            old[b.path(b.release[i].name)] = pattern(b.release[i].body.size(), static_cast<uint8_t>(40 + i));
        old[b.path("manifest.json")] = bytesOf("{}");
        old[b.path("manifest.sig")] = bytesOf("old key");
        old[b.path(".complete")] = bytesOf("1\n");
        for (const auto& kv : old) b.files.put(kv.first, kv.second);

        size_t seen = 0;
        b.server.point = [&](const std::string&) {
            if (seen++ == at) b.cancel.ask();
        };
        b.cancel.open();
        const FwDlResult r = b.run("full-1.3.0");

        CHECK((r == FwDlResult::Network || r == FwDlResult::Ok));
        CHECK(b.platform.blocked.empty());
        CHECK(b.platform.removed.empty());
        b.requirePartsArePrefixes();
        if (at < 4) {
            CHECK(b.files.files == old);   // untouched, .complete too: it does not verify anyway
        } else {
            if (r == FwDlResult::Ok) CHECK(b.whole());
            else CHECK_FALSE(b.files.has(b.path(".complete")));
            for (const File& f : b.release) {   // the old file, or the new one whole
                REQUIRE(b.files.has(b.path(f.name)));
                const Bytes& on = b.files.files.at(b.path(f.name));
                CHECK((on == old[b.path(f.name)] || on == f.body));
            }
        }
        CHECK(b.dl.verifyOnCard("full", "1.3.0") == (r == FwDlResult::Ok));
        b.server.point = [](const std::string&) {};
        b.cancel.end();
        b.cancel.open();
        REQUIRE(b.run("full-1.3.0") == FwDlResult::Ok);
        CHECK(b.whole());
    }
}

TEST_CASE("cancel: a transfer nobody cancelled is passed through unchanged", "[fw][cancel]") {
    Bench b;
    b.cancel.open();
    char buf[16];
    size_t len = 0;
    HttpStreamReply reply;
    CHECK(b.http.getBuffer(FakeHttp::url(b.sigAsset).c_str(), buf, sizeof buf, &len, &reply));
    CHECK(reply.status == 200);
    CHECK(std::string(buf, len) == kGoodSig);
    CHECK(b.run() == FwDlResult::Ok);
    CHECK(b.whole());
    CHECK(b.progress.done.load() == b.progress.total.load());
}
