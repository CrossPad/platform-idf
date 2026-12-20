// Whose home screen "cfg_display/home_view" is (main/include/kit_home.h):
// what Settings -> Display -> Home screen reads after a board went through
// several kits. One NVS, each boot is one atBoot() call of the kit that runs.

#include <catch2/catch_test_macros.hpp>

#include <map>
#include <string>

#include "kit_home.h"

namespace {

enum : uint8_t { Grid = 0, List = 1, Pads = 2 };

struct FakeNvs {
    std::map<std::string, uint8_t> keys;
    int writes = 0;
    uint8_t readU8(const char*, const char* key, uint8_t def)
    {
        auto it = keys.find(key);
        return it == keys.end() ? def : it->second;
    }
    void saveU8(const char*, const char* key, uint8_t v)
    {
        keys[key] = v;
        ++writes;
    }
};

const kit_home::Kit kFull{kit_home::tag("full"), false, -1};
const kit_home::Kit kMinimal{kit_home::tag("minimal"), false, List};
const kit_home::Kit kDoom{kit_home::tag("doom"), true, -1};

struct Board {
    FakeNvs nvs;

    /* One boot: the settings are read from NVS, then the kit has its say. */
    uint8_t boot(const kit_home::Kit& kit)
    {
        return kit_home::atBoot(nvs, kit, nvs.readU8("cfg_display", "home_view", Pads));
    }
    /* Settings -> Display -> Home screen. */
    void pick(uint8_t view) { nvs.saveU8("cfg_display", "home_view", view); }
    void leave(const kit_home::Kit& kit)
    {
        kit_home::beforeSwitch(nvs, kit, nvs.readU8("cfg_display", "home_view", Pads));
    }
    /* The block every v1.2.0 kit ran, single-app ones too. */
    uint8_t bootV120(const kit_home::Kit& kit)
    {
        uint8_t view = nvs.readU8("cfg_display", "home_view", Pads);
        if (nvs.readU8("cfg_display", "home_kit", kit_home::tag("full")) != kit.tag) {
            view = kit.home >= 0 ? (uint8_t)kit.home : (uint8_t)Pads;
            nvs.saveU8("cfg_display", "home_view", view);
            nvs.saveU8("cfg_display", "home_kit", kit.tag);
        }
        return view;
    }
};

}  // namespace

TEST_CASE("a new board opens on the pad map", "[kit_home]")
{
    Board b;
    CHECK(b.boot(kFull) == Pads);
}

TEST_CASE("the home screen picked in the main firmware survives a single-app kit", "[kit_home]")
{
    Board b;
    b.boot(kFull);
    b.pick(Grid);
    b.leave(kFull);
    b.boot(kDoom);
    b.boot(kDoom);
    CHECK(b.boot(kFull) == Grid);
    CHECK(b.boot(kFull) == Grid);
}

TEST_CASE("a single-app kit writes nothing", "[kit_home]")
{
    Board b;
    b.boot(kFull);
    b.pick(List);
    const auto before = b.nvs.keys;
    b.boot(kDoom);
    b.leave(kDoom);
    CHECK(b.nvs.keys == before);
}

TEST_CASE("a kit with a home opens on it once, then keeps its owner's pick", "[kit_home]")
{
    Board b;
    b.boot(kFull);
    b.pick(Grid);
    b.leave(kFull);
    CHECK(b.boot(kMinimal) == List);
    b.pick(Pads);
    CHECK(b.boot(kMinimal) == Pads);
    /* A game in between is not "another kit ran" for the home screen. */
    b.boot(kDoom);
    CHECK(b.boot(kMinimal) == Pads);
}

TEST_CASE("the main firmware gets its pick back after a kit with a home", "[kit_home]")
{
    Board b;
    b.boot(kFull);
    b.pick(Grid);
    b.leave(kFull);
    b.boot(kMinimal);
    b.pick(Pads);
    b.boot(kDoom);
    CHECK(b.boot(kFull) == Grid);
    /* ...and the kit with a home starts from its own again. */
    b.leave(kFull);
    CHECK(b.boot(kMinimal) == List);
}

TEST_CASE("a pick made and left without a boot in between is the one that comes back", "[kit_home]")
{
    Board b;
    b.boot(kFull);
    b.pick(Grid);
    b.boot(kFull);
    b.pick(List);
    SECTION("the other slot came over USB: no beforeSwitch(), the kit keeps the pick itself")
    {
        b.boot(kMinimal);
        CHECK(b.boot(kFull) == List);
    }
    SECTION("a v1.2.0 kit: beforeSwitch() kept it")
    {
        b.leave(kFull);
        b.bootV120(kMinimal);
        CHECK(b.boot(kFull) == List);
    }
}

TEST_CASE("a v1.2.0 single-app kit on the card no longer costs the pick", "[kit_home]")
{
    Board b;
    b.boot(kFull);
    b.pick(Grid);
    b.leave(kFull);
    CHECK(b.bootV120(kDoom) == Pads);
    CHECK(b.boot(kFull) == Grid);
}

TEST_CASE("a board that v1.2.0 left on another kit's home opens on the pad map", "[kit_home]")
{
    /* No "home_own" was ever written: the pick is gone, the other kit's home
     * is not the owner's either. */
    Board b;
    b.bootV120(kFull);
    b.pick(Grid);
    b.bootV120(kMinimal);
    CHECK(b.boot(kFull) == Pads);
}

TEST_CASE("a boot that changes nothing writes nothing", "[kit_home]")
{
    Board b;
    b.boot(kFull);
    b.pick(Grid);
    b.boot(kFull);
    const int writes = b.nvs.writes;
    b.boot(kFull);
    b.leave(kFull);
    b.boot(kDoom);
    b.boot(kFull);
    CHECK(b.nvs.writes == writes);
}

TEST_CASE("no shipped kit shares the main firmware's tag", "[kit_home]")
{
    for (const char* id : {"minimal", "lite", "acid", "doom", "drift", "fxpad", "grain",
                           "pianotiles", "pong", "reps", "sdr"}) {
        INFO(id);
        CHECK(kit_home::tag(id) != kit_home::sharedTag());
    }
}
