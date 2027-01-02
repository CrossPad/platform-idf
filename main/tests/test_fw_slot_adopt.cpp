// A slot the registry has no record of (crosspad-fw/include/fw_slot_adopt.h).
#include <catch2/catch_test_macros.hpp>

#include "fw_slot_adopt.h"

using crosspad::FwSlotState;

namespace {
FwSlotEvidence slot(bool running, bool pendingVerify, bool imageValid, bool markedBad) {
    return {running, pendingVerify, imageValid, markedBad};
}
}  // namespace

TEST_CASE("the running slot is never empty") {
    CHECK(fw_slot_state_without_record(slot(true, false, false, false)) == FwSlotState::Confirmed);
    CHECK(fw_slot_state_without_record(slot(true, false, true, false)) == FwSlotState::Confirmed);
}

TEST_CASE("the running slot on its trial boot stays a trial") {
    CHECK(fw_slot_state_without_record(slot(true, true, true, false)) == FwSlotState::Trial);
}

TEST_CASE("the other slot with a whole image can be switched to") {
    CHECK(fw_slot_state_without_record(slot(false, false, true, false)) == FwSlotState::Installed);
}

TEST_CASE("the other slot with no image stays empty") {
    CHECK(fw_slot_state_without_record(slot(false, false, false, false)) == FwSlotState::Empty);
}

TEST_CASE("an image the bootloader gave up on is not offered") {
    CHECK(fw_slot_state_without_record(slot(false, false, true, true)) == FwSlotState::Empty);
}
