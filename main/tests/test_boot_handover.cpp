// Who runs after a reset: the launcher or a slot (components/boot_handover).
//
// The decisions are the board's own code. Around them stands a model of the
// board: flash as the stock bootloader reads it (ESP-IDF 5.5.4,
// bootloader_utility.c), NVS as a map of keys, and a power switch that can be
// thrown after any single write.
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "boot_handover/flow.hpp"

using namespace boot_handover;

namespace {

/* ── Images and firmware behaviour ───────────────────────────────────── */

enum class Kind { None, Firmware, Launcher, Garbage };

struct Img {
    Kind kind = Kind::None;
    int version = 0;
    bool aware = true;    ///< a firmware that has the slot rule
    enum Life { Healthy, HangsEarly, CrashesEarly, BrownsOut } life = Healthy;
    bool loads() const { return kind == Kind::Firmware || kind == Kind::Launcher; }
};

constexpr int kFactory = -1;

struct PowerCut {};
struct Restart {};

std::vector<uint8_t> hexEntry(uint8_t type, uint8_t subtype, uint32_t offset, uint32_t size, const char *label)
{
    std::vector<uint8_t> e(32, 0);
    e[0] = 0xAA; e[1] = 0x50; e[2] = type; e[3] = subtype;
    for (int i = 0; i < 4; ++i) { e[4 + i] = offset >> (8 * i); e[8 + i] = size >> (8 * i); }
    strncpy(reinterpret_cast<char *>(&e[12]), label, 16);
    return e;
}

std::vector<uint8_t> md5Entry()
{
    std::vector<uint8_t> e(32, 0xFF);
    e[0] = 0xEB; e[1] = 0xEB;
    return e;
}

/** The table of the kits; `launcher` adds the row before the MD5 entry. */
std::vector<uint8_t> table(bool launcher)
{
    std::vector<std::vector<uint8_t>> rows = {
        hexEntry(1, 2, 0x9000, 0x6000, "nvs"),        hexEntry(1, 1, 0xF000, 0x1000, "phy_init"),
        hexEntry(1, 0, 0x10000, 0x2000, "otadata"),   hexEntry(0, 0x10, 0x20000, 0x380000, "ota_0"),
        hexEntry(0, 0x11, 0x3A0000, 0x380000, "ota_1"), hexEntry(1, 0x82, 0x720000, 0x100000, "assets"),
        hexEntry(1, 0x81, 0x820000, 0x400000, "storage"), hexEntry(1, 3, 0xC20000, 0x40000, "coredump")};
    if (launcher) rows.push_back(hexEntry(0, 0, kLauncherOffset, kLauncherSize, "launcher"));
    rows.push_back(md5Entry());
    std::vector<uint8_t> raw;
    for (const auto &r : rows) raw.insert(raw.end(), r.begin(), r.end());
    raw.resize(0xC00, 0xFF);
    return raw;
}

struct Board : LauncherPort {
    /* flash */
    std::vector<uint8_t> tab = table(true);
    uint8_t ota[2][32];
    Img slot[2];
    Img factory{Kind::Launcher, 1};
    std::map<int, uint16_t> nvs;
    bool nvsOk = true;
    int registry[2] = {0, 0};      ///< 0 unknown, 1 confirmed, 2 rolled back
    int registryVersion[2] = {0, 0};

    /* the STM32 */
    uint16_t wdTotal = 0;
    bool charging = false;

    int badCopies = 0;             ///< so many copies end up damaged

    /* the power switch: thrown after this many more writes, -1 never */
    int cutAfter = -1;
    int writes = 0;
    int erases = 0;
    int entered[2] = {0, 0};       ///< times each slot's firmware got the CPU

    /* what happened */
    std::vector<std::string> log;

    Board() { memset(ota, 0xFF, sizeof ota); }

    void wrote()
    {
        ++writes;
        if (cutAfter > 0 && --cutAfter == 0) { cutAfter = -1; throw PowerCut{}; }
    }

    /* Port */
    bool readRecord(Record &r) override
    {
        if (!nvsOk) return false;
        r = Record{};
        for (const auto &[k, v] : nvs) keySet(r, static_cast<Key>(k), v);
        return true;
    }
    bool writeKey(Key k, uint16_t v) override
    {
        if (!nvsOk) return false;
        nvs[static_cast<int>(k)] = v;
        wrote();
        return true;
    }
    void readOtadata(uint8_t out[2][32]) override { memcpy(out, ota, sizeof ota); }
    bool eraseOtadata(int s) override
    {
        ++erases;
        memset(ota[s], 0xFF, 32);
        wrote();
        return true;
    }
    bool writeOtadata(int s, const uint8_t e[32]) override
    {
        eraseOtadata(s);
        memcpy(ota[s], e, 32);
        wrote();
        return true;
    }
    bool readTableEntry(size_t i, uint8_t out[32]) override
    {
        memcpy(out, &tab[i * 32], 32);
        return true;
    }
    bool verifyLauncher(uint32_t) override { return factory.loads(); }
    bool launcherHeader() override { return factory.kind == Kind::Launcher; }
    SlotImage slotImage(uint8_t s) override
    {
        return {slot[s].kind != Kind::None, slot[s].kind == Kind::Launcher};
    }
    bool slotConfirmed(uint8_t s) override
    {
        return registry[s] == 1 && registryVersion[s] == slot[s].version;
    }
    void slotRolledBack(uint8_t s) override { registry[s] = 2; }
    bool copyToLauncher(uint8_t s, uint32_t) override
    {
        factory = Img{Kind::Garbage};   // the first erase
        wrote();
        if (badCopies > 0) --badCopies;
        else               factory = slot[s];
        wrote();
        return true;
    }
    bool programTable(size_t at, const uint8_t *bytes, size_t len) override
    {
        for (size_t i = 0; i < len; ++i) {
            tab[at + i] &= bytes[i];            // a program clears bits, it sets none
            if (len > 4) wrote();               // the head goes in one page program
        }
        wrote();
        return memcmp(&tab[at], bytes, len) == 0;
    }
    void restart() override { throw Restart{}; }

    Record rec()
    {
        Record r;
        readRecord(r);
        return r;
    }

    /* ── the stock bootloader ── */

    /** esp_partition_table_verify() and load_partition_table(), written down
     *  from IDF and not from TableScan. */
    bool tableHasLauncher() const
    {
        int count = -1;
        bool md5 = false;
        for (int n = 0; n < 0xC00 / 32; ++n) {
            const uint8_t *p = &tab[n * 32];
            const int magic = p[0] + 256 * p[1];
            if (magic == 0x50AA) continue;
            if (magic == 0xEBEB && !md5) { md5 = true; continue; }
            if (n != 0 && magic == 0xFFFF && p[2] == 0xFF && p[3] == 0xFF) { count = n - (md5 ? 1 : 0); break; }
            FAIL("the bootloader refuses the table");
        }
        REQUIRE(count >= 0);
        bool found = false;
        for (int n = 0; n < count; ++n) {
            const uint8_t *p = &tab[n * 32];
            if (p[0] == 0xAA && p[2] == 0 && p[3] == 0) found = p[4] == 0 && p[5] == 0 && p[6] == 0xC6 && p[7] == 0;
        }
        return found;
    }

    void bootloaderWrites(int s, const OtaEntry &e, uint32_t state)
    {
        uint8_t raw[32];
        buildOtaEntry(e.seq, OtaState::New, raw);
        raw[24] = static_cast<uint8_t>(state);
        memset(ota[s], 0xFF, 32);
        wrote();
        memcpy(ota[s], raw, 32);
        wrote();
    }

    /** kFactory, 0 or 1. */
    int bootloader()
    {
        const bool fac = tableHasLauncher();
        OtaEntry e[2] = {parseOtaEntry(ota[0]), parseOtaEntry(ota[1])};
        const bool blank = e[0].state == OtaState::None && e[1].state == OtaState::None;
        for (int i = 0; i < 2; ++i) {
            if (e[i].state == OtaState::PendingVerify) {
                bootloaderWrites(i, e[i], 4);
                e[i] = parseOtaEntry(ota[i]);
            }
        }
        int active = -1;
        for (int i = 0; i < 2; ++i) {
            const OtaState s = e[i].state;
            if (s == OtaState::None || s == OtaState::Invalid || s == OtaState::Aborted) continue;
            if (active < 0 || e[i].seq > e[active].seq) active = i;
        }
        int start = kFactory;
        if (active >= 0) {
            start = e[active].slot;
            if (e[active].state == OtaState::New) bootloaderWrites(active, e[active], 1);
        } else if (!fac) {
            start = 0;
        }
        auto loads = [&](int i) { return i == kFactory ? fac && factory.loads() : slot[i].loads(); };
        auto take = [&](int i) {
            if (i >= 0 && !fac && blank) {
                OtaEntry v;
                v.seq = i + 1;
                bootloaderWrites(0, v, 2);
            }
            return i;
        };
        for (int i = start; i >= kFactory; --i)
            if (loads(i)) return take(i);
        for (int i = start + 1; i < 2; ++i)
            if (loads(i)) return take(i);
        FAIL("nothing boots");
        return kFactory;
    }

    /* ── the life of the board ── */

    struct Now {
        int where = 99;                       ///< kFactory, 0, 1
        LauncherDecision menu;                ///< of the launcher, when it is the one that stays
        bool isLauncher = false;
        int boots = 0;
    } now;

    OtaState stateOf(int s)
    {
        const OtaEntry e[2] = {parseOtaEntry(ota[0]), parseOtaEntry(ota[1])};
        OtaState st = OtaState::None;
        uint32_t seq = 0;
        for (const auto &x : e)
            if (x.state != OtaState::None && x.slot == s && x.seq >= seq) { st = x.state; seq = x.seq; }
        return st;
    }

    /** otadata as esp_ota_set_boot_partition() leaves it. */
    void otaSetBoot(int target)
    {
        const OtaEntry e[2] = {parseOtaEntry(ota[0]), parseOtaEntry(ota[1])};
        int active = -1;
        for (int i = 0; i < 2; ++i) {
            const OtaState s = e[i].state;
            if (s == OtaState::None || s == OtaState::Invalid || s == OtaState::Aborted) continue;
            if (active < 0 || e[i].seq > e[active].seq) active = i;
        }
        uint32_t seq = target + 1;
        while (active >= 0 && seq <= e[active].seq) seq += 2;
        uint8_t raw[32];
        buildOtaEntry(seq, OtaState::New, raw);
        writeOtadata(active == 0 ? 1 : 0, raw);
    }

    void markValid(int s)
    {
        for (int i = 0; i < 2; ++i) {
            const OtaEntry e = parseOtaEntry(ota[i]);
            if (e.slot == s && e.state == OtaState::PendingVerify) bootloaderWrites(i, e, 2);
        }
        registry[s] = 1;
        registryVersion[s] = slot[s].version;
    }

    /** From a reset until something stays running or dies early. */
    void boot(Reset reset, int turns = 60)
    {
        for (int turn = 0; turn < turns; ++turn) {
            ++now.boots;
            try {
                if (oneBoot(reset)) return;
                /* it died: the STM or a watchdog in the ESP */
                reset = lastDeath;
            } catch (const Restart &) {
                reset = Reset::Software;
            } catch (const PowerCut &) {
                log.push_back("cut");
                reset = Reset::PowerOn;
            }
        }
        if (turns == 60) FAIL("the board never settles");
    }

    Reset lastDeath = Reset::Crash;

    bool dies(const Img &img, uint8_t self)
    {
        if (img.life == Img::Healthy) return false;
        const std::string who = self == kNoSlot ? "L" : self == 0 ? "A" : "B";
        log.push_back(who + (img.life == Img::HangsEarly ? " hangs" : img.life == Img::BrownsOut ? " browns out" : " crashes"));
        if (img.life == Img::HangsEarly) {
            ++wdTotal;
            lastDeath = Reset::PowerOn;   // the STM pulses EN
        } else {
            lastDeath = img.life == Img::BrownsOut ? Reset::Brownout : Reset::Crash;
        }
        return true;
    }

    /** True: it runs. False: it died. */
    bool oneBoot(Reset reset)
    {
        const int at = bootloader();
        const Img img = at == kFactory ? factory : slot[at];
        const uint8_t self = at == kFactory ? kNoSlot : static_cast<uint8_t>(at);
        now.where = at;
        now.isLauncher = img.kind == Kind::Launcher;
        if (!now.isLauncher) {
            ++entered[at];
            /* fw_slots_init(): the registry follows otadata. */
            uint8_t rolled = kNoSlot;
            if (stateOf(at) != OtaState::PendingVerify && stateOf(at) != OtaState::None) {
                registry[at] = 1;
                registryVersion[at] = img.version;
            }
            if (stateOf(1 - at) == OtaState::Aborted && registry[1 - at] != 2) {
                registry[1 - at] = 2;
                rolled = 1 - at;
            }
            if (img.aware && slotBoot(*this, reset, self, false, rolled)) FAIL("restart() returned");
            log.push_back(at == 0 ? "A" : "B");
            return !dies(img, self);
        }
        log.push_back(at == kFactory ? "L" : at == 0 ? "L@A" : "L@B");
        if (launcherBegin(*this, reset, self, 0)) FAIL("restart() returned");
        if (dies(img, self)) return false;
        LauncherContext ctx;
        ctx.reset = reset;
        ctx.self = self;
        ctx.charge = charging;
        ctx.wdKnown = true;
        ctx.wd = wdTotal;
        now.menu = launcherDecide(*this, ctx);
        if (now.menu.outcome == Outcome::PassCharge) launcherStart(*this, now.menu.slot, self, StartBy::Charge);
        if (now.menu.outcome == Outcome::InstallSelf) {
            markValid(self);
            launcherInstallSelf(*this, self);
            FAIL("the copy did not end in a restart");
        }
        launcherMenuUp(*this);
        return true;
    }

    /* what a person or a firmware does */

    void guarded(const std::function<void()> &f)
    {
        try {
            f();
        } catch (const Restart &) {
            boot(Reset::Software);
        } catch (const PowerCut &) {
            log.push_back("cut");
            boot(Reset::PowerOn);
        }
    }

    void powerUp() { log.push_back("|"); boot(Reset::PowerOn); }
    void countdownEnds()
    {
        REQUIRE(now.isLauncher);
        REQUIRE(now.menu.outcome == Outcome::MenuCountdown);
        guarded([&] { launcherStart(*this, now.menu.slot, kNoSlot, StartBy::Countdown); });
    }
    void pick(uint8_t s)
    {
        REQUIRE(now.isLauncher);
        guarded([&] { launcherStart(*this, s, kNoSlot, StartBy::Person); });
    }
    /** 10 s: the firmware confirms itself. */
    void confirm() { REQUIRE(!now.isLauncher); markValid(now.where); }
    /** 60 s. */
    void goodRun() { confirm(); slotGoodRun(*this, now.where); }
    /** The STM asked: the record, otadata, then the rail goes. */
    void powerOff()
    {
        guarded([&] {
            if (now.isLauncher) launcherOff(*this);
            else if (slot[now.where].aware) slotPowerOff(*this, now.where);
        });
    }
    /** An OTA over USB from the running slot into the other one. */
    void usbUpdate(Img img)
    {
        const int target = 1 - now.where;
        slot[target] = img;
        guarded([&] { otaSetBoot(target); restart(); });
    }
    void dieNow(Reset r)
    {
        if (r == Reset::PowerOn) ++wdTotal;
        boot(r);
    }
    std::string story() const
    {
        std::string s;
        for (const auto &x : log) s += (s.empty() ? "" : " ") + x;
        return s;
    }
};

/** Launcher installed, Studio v1 in A, confirmed and running. */
Board studioInA()
{
    Board b;
    b.slot[0] = {Kind::Firmware, 1};
    b.powerUp();
    REQUIRE(b.now.menu.outcome == Outcome::MenuWaiting);   // nothing ran yet
    b.pick(0);
    REQUIRE(b.now.where == 0);
    b.goodRun();
    b.powerUp();   // the first hand-over: last_good is known from now on
    b.countdownEnds();
    b.goodRun();
    REQUIRE(b.rec().lastGood == 0);
    b.log.clear();
    return b;
}

/** As above with a second firmware in B, which ran last. */
Board studioInB()
{
    Board b = studioInA();
    b.usbUpdate({Kind::Firmware, 2});
    b.goodRun();
    REQUIRE(b.now.where == 1);
    b.log.clear();
    return b;
}

OtaEntry entry(uint32_t seq, OtaState st)
{
    OtaEntry e;
    e.seq = seq;
    e.state = st;
    e.slot = (seq - 1) % 2;
    return e;
}

SlotInput slotIn(Reset r, OtaState own = OtaState::Valid)
{
    SlotInput in;
    in.reset = r;
    in.self = 1;
    in.ota[0] = entry(2, own);
    in.table = true;
    in.launcher = Image::Good;
    return in;
}

LauncherInput launcherIn()
{
    LauncherInput in;
    in.reset = Reset::PowerOn;
    in.images[0].present = in.images[1].present = true;
    in.rec.lastGood = 1;
    in.rec.starts = 1;
    return in;
}

}  // namespace

/* ── Flash formats ───────────────────────────────────────────────────── */

TEST_CASE("otadata entries are the bootloader's")
{
    uint8_t raw[32];
    buildOtaEntry(1, OtaState::Valid, raw);
    // crc32_le(UINT32_MAX, 1): the bytes every ota_data_initial-then-ota_0 board carries
    CHECK(raw[28] == 0x9A);
    CHECK(raw[29] == 0x98);
    CHECK(raw[30] == 0x43);
    CHECK(raw[31] == 0x47);
    CHECK(raw[24] == 2);
    CHECK(raw[4] == 0xFF);
    OtaEntry e = parseOtaEntry(raw);
    CHECK(e.seq == 1);
    CHECK(e.slot == 0);
    CHECK(e.state == OtaState::Valid);
    raw[0] = 2;
    CHECK(parseOtaEntry(raw).state == OtaState::None);
    memset(raw, 0xFF, 32);
    CHECK(parseOtaEntry(raw).state == OtaState::None);
}

TEST_CASE("the launcher is in the table only when the bootloader counts its entry")
{
    CHECK(launcherInTable(table(true).data(), 0xC00));
    CHECK_FALSE(launcherInTable(table(false).data(), 0xC00));

    SECTION("appended behind the MD5 entry")
    {
        auto t = table(false);
        const auto l = hexEntry(0, 0, kLauncherOffset, kLauncherSize, "launcher");
        const auto filler = hexEntry(0x40, 0, 0xE30000, 0x1000, "filler");
        std::copy(l.begin(), l.end(), t.begin() + 9 * 32);
        CHECK_FALSE(launcherInTable(t.data(), t.size()));   // counted out by the MD5 entry
        std::copy(filler.begin(), filler.end(), t.begin() + 10 * 32);
        CHECK(launcherInTable(t.data(), t.size()));

        SECTION("type and subtype not finished")
        {
            t[9 * 32 + 2] = 0xFE;
            CHECK_FALSE(launcherInTable(t.data(), t.size()));
            t[9 * 32 + 2] = 0;
            t[9 * 32 + 3] = 0xFF;
            CHECK_FALSE(launcherInTable(t.data(), t.size()));
        }
        SECTION("the magic not written")
        {
            t[9 * 32] = 0xFF;
            t[9 * 32 + 1] = 0xFF;
            CHECK_FALSE(launcherInTable(t.data(), t.size()));
        }
    }
    SECTION("a factory app elsewhere is not the launcher")
    {
        auto t = table(true);
        t[8 * 32 + 6] = 0xC7;
        CHECK_FALSE(launcherInTable(t.data(), t.size()));
    }
    SECTION("no end")
    {
        auto t = table(true);
        t.resize(10 * 32);
        CHECK_FALSE(launcherInTable(t.data(), t.size()));
    }
    SECTION("blank")
    {
        std::vector<uint8_t> t(0xC00, 0xFF);
        CHECK_FALSE(launcherInTable(t.data(), t.size()));
    }
}

/* ── Single decisions in a slot ──────────────────────────────────────── */

TEST_CASE("the slot rule: all of its conditions")
{
    auto act = [](const SlotInput &in) { return decideSlotBoot(in).action; };
    CHECK(act(slotIn(Reset::PowerOn)) == SlotAction::HandOver);
    CHECK(act(slotIn(Reset::DeepSleep)) == SlotAction::HandOver);
    CHECK(act(slotIn(Reset::Software)) == SlotAction::Stay);
    CHECK(act(slotIn(Reset::Crash)) == SlotAction::Stay);
    CHECK(act(slotIn(Reset::Brownout)) == SlotAction::Stay);
    CHECK(act(slotIn(Reset::Unknown)) == SlotAction::Stay);
    CHECK(act(slotIn(Reset::PowerOn, OtaState::PendingVerify)) == SlotAction::Stay);
    CHECK(act(slotIn(Reset::PowerOn, OtaState::Undefined)) == SlotAction::HandOver);

    SlotInput in = slotIn(Reset::PowerOn);
    in.table = false;
    CHECK(act(in) == SlotAction::Stay);
    in = slotIn(Reset::PowerOn);
    in.launcher = Image::Bad;
    CHECK(act(in) == SlotAction::Stay);
    in.launcher = Image::Unknown;
    CHECK(act(in) == SlotAction::VerifyLauncher);
    CHECK(decideSlotBoot(in).rec == in.rec);
    in.table = false;
    CHECK(act(in) == SlotAction::Stay);   // no table, no reason to verify
}

TEST_CASE("the slot rule's record")
{
    SlotInput in = slotIn(Reset::PowerOn);
    in.rec.lastGood = 0;
    in.rec.trial = 1;
    Record r = decideSlotBoot(in).rec;
    CHECK(r.lastGood == 1);
    CHECK(r.trial == kNoSlot);
    CHECK(r.handing == 1);
    CHECK(r.rr == (uint8_t)Reset::PowerOn);
    CHECK(r.cause == Cause::None);

    SECTION("a hand-over that was cut keeps the slot that began it")
    {
        in.rec.handing = 1;
        CHECK(decideSlotBoot(in).rec.lastGood == 0);
    }
    SECTION("a rollback nobody was told about goes to the launcher")
    {
        in.rolledBack = 0;
        r = decideSlotBoot(in).rec;
        CHECK(r.cause == Cause::TrialFailed);
        CHECK(r.failed == 0);
        CHECK(r.lastGood == 1);
    }
    SECTION("the reset log's reason is good for one start")
    {
        in.reset = Reset::Software;
        in.rec.rr = (uint8_t)Reset::PowerOn;
        CHECK(decideSlotBoot(in).rec.rr == 0);
    }
    SECTION("staying ends a hand-over that never happened")
    {
        in.rec.handing = 1;
        in.reset = Reset::Brownout;
        CHECK(decideSlotBoot(in).rec.handing == 0);
    }
    SECTION("a bad launcher is no longer trusted at power-off")
    {
        in.rec.seen = 1;
        in.launcher = Image::Bad;
        CHECK(decideSlotBoot(in).rec.seen == 0);
    }
}

TEST_CASE("early ends are counted for any cause but a restart on purpose")
{
    for (Reset r : {Reset::PowerOn, Reset::Crash, Reset::Brownout, Reset::Unknown}) {
        SlotInput in = slotIn(r);
        in.rec.run = 1;
        in.rec.shorts = 1;
        CHECK(decideSlotBoot(in).rec.shorts == 2);
        in.rec.shorts = 2;
        const SlotDecision d = decideSlotBoot(in);
        CHECK(d.action == SlotAction::HandOver);
        CHECK(d.rec.cause == Cause::Crash);
        CHECK(d.rec.failed == 1);
        CHECK(d.rec.shorts == 0);
    }
    for (Reset r : {Reset::Software, Reset::DeepSleep}) {
        SlotInput in = slotIn(r);
        in.rec.run = 1;
        in.rec.shorts = 2;
        CHECK(decideSlotBoot(in).rec.shorts == 2);
        CHECK(decideSlotBoot(in).rec.cause == Cause::None);
    }
    SlotInput in = slotIn(Reset::Crash);
    in.rec.run = 0;   // another firmware's run
    in.rec.shorts = 2;
    CHECK(decideSlotBoot(in).rec.shorts == 0);
    CHECK(decideSlotBoot(in).action == SlotAction::Stay);
}

TEST_CASE("a boot into the soft-off gate opens no run")
{
    SlotInput in = slotIn(Reset::Software);
    CHECK(decideSlotBoot(in).rec.run == 1);
    in.dark = true;
    CHECK(decideSlotBoot(in).rec.run == kNoSlot);
}

TEST_CASE("power-off erases otadata only for a launcher that is known to work")
{
    SlotInput in = slotIn(Reset::Unknown);
    in.rec.run = 1;
    in.rec.shorts = 2;
    CHECK(decidePowerOff(in).action == SlotAction::Stay);
    CHECK(decidePowerOff(in).rec.run == kNoSlot);
    CHECK(decidePowerOff(in).rec.shorts == 0);
    in.rec.seen = 1;
    CHECK(decidePowerOff(in).action == SlotAction::HandOver);
    in.launcher = Image::Bad;
    CHECK(decidePowerOff(in).action == SlotAction::Stay);
    in.launcher = Image::Good;
    in.ota[1] = entry(3, OtaState::New);   // an update waits for its first start
    CHECK(decidePowerOff(in).action == SlotAction::Stay);
    CHECK(decideRequest(in, Cause::User, 0).action == SlotAction::Stay);
    in.ota[1] = {};
    CHECK(decidePowerOff(in).rec.lastGood == 1);
    in.table = false;
    CHECK(decidePowerOff(in).action == SlotAction::Stay);
    in.table = true;
    in.ota[0].state = OtaState::PendingVerify;
    CHECK(decidePowerOff(in).action == SlotAction::Stay);
    CHECK(decideRequest(in, Cause::User, 0).action == SlotAction::Stay);
    in.ota[0].state = OtaState::Valid;
    CHECK(decideRequest(in, Cause::User, 0).action == SlotAction::HandOver);
}

TEST_CASE("a slot started in place of the one otadata names")
{
    SlotInput in = slotIn(Reset::Software);
    in.ota[1] = entry(3, OtaState::Valid);   // names slot 0, slot 1 runs
    SlotDecision d = decideSlotBoot(in);
    CHECK(d.action == SlotAction::HandOver);
    CHECK(d.rec.cause == Cause::Crash);
    CHECK(d.rec.failed == 0);
    CHECK(d.rec.lastGood == 1);
    in.reset = Reset::Brownout;
    CHECK(decideSlotBoot(in).action == SlotAction::Stay);
    in.reset = Reset::Software;
    in.ota[1].state = OtaState::Aborted;     // a rollback, told by fw_slots
    CHECK(decideSlotBoot(in).action == SlotAction::Stay);
}

TEST_CASE("the entry in charge is erased last")
{
    OtaEntry e[2] = {entry(3, OtaState::Valid), entry(2, OtaState::Valid)};
    CHECK(firstSectorToErase(e) == 1);
    e[1] = entry(4, OtaState::Valid);
    CHECK(firstSectorToErase(e) == 0);
    e[1].state = OtaState::Aborted;
    CHECK(firstSectorToErase(e) == 1);
}

/* ── Single decisions in the launcher ────────────────────────────────── */

TEST_CASE("what the launcher opens with")
{
    LauncherInput in = launcherIn();
    CHECK(decideLauncher(in).outcome == Outcome::MenuCountdown);
    CHECK(decideLauncher(in).slot == 1);

    SECTION("nothing ran yet, or it is gone")
    {
        in.rec.lastGood = kNoSlot;
        CHECK(decideLauncher(in).outcome == Outcome::MenuWaiting);
        in.rec.lastGood = 1;
        in.images[1].present = false;
        CHECK(decideLauncher(in).outcome == Outcome::MenuWaiting);
        in.images[1] = {true, true};
        CHECK(decideLauncher(in).outcome == Outcome::MenuWaiting);
    }
    SECTION("opened from a firmware, once")
    {
        in.rec.cause = Cause::User;
        in.rec.want = 1;
        const LauncherDecision d = decideLauncher(in);
        CHECK(d.outcome == Outcome::MenuWaiting);
        CHECK(d.want == 1);
        CHECK(d.cause == Cause::User);
        in.rec = d.rec;
        CHECK(decideLauncher(in).outcome == Outcome::MenuCountdown);
        CHECK(decideLauncher(in).want == 0);
    }
    SECTION("a failure stays until a firmware is started")
    {
        in.rec.cause = Cause::Crash;
        in.rec.failed = 1;
        LauncherDecision d = decideLauncher(in);
        CHECK(d.outcome == Outcome::DidNotStart);
        CHECK(d.slot == 1);
        in.rec = d.rec;
        d = decideLauncher(in);
        CHECK(d.outcome == Outcome::DidNotStart);
        CHECK(planStart(0, true, StartBy::Person, in.ota, d.rec).rec.cause == Cause::None);
    }
    SECTION("the STM reset a silent firmware")
    {
        in.rec.handing = 1;
        in.rec.wd = 4;
        in.wdKnown = true;
        in.wd = 5;
        LauncherDecision d = decideLauncher(in);
        CHECK(d.outcome == Outcome::DidNotStart);
        CHECK(d.slot == 1);
        CHECK(d.rec.cause == Cause::Watchdog);
        CHECK(d.rec.wd == 5);
        in.rec.starts = 2;   // the reset may have been the launcher's own
        CHECK(decideLauncher(in).outcome == Outcome::MenuCountdown);
        in.rec.starts = 1;
        in.rec.handing = 0;  // and here no slot ran in between
        CHECK(decideLauncher(in).outcome == Outcome::MenuCountdown);
        in.rec.handing = 1;
        in.wd = 0;           // the STM restarted
        d = decideLauncher(in);
        CHECK(d.outcome == Outcome::MenuCountdown);
        CHECK(d.rec.wd == 0);
        in.wd = 5;
        in.wdKnown = false;  // the STM does not answer
        d = decideLauncher(in);
        CHECK(d.outcome == Outcome::MenuCountdown);
        CHECK(d.rec.wd == 4);
    }
    SECTION("a trial that was aborted")
    {
        in.ota[0] = entry(1, OtaState::Aborted);
        const LauncherDecision d = decideLauncher(in);
        CHECK(d.outcome == Outcome::DidNotStart);
        CHECK(d.slot == 0);
        CHECK(d.rolledBack == 0);
        CHECK(d.eraseOtadata);
        CHECK(d.rec.lastGood == 1);
    }
    SECTION("a charge wake goes on to the firmware that draws it")
    {
        in.charge = true;
        CHECK(decideLauncher(in).outcome == Outcome::PassCharge);
        in.rec.cause = Cause::TrialFailed;
        in.rec.failed = 0;
        const LauncherDecision d = decideLauncher(in);
        CHECK(d.outcome == Outcome::PassCharge);
        CHECK(d.slot == 1);
        CHECK(planStart(1, true, StartBy::Charge, in.ota, d.rec).rec.cause == Cause::TrialFailed);
        in.rec.failed = 1;   // that very firmware does not start
        CHECK(decideLauncher(in).outcome == Outcome::DidNotStart);
    }
}

TEST_CASE("the launcher's way out")
{
    const SlotImage both[2] = {{true, false}, {true, false}};
    const SlotImage second[2] = {{false, false}, {true, false}};
    const SlotImage none[2] = {};
    const SlotImage own[2] = {{true, false}, {true, true}};
    Record r;
    r.lastGood = 1;
    CHECK(escapeSlot(1, true, kNoSlot, r, both) == kNoSlot);
    CHECK(escapeSlot(2, true, kNoSlot, r, both) == kNoSlot);
    CHECK(escapeSlot(3, true, kNoSlot, r, both) == 1);
    CHECK(escapeSlot(1, false, kNoSlot, r, both) == 0);   // no NVS: nobody knows which ran
    CHECK(escapeSlot(1, false, kNoSlot, r, second) == 1);
    CHECK(escapeSlot(3, true, kNoSlot, r, none) == kNoSlot);
    CHECK(escapeSlot(3, true, kNoSlot, r, own) == 0);     // a launcher is no way out
    r.cause = Cause::Crash;
    r.failed = 1;                                         // the last one does not start either
    CHECK(escapeSlot(3, true, kNoSlot, r, both) == 0);
    CHECK(escapeSlot(3, true, kNoSlot, r, second) == 1);
    r.lastGood = kNoSlot;
    CHECK(escapeSlot(3, true, kNoSlot, r, second) == 1);
}

TEST_CASE("countdown")
{
    using S = Countdown::State;
    Countdown c(100);
    CHECK(c.update(100, 0, 7) == S::Running);
    CHECK(c.leftMs(4100) == 6000);
    SECTION("runs out") { CHECK(c.update(10099, 0, 7) == S::Running); CHECK(c.update(10100, 0, 7) == S::Expired); }
    SECTION("a pad stops it for good")
    {
        CHECK(c.update(3000, 1, 7) == S::Stopped);
        CHECK(c.update(20000, 0, 7) == S::Stopped);
    }
    SECTION("the encoder too") { CHECK(c.update(3000, 0, 8) == S::Stopped); }
    SECTION("a pad stuck since power-up does not")
    {
        Countdown s(0);
        CHECK(s.update(0, 0x8000, 0) == S::Running);
        CHECK(s.update(9000, 0x8000, 0) == S::Running);
        CHECK(s.update(10000, 0x8000, 0) == S::Expired);
    }
    SECTION("letting go of it does")
    {
        Countdown s(0);
        CHECK(s.update(0, 0x8000, 0) == S::Running);
        CHECK(s.update(100, 0, 0) == S::Stopped);
    }
    SECTION("the clock wraps")
    {
        Countdown w(0xFFFFFF00u);
        CHECK(w.update(0xFFFFFF00u, 0, 0) == S::Running);
        CHECK(w.update(0x00000100u, 0, 0) == S::Running);
        CHECK(w.update(0xFFFFFF00u + kCountdownMs, 0, 0) == S::Expired);
    }
}

/* ── Sequences ───────────────────────────────────────────────────────── */

TEST_CASE("three normal power-ups in a row, the countdown running out each time")
{
    Board b = studioInA();
    for (int i = 0; i < 3; ++i) {
        const bool cleanOff = GENERATE(true, false);
        if (cleanOff) b.powerOff();
        b.log.clear();
        b.powerUp();
        CHECK(b.now.menu.outcome == Outcome::MenuCountdown);
        CHECK(b.story() == (cleanOff ? "| L" : "| L"));
        b.countdownEnds();
        CHECK(b.now.where == 0);
        CHECK(b.stateOf(0) == OtaState::Valid);   // no new trial for a firmware that confirmed
        CHECK(b.rec().starts == 0);
        b.goodRun();
    }
}

TEST_CASE("quick power cycles are not failures when the board is switched off properly")
{
    Board b = studioInA();
    for (int i = 0; i < 5; ++i) {
        b.powerOff();
        b.powerUp();
        REQUIRE(b.now.menu.outcome == Outcome::MenuCountdown);
        b.countdownEnds();   // and off again before 60 s
    }
}

TEST_CASE("a battery pulled three times within a minute counts as did not start")
{
    Board b = studioInA();
    b.powerUp();
    for (int i = 0; i < 3; ++i) {
        REQUIRE(b.now.menu.outcome == Outcome::MenuCountdown);
        b.countdownEnds();
        b.powerUp();
    }
    CHECK(b.now.menu.outcome == Outcome::DidNotStart);
    CHECK(b.now.menu.slot == 0);
}

TEST_CASE("USB update A to B, then power-up: B starts, the update does not vanish")
{
    Board b = studioInA();
    b.usbUpdate({Kind::Firmware, 2});
    CHECK(b.now.where == 1);
    b.confirm();
    const bool cleanOff = GENERATE(true, false);
    if (cleanOff) b.powerOff();
    b.powerUp();
    REQUIRE(b.now.menu.outcome == Outcome::MenuCountdown);
    CHECK(b.now.menu.slot == 1);
    b.countdownEnds();
    CHECK(b.now.where == 1);

    // and the next update, back into A
    b.goodRun();
    b.usbUpdate({Kind::Firmware, 3});
    CHECK(b.now.where == 0);
    b.confirm();
    b.powerUp();
    CHECK(b.now.menu.slot == 0);
}

TEST_CASE("USB update, power cut before the new firmware confirmed itself")
{
    Board b = studioInA();
    b.usbUpdate({Kind::Firmware, 2});
    b.log.clear();
    b.powerUp();   // B is aborted, A starts, A hands over with the news
    CHECK(b.story() == "| L");
    CHECK(b.now.menu.outcome == Outcome::DidNotStart);
    CHECK(b.now.menu.slot == 1);
    CHECK(b.rec().lastGood == 0);
}

TEST_CASE("power cut at every write of a hand-over: the same firmware is offered")
{
    const bool viaPowerOff = GENERATE(false, true);
    int cuts = 0;
    for (int cut = 1;; ++cut) {
        Board b = studioInB();   // both sectors hold an entry, A's is the older one
        b.cutAfter = cut;
        if (viaPowerOff) b.powerOff();
        if (!b.now.isLauncher) b.powerUp();
        INFO("cut after write " << cut << ": " << b.story());
        REQUIRE(b.now.isLauncher);
        CHECK(b.now.menu.outcome == Outcome::MenuCountdown);
        CHECK(b.now.menu.slot == 1);
        const bool wasCut = b.cutAfter == -1;
        b.cutAfter = -1;
        b.countdownEnds();
        CHECK(b.now.where == 1);
        if (!wasCut) break;
        ++cuts;
    }
    CHECK(cuts >= 4);
}

TEST_CASE("a cut between the two sector erases, the older entry surviving")
{
    Board b = studioInB();
    // what decideSlotBoot wrote, and the newer entry erased first
    b.nvs[(int)Key::LastGood] = 1;
    b.nvs[(int)Key::Handing] = 1;
    b.nvs[(int)Key::Run] = kNoSlot;
    const OtaEntry e[2] = {parseOtaEntry(b.ota[0]), parseOtaEntry(b.ota[1])};
    memset(b.ota[newestOtaEntry(e)], 0xFF, 32);
    b.powerUp();
    CHECK(b.now.menu.outcome == Outcome::MenuCountdown);
    CHECK(b.now.menu.slot == 1);
}

TEST_CASE("the same cut with a kit in the other slot that knows no slot rule")
{
    for (int cut = 1; cut < 30; ++cut) {
        Board b = studioInB();
        b.slot[0].aware = false;
        b.cutAfter = cut;
        b.powerUp();
        INFO("cut after write " << cut << ": " << b.story());
        REQUIRE(b.now.isLauncher);
        CHECK(b.now.menu.slot == 1);
    }
}

TEST_CASE("switched off after an update, before its first start")
{
    Board b = studioInA();
    b.slot[1] = {Kind::Firmware, 2};
    b.otaSetBoot(1);   // OTA_END, and the restart never comes
    b.powerOff();
    b.powerUp();
    CHECK(b.now.where == 1);
    b.confirm();
    b.powerUp();
    CHECK(b.now.menu.slot == 1);
}

TEST_CASE("the launcher taken away while the firmware runs")
{
    Board b = studioInB();
    b.powerUp();
    b.countdownEnds();   // the launcher started it, `seen` is set
    b.goodRun();
    b.factory = Img{};
    b.powerOff();
    b.powerUp();
    CHECK(b.now.where == 1);
}

TEST_CASE("a trial that hangs")
{
    SECTION("started from the launcher")
    {
        Board b = studioInA();
        b.slot[1] = {Kind::Firmware, 2, true, Img::HangsEarly};
        b.powerUp();
        b.log.clear();
        b.pick(1);
        CHECK(b.story() == "B B hangs L");
        CHECK(b.now.menu.outcome == Outcome::DidNotStart);
        CHECK(b.now.menu.slot == 1);
        CHECK(b.rec().lastGood == 0);
        CHECK(b.registry[1] == 2);
        // off and on: still said, no countdown into anything
        b.powerOff();
        b.powerUp();
        CHECK(b.now.menu.outcome == Outcome::DidNotStart);
        b.pick(0);
        CHECK(b.now.where == 0);
        b.goodRun();
        b.powerUp();
        CHECK(b.now.menu.outcome == Outcome::MenuCountdown);
        CHECK(b.now.menu.slot == 0);
    }
    SECTION("installed from the running slot")
    {
        Board b = studioInA();
        b.usbUpdate({Kind::Firmware, 2, true, Img::HangsEarly});
        CHECK(b.now.menu.outcome == Outcome::DidNotStart);
        CHECK(b.now.menu.slot == 1);
        CHECK(b.rec().lastGood == 0);
    }
    SECTION("crashes instead: back to the old firmware, which says so itself")
    {
        Board b = studioInA();
        b.usbUpdate({Kind::Firmware, 2, true, Img::CrashesEarly});
        CHECK_FALSE(b.now.isLauncher);
        CHECK(b.now.where == 0);
    }
}

TEST_CASE("a confirmed firmware that starts to hang")
{
    Board b = studioInA();
    b.powerUp();
    b.slot[0].life = Img::HangsEarly;
    b.log.clear();
    b.countdownEnds();
    CHECK(b.story() == "A A hangs L");
    CHECK(b.now.menu.outcome == Outcome::DidNotStart);
    CHECK(b.now.menu.slot == 0);
}

TEST_CASE("a confirmed firmware that starts to crash ends in the launcher after three")
{
    Board b = studioInA();
    b.powerUp();
    b.slot[0].life = Img::CrashesEarly;
    b.log.clear();
    b.countdownEnds();
    CHECK(b.story() == "A A crashes A A crashes A A crashes L");
    CHECK(b.now.menu.outcome == Outcome::DidNotStart);
    CHECK(b.now.menu.slot == 0);
}

TEST_CASE("a crash after an hour restarts the same firmware")
{
    Board b = studioInA();
    for (int i = 0; i < 5; ++i) {
        b.dieNow(Reset::Crash);
        CHECK(b.now.where == 0);
        CHECK_FALSE(b.now.isLauncher);
        b.goodRun();
    }
    b.dieNow(Reset::PowerOn);   // a hang after an hour: the STM resets it
    CHECK(b.now.menu.outcome == Outcome::DidNotStart);
}

TEST_CASE("launcher image present but no table entry, the firmware in B")
{
    Board b = studioInB();
    b.tab = table(false);   // idf.py flash of a kit, or a cut set-up
    SECTION("the kit's own flash leaves otadata alone")
    {
        for (int i = 0; i < 3; ++i) {
            b.log.clear();
            b.powerUp();
            CHECK(b.story() == "| B");
            CHECK(b.now.where == 1);
            b.goodRun();
            b.powerOff();
        }
    }
    SECTION("the switch-off right after the table went")
    {
        b.powerOff();   // the launcher had started B: `seen` is set
        CHECK(b.stateOf(1) == OtaState::Valid);
        b.powerUp();
        CHECK(b.now.where == 1);
    }
    SECTION("an entry that is not finished")
    {
        const auto l = hexEntry(0xFE, 0, kLauncherOffset, kLauncherSize, "launcher");
        const auto filler = hexEntry(0x40, 0, 0xE30000, 0x1000, "filler");
        std::copy(l.begin(), l.end(), b.tab.begin() + 9 * 32);
        std::copy(filler.begin(), filler.end(), b.tab.begin() + 10 * 32);
        b.powerUp();
        CHECK(b.now.where == 1);
        b.goodRun();
        b.tab[9 * 32 + 2] = 0;   // finished
        b.powerUp();
        CHECK(b.now.menu.outcome == Outcome::MenuCountdown);
        CHECK(b.now.menu.slot == 1);
    }
}

TEST_CASE("a damaged launcher keeps the firmware running")
{
    Board b = studioInB();
    b.factory = Img{Kind::Garbage};
    b.powerUp();   // the rule verifies, stays, and forgets that the launcher worked
    CHECK(b.now.where == 1);
    b.goodRun();
    b.powerOff();
    CHECK(b.stateOf(1) == OtaState::Valid);
    b.powerUp();
    CHECK(b.now.where == 1);
}

TEST_CASE("brownout loop: no erases, the launcher after three, then nothing starts by itself")
{
    Board b = studioInA();
    b.powerUp();
    b.countdownEnds();
    const int erases = b.erases;
    b.boot(Reset::Brownout);
    CHECK(b.now.where == 0);
    b.boot(Reset::Brownout);
    CHECK(b.now.where == 0);
    CHECK(b.erases == erases);
    const int writes = b.writes;
    b.boot(Reset::Brownout);
    CHECK(b.now.isLauncher);
    CHECK(b.now.menu.outcome == Outcome::DidNotStart);
    CHECK(b.writes - writes < 20);
    // the supply keeps failing in the launcher: it stays there
    for (int i = 0; i < 10; ++i) {
        b.boot(Reset::Brownout);
        CHECK(b.now.menu.outcome == Outcome::DidNotStart);
    }
    CHECK(b.erases == erases + 2);
}

TEST_CASE("a launcher that crashes or hangs before its menu lets a firmware start")
{
    Board b = studioInB();
    b.factory.life = GENERATE(Img::CrashesEarly, Img::HangsEarly);
    b.log.clear();
    b.powerUp();
    CHECK(b.now.where == 1);
    CHECK_FALSE(b.now.isLauncher);
    CHECK(b.stateOf(1) == OtaState::Valid);
    // two failed starts, the third goes on: within the STM's three resets
    CHECK(std::count(b.log.begin(), b.log.end(), "L") == 3);
    b.goodRun();
    b.factory.life = Img::Healthy;
    b.powerUp();
    CHECK(b.now.menu.outcome == Outcome::MenuCountdown);
    CHECK(b.now.menu.slot == 1);
}

TEST_CASE("a firmware started past a failed launcher does not send the board back at power-off")
{
    Board b = studioInB();
    b.powerUp();
    b.countdownEnds();
    b.factory.life = Img::CrashesEarly;
    b.powerUp();
    REQUIRE(b.now.where == 1);
    b.goodRun();
    b.powerOff();
    CHECK(b.stateOf(1) == OtaState::Valid);
}

TEST_CASE("the launcher and the last firmware both crash: the other firmware gets its turn")
{
    Board b = studioInB();
    b.factory.life = Img::CrashesEarly;
    b.slot[1].life = Img::CrashesEarly;
    b.powerUp();
    CHECK(b.now.where == 0);
}

TEST_CASE("a supply that fails everywhere: the erases stop")
{
    Board b = studioInA();
    b.powerUp();
    b.factory.life = b.slot[0].life = Img::BrownsOut;
    const int erases = b.erases;
    const int writes = b.writes;
    b.boot(Reset::Brownout, 200);
    CHECK(b.erases - erases <= 4);
    CHECK(b.writes - writes < 40);
}

TEST_CASE("the count that needs no NVS")
{
    Board b = studioInA();
    b.powerUp();
    b.nvs[(int)Key::Starts] = 0;
    CHECK_THROWS_AS(launcherBegin(b, Reset::Crash, kNoSlot, 3), Restart);
    CHECK_FALSE(launcherBegin(b, Reset::Crash, kNoSlot, 1));
}

TEST_CASE("a launcher without NVS starts a firmware and erases nothing")
{
    Board b = studioInA();
    b.powerUp();
    b.nvsOk = false;
    b.powerUp();
    CHECK(b.now.where == 0);
    CHECK_FALSE(b.now.isLauncher);
    b.confirm();
    b.powerUp();   // the slot cannot record a hand-over, so it stays
    CHECK(b.now.where == 0);
}

TEST_CASE("the firmware's image is damaged, the other slot has an entry of its own")
{
    Board b = studioInB();
    b.slot[1] = Img{Kind::Garbage};
    b.powerUp();
    CHECK(b.now.menu.outcome == Outcome::DidNotStart);
    CHECK(b.now.menu.slot == 1);
    CHECK(b.rec().lastGood == 0);
}

TEST_CASE("the firmware's image is damaged")
{
    Board b = studioInB();
    b.powerUp();
    SECTION("the other slot holds one: the bootloader takes it, it hands over")
    {
        b.slot[1] = Img{Kind::Garbage};
        b.countdownEnds();
        CHECK(b.now.isLauncher);
        CHECK(b.now.menu.outcome == Outcome::DidNotStart);
        CHECK(b.now.menu.slot == 1);
        b.pick(0);
        CHECK(b.now.where == 0);
    }
    SECTION("nothing else to start")
    {
        b.slot[0] = Img{};
        b.slot[1] = Img{Kind::Garbage};
        b.countdownEnds();
        CHECK(b.now.menu.outcome == Outcome::DidNotStart);
        CHECK(b.now.menu.slot == 1);
    }
}

TEST_CASE("the charge screen")
{
    Board b = studioInA();
    b.powerOff();
    b.charging = true;
    b.powerUp();
    CHECK(b.now.where == 0);
    CHECK_FALSE(b.now.isLauncher);
    b.charging = false;
    b.guarded([&] { slotRequest(b, 0, Cause::None, 0); });   // the button on the charge screen
    CHECK(b.now.menu.outcome == Outcome::MenuCountdown);
    CHECK(b.now.menu.slot == 0);

    SECTION("a firmware that did not start is still said after a charge")
    {
        b.slot[1] = {Kind::Firmware, 2, true, Img::CrashesEarly};
        b.pick(1);
        REQUIRE(b.now.menu.outcome == Outcome::DidNotStart);
        b.powerOff();
        b.charging = true;
        b.powerUp();
        CHECK(b.now.where == 0);
        b.charging = false;
        b.guarded([&] { slotRequest(b, 0, Cause::None, 0); });
        CHECK(b.now.menu.outcome == Outcome::DidNotStart);
        CHECK(b.now.menu.slot == 1);
    }
}

TEST_CASE("the launcher asked for from a firmware")
{
    Board b = studioInA();
    b.guarded([&] { slotRequest(b, 0, Cause::User, 1); });
    CHECK(b.now.menu.outcome == Outcome::MenuWaiting);
    CHECK(b.now.menu.want == 1);
    b.powerOff();
    b.powerUp();
    CHECK(b.now.menu.outcome == Outcome::MenuCountdown);
}

TEST_CASE("the launcher updates itself through a slot")
{
    Board b = studioInA();
    b.powerUp();
    b.slot[1] = {Kind::Launcher, 2};
    b.log.clear();
    b.pick(1);
    CHECK(b.story() == "L@B L");
    CHECK(b.factory.version == 2);
    CHECK(b.now.menu.outcome == Outcome::MenuWaiting);
    CHECK(b.now.menu.cause == Cause::LauncherUpdated);
    CHECK(b.rec().lastGood == 0);
    b.powerUp();
    CHECK(b.now.menu.outcome == Outcome::MenuCountdown);
    CHECK(b.now.menu.slot == 0);
    b.countdownEnds();
    CHECK(b.now.where == 0);
}

TEST_CASE("a trial crashes and the power goes at any write after it: never forgotten once it ran")
{
    for (int cut = 1;; ++cut) {
        Board b = studioInA();
        b.powerUp();
        b.slot[1] = {Kind::Firmware, 2, true, Img::CrashesEarly};
        const int before = b.entered[1];
        b.cutAfter = cut;
        b.pick(1);
        INFO("cut after write " << cut << ": " << b.story());
        const bool wasCut = b.cutAfter == -1;
        b.cutAfter = -1;
        if (b.entered[1] > before && b.now.isLauncher) {
            CHECK(b.now.menu.outcome == Outcome::DidNotStart);
            CHECK(b.now.menu.slot == 1);
        }
        if (!wasCut) break;
    }
}

TEST_CASE("a new build in the slot of a failed trial is not blamed for the old one")
{
    int falseRollbacks = 0;
    for (int cut = 1;; ++cut) {
        Board b = studioInA();
        b.powerUp();
        b.slot[1] = {Kind::Firmware, 2, true, Img::CrashesEarly};
        b.pick(1);
        REQUIRE(b.now.menu.outcome == Outcome::DidNotStart);
        b.slot[1] = {Kind::Firmware, 3};
        b.registry[1] = 0;
        const int before = b.entered[1];
        b.cutAfter = cut;
        b.pick(1);
        INFO("cut after write " << cut << ": " << b.story());
        if (b.cutAfter != -1) break;
        falseRollbacks += b.entered[1] == before && b.registry[1] == 2;
    }
    /* One moment is left: after the bootloader's mark, before the firmware's
     * first line. The next start cannot tell it from a trial that failed. */
    CHECK(falseRollbacks <= 1);
}

TEST_CASE("the new launcher is a bad one: the old one stays")
{
    Board b = studioInA();
    b.powerUp();
    b.slot[1] = {Kind::Launcher, 2, true, GENERATE(Img::CrashesEarly, Img::HangsEarly)};
    b.pick(1);
    CHECK(b.factory.version == 1);
    CHECK(b.now.where == kFactory);
    CHECK(b.now.menu.outcome == Outcome::DidNotStart);
    CHECK(b.now.menu.slot == 1);
    CHECK(b.rec().lastGood == 0);
    b.pick(0);
    CHECK(b.now.where == 0);
}

TEST_CASE("power cut at every write of a launcher's self-update")
{
    int cuts = 0, updated = 0;
    for (int cut = 1;; ++cut) {
        Board b = studioInA();
        b.powerUp();
        b.slot[1] = {Kind::Launcher, 2};
        b.cutAfter = cut;
        b.pick(1);
        INFO("cut after write " << cut << ": " << b.story());
        REQUIRE(b.now.isLauncher);
        CHECK(b.now.where == kFactory);
        CHECK(b.factory.loads());
        CHECK(b.rec().lastGood == 0);
        updated += b.factory.version == 2;
        const bool wasCut = b.cutAfter == -1;
        b.cutAfter = -1;
        b.pick(0);
        CHECK(b.now.where == 0);
        if (!wasCut) break;
        ++cuts;
    }
    CHECK(cuts >= 8);
    CHECK(updated > cuts / 2);
}

TEST_CASE("the first launcher on a board whose table has none")
{
    int cuts = 0;
    for (int cut = 1;; ++cut) {
        Board b = studioInA();
        b.tab = table(false);
        b.factory = Img{};
        b.slot[0].aware = GENERATE(true, false);
        b.powerUp();
        REQUIRE(b.now.where == 0);
        b.confirm();
        CHECK_FALSE(launcherPresent(b));
        b.cutAfter = cut;
        b.usbUpdate({Kind::Launcher, 1});
        INFO("cut after write " << cut << ": " << b.story());
        const bool wasCut = b.cutAfter == -1;
        b.cutAfter = -1;
        if (b.now.where == 0) {   // cut before otadata named the launcher's slot, or its trial was cut
            CHECK_FALSE(b.now.isLauncher);
        } else {
            REQUIRE(b.now.where == kFactory);
            CHECK(b.factory.version == 1);
            CHECK(launcherPresent(b));
            if (!wasCut) CHECK(b.now.menu.outcome == Outcome::MenuWaiting);
            b.pick(0);
            CHECK(b.now.where == 0);
        }
        if (!wasCut) { CHECK(b.factory.version == 1); break; }
        ++cuts;
    }
    CHECK(cuts >= 60);
}

TEST_CASE("a table the launcher's entry may not go into")
{
    auto index = [](const std::vector<uint8_t> &t) {
        TableScan scan;
        for (size_t at = 0; at + 32 <= t.size() && scan.feed(&t[at]); at += 32) {}
        return scan.appendIndex();
    };
    std::vector<uint8_t> t = table(false);
    CHECK(index(t) == 9);
    CHECK(index(table(true)) == -1);

    uint8_t rows[kTableRows][32];
    launcherTableRows(rows);
    const auto asTool = hexEntry(0, 0, kLauncherOffset, kLauncherSize, "launcher");
    CHECK(std::equal(rows[0], rows[0] + 32, asTool.begin()));

    SECTION("bytes of somebody else behind the end")
    {
        Board b = studioInA();
        b.tab = table(false);
        b.tab[(9 + GENERATE(0, 1, 2)) * 32 + 20] = 0x12;
        const auto before = b.tab;
        b.slot[1] = {Kind::Launcher, 1};
        CHECK(launcherInstallSelf(b, 1) == Install::NoTable);
        CHECK(b.tab == before);
    }
    SECTION("something else is where it goes")
    {
        auto other = table(false);
        const auto row = hexEntry(1, 0x81, kLauncherOffset + kLauncherSize - 0x1000, 0x10000, "mine");
        std::copy(row.begin(), row.end(), &other[7 * 32]);
        CHECK(index(other) == -1);
    }
    SECTION("full")
    {
        auto full = table(false);
        for (size_t i = 9; i < kTableEntries - 2; ++i) {
            const auto row = hexEntry(1, 0x81, 0x900000, 0x1000, "x");
            std::copy(row.begin(), row.end(), &full[i * 32]);
        }
        CHECK(index(full) == -1);
    }
}

TEST_CASE("a copy of the launcher that comes out damaged")
{
    Board b = studioInA();
    b.powerUp();
    b.slot[1] = {Kind::Launcher, 2};
    SECTION("once")
    {
        b.badCopies = 1;
        b.pick(1);
        CHECK(b.factory.version == 2);
        CHECK(b.now.where == kFactory);
    }
    SECTION("always: the slot keeps running and stays in charge")
    {
        b.otaSetBoot(1);
        b.bootloader();
        b.markValid(1);
        b.badCopies = 2;
        CHECK(launcherInstallSelf(b, 1) == Install::CopyFailed);
        CHECK(b.stateOf(1) == OtaState::Valid);
    }
}

TEST_CASE("every start of the launcher in the slot ends before its copy is done")
{
    Board b = studioInA();
    b.powerUp();
    b.slot[1] = {Kind::Launcher, 2};
    b.otaSetBoot(1);
    b.bootloader();
    b.markValid(1);
    b.factory = Img{Kind::Garbage};   // the copy erased the old one
    const Reset how = GENERATE(Reset::PowerOn, Reset::Brownout, Reset::Crash);
    INFO("reset " << (int)how);

    SECTION("a few times: it copies again")
    {
        for (int i = 0; i < 6; ++i) CHECK_FALSE(launcherBegin(b, how, 1, 0));
        b.boot(how);
        CHECK(b.factory.version == 2);
        CHECK(b.now.where == kFactory);
    }
    SECTION("always: the firmware in the other slot starts")
    {
        int starts = 1;
        try {
            for (; starts < 40; ++starts) launcherBegin(b, how, 1, 0);
        } catch (const Restart &) {
        }
        CHECK(starts == kMaxCopyStarts);
        const OtaEntry e[2] = {parseOtaEntry(b.ota[0]), parseOtaEntry(b.ota[1])};
        REQUIRE(newestOtaEntry(e) >= 0);
        CHECK(e[newestOtaEntry(e)].slot == 0);
    }
}

TEST_CASE("a copy that keeps failing ends in the last firmware")
{
    Board b = studioInA();
    b.powerUp();
    b.slot[1] = {Kind::Launcher, 2};
    // confirmed in the slot, then every copy dies: the installed one is gone
    b.otaSetBoot(1);
    b.bootloader();
    b.markValid(1);
    b.factory = Img{Kind::Garbage};
    b.slot[1].life = Img::CrashesEarly;
    b.log.clear();
    b.boot(Reset::Crash);
    CHECK(b.now.where == 0);
    CHECK_FALSE(b.now.isLauncher);
    b.goodRun();
    b.powerUp();
    CHECK(b.now.where == 0);   // no launcher to hand over to
}

TEST_CASE("power cut at every write of a start from the launcher")
{
    for (int cut = 1;; ++cut) {
        Board b = studioInB();
        b.powerUp();
        b.cutAfter = cut;
        b.pick(0);
        const bool wasCut = b.cutAfter == -1;
        b.cutAfter = -1;
        INFO("cut after write " << cut << ": " << b.story());
        if (b.now.isLauncher) {
            CHECK((b.now.menu.outcome == Outcome::MenuCountdown || b.now.menu.outcome == Outcome::DidNotStart));
            b.pick(0);
        }
        CHECK(b.now.where == 0);
        if (!wasCut) break;
    }
}

TEST_CASE("power cut at every write of a trial's start: no failure that never happened")
{
    int falseFailures = 0;
    for (int cut = 1;; ++cut) {
        Board b = studioInA();
        b.slot[1] = {Kind::Firmware, 2};
        b.powerUp();
        b.cutAfter = cut;
        b.pick(1);
        const bool wasCut = b.cutAfter == -1;
        b.cutAfter = -1;
        INFO("cut after write " << cut << ": " << b.story());
        CHECK(b.rec().lastGood == 0);
        const bool failed = b.now.isLauncher && b.now.menu.outcome == Outcome::DidNotStart;
        if (!failed) CHECK(b.registry[1] != 2);
        falseFailures += failed && b.entered[1] == 0;
        if (!wasCut) break;
    }
    // The one between the bootloader's mark and the firmware's first line.
    CHECK(falseFailures <= 1);
}

TEST_CASE("power cut at every write of a start after a failure: the old failure is not told again")
{
    for (int cut = 1;; ++cut) {
        Board b = studioInA();
        b.slot[1] = {Kind::Firmware, 2, true, Img::HangsEarly};
        b.powerUp();
        b.pick(1);
        REQUIRE(b.now.menu.outcome == Outcome::DidNotStart);
        b.cutAfter = cut;
        b.pick(0);
        const bool wasCut = b.cutAfter == -1;
        b.cutAfter = -1;
        INFO("cut after write " << cut << ": " << b.story());
        if (b.now.where == 0) {
            b.goodRun();
            b.powerUp();
            CHECK(b.now.menu.outcome == Outcome::MenuCountdown);
        }
        if (!wasCut) break;
    }
}

TEST_CASE("kits without the slot rule start directly and still work")
{
    Board b = studioInA();
    b.usbUpdate({Kind::Firmware, 2, false});
    b.confirm();
    b.powerUp();
    CHECK(b.now.where == 1);
    b.guarded([&] { b.otaSetBoot(0); b.restart(); });   // its own way back
    b.confirm();
    b.powerUp();
    CHECK(b.now.menu.outcome == Outcome::MenuCountdown);
    CHECK(b.now.menu.slot == 0);
}

TEST_CASE("the launcher's copy of itself takes the signature behind the image along", "[boot_handover]")
{
    constexpr uint32_t room = kLauncherSize;
    CHECK(copyBytes(1000, room) == 4096);
    CHECK(copyBytes(4096, room) == 8192);          // the signature begins the next sector
    CHECK(copyBytes(4096 - 40, room) == 8192);     // or lies across the two
    CHECK(copyBytes(4096 - kImageTail, room) == 4096);
    CHECK(copyBytes(room - 100, room) == room);
    CHECK(copyBytes(room, room) == room);          // nothing more fits
    CHECK(copyBytes(room + 1, room) == 0);
    CHECK(copyBytes(0, room) == 0);
}
