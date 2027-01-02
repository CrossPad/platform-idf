// Whose settings are saved and taken when a slot is started
// (components/crosspad-fw/include/fw_switch_plan.h), the whole table.
#include <catch2/catch_test_macros.hpp>

#include "fw_switch_plan.h"

using S = crosspad::FwSlotState;

namespace {

constexpr S kStates[] = {S::Empty, S::Installed, S::Trial, S::Confirmed, S::RolledBack};
/* The states of a slot that has run its image: NVS is that firmware's. */
constexpr S kRan[] = {S::Empty, S::Trial, S::Confirmed, S::RolledBack};

void check(bool none, bool same, S from, bool save, bool take) {
    CAPTURE(none, same, static_cast<int>(from));
    const FwSwitchPlan p = fw_switch_plan(none, same, from);
    CHECK(p.save == save);
    CHECK(p.take == take);
}

}  // namespace

TEST_CASE("a slot written over since it ran never has NVS saved into its new package", "[fw][switch]") {
    check(false, false, S::Installed, false, true);
    check(false, true, S::Installed, false, true);
}

TEST_CASE("starting a slot written over since it ran counts as a switch: its package's settings are taken",
          "[fw][switch]") {
    check(false, true, S::Installed, false, true);
}

TEST_CASE("an ordinary switch saves the slot left and takes the slot started", "[fw][switch]") {
    for (S s : kRan) check(false, false, s, true, true);
}

TEST_CASE("the same slot again neither saves nor takes: NVS is its own", "[fw][switch]") {
    for (S s : kRan) check(false, true, s, false, false);
}

TEST_CASE("with no slot that ran last there is nothing to save, only to take", "[fw][switch]") {
    for (S s : kStates) {
        check(true, false, s, false, true);
        check(true, true, s, false, true);
    }
}
